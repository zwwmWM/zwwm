#include "aces.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <tuple>

namespace zwwm::renderer {
namespace {

using Vector3 = std::array<double, 3>;

double clamp_positive(double value) { return std::max(value, 0.0); }

Matrix3 scale_rows(const Vector3& scale, const Matrix3& matrix) {
  Matrix3 result = matrix;
  for (std::size_t row = 0; row < 3; ++row)
    for (std::size_t column = 0; column < 3; ++column) result[row * 3 + column] *= scale[row];
  return result;
}

Matrix3 saturation_matrix(double saturation, const Matrix3& rgb_to_xyz_matrix) {
  Matrix3 result{};
  for (std::size_t row = 0; row < 3; ++row)
    for (std::size_t column = 0; column < 3; ++column)
      result[row * 3 + column] = (1.0 - saturation) * rgb_to_xyz_matrix[3 + column] + (row == column ? saturation : 0.0);
  return result;
}

constexpr double kHalfMinimum = 5.96046448e-08;
constexpr double kHalfMaximum = 65504.0;
constexpr std::array<double, 6> kSceneLow{-4.0, -4.0, -3.1573765773, -0.4852499958, 1.8477324706, 1.8477324706};
constexpr std::array<double, 6> kSceneHigh{-0.7185482425, 2.0810307172, 3.6681241237, 4.0, 4.0, 4.0};
constexpr std::array<double, 10> kCinemaLow{-1.6989700043, -1.6989700043, -1.4779, -1.2291, -0.8648,
                                            -0.448,        0.00518,       0.4511080334, 0.9113744414, 0.9113744414};
constexpr std::array<double, 10> kCinemaHigh{0.5154386965, 0.8470437783, 1.1358, 1.3802, 1.5197,
                                             1.5985,       1.6467,       1.6746091357, 1.6878733390, 1.6878733390};
constexpr double kCinemaWhite = 48.0;
constexpr double kCinemaBlack = 0.02;

double quadratic_segment(const double* coefficients, double t) {
  const double c0 = coefficients[0], c1 = coefficients[1], c2 = coefficients[2];
  return t * t * (0.5 * c0 - c1 + 0.5 * c2) + t * (c1 - c0) + 0.5 * (c0 + c1);
}

double spline(const double* coefficients, int knots, double position) {
  const double scaled = (knots - 1) * std::clamp(position, 0.0, 1.0);
  const int segment = std::min(static_cast<int>(scaled), knots - 2);
  return quadratic_segment(coefficients + segment, scaled - segment);
}

double scene_tonescale(double value) {
  const double low = std::log10(0.18 * std::exp2(-15.0));
  const double middle = std::log10(0.18);
  const double high = std::log10(0.18 * std::exp2(18.0));
  const double x = std::log10(std::max(value, kHalfMinimum));
  if (x <= low) return 1e-4;
  if (x < middle) return std::pow(10.0, spline(kSceneLow.data(), 4, (x - low) / (middle - low)));
  if (x < high) return std::pow(10.0, spline(kSceneHigh.data(), 4, (x - middle) / (high - middle)));
  return 10000.0;
}

double cinema_tonescale(double value) {
  static const double low = std::log10(scene_tonescale(0.18 * std::exp2(-6.5)));
  static const double middle = std::log10(scene_tonescale(0.18));
  static const double high = std::log10(scene_tonescale(0.18 * std::exp2(6.5)));
  const double x = std::log10(std::max(value, kHalfMinimum));
  if (x <= low) return kCinemaBlack;
  if (x < middle) return std::pow(10.0, spline(kCinemaLow.data(), 8, (x - low) / (middle - low)));
  if (x < high) return std::pow(10.0, spline(kCinemaHigh.data(), 8, (x - middle) / (high - middle)));
  return std::pow(10.0, 0.04 * (x - high) + std::log10(kCinemaWhite));
}

double sigmoid(double x) {
  const double t = std::max(1.0 - std::abs(0.5 * x), 0.0);
  return 0.5 * (1.0 + (x < 0.0 ? -1.0 : x > 0.0 ? 1.0 : 0.0) * (1.0 - t * t));
}

double glow_gain(double yc, double gain, double middle) {
  if (yc <= 2.0 / 3.0 * middle) return gain;
  if (yc >= 2.0 * middle) return 0.0;
  return gain * (middle / yc - 0.5);
}

double hue_window(double hue, double width) {
  const double position = (hue + 0.5 * width) * 4.0 / width;
  if (position <= 0.0 || position >= 4.0) return 0.0;
  const int segment = static_cast<int>(position);
  const double t = position - segment;
  const double t2 = t * t, t3 = t2 * t;
  double value = 0.0;
  switch (segment) {
    case 0: value = t3 / 6.0; break;
    case 1: value = (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0; break;
    case 2: value = (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0; break;
    default: value = (-t3 + 3.0 * t2 - 3.0 * t + 1.0) / 6.0; break;
  }
  return 1.5 * value;
}

struct Aces13Matrices {
  Matrix3 ap0_to_ap1, ap1_to_xyz, xyz_to_ap1, ap1_to_display;
};

const Aces13Matrices& aces_1_3_matrices() {
  static const Aces13Matrices matrices = [] {
    Aces13Matrices result;
    result.ap0_to_ap1 = multiply(invert(rgb_to_xyz(kAcesAp1Primaries)), rgb_to_xyz(kAcesAp0Primaries));
    result.ap1_to_xyz = rgb_to_xyz(kAcesAp1Primaries);
    result.xyz_to_ap1 = invert(result.ap1_to_xyz);
    result.ap1_to_display = conversion_matrix(kAcesAp1Primaries, kBt709Primaries);
    return result;
  }();
  return matrices;
}

constexpr double kCamReference = 100.0;
constexpr double kAdaptingLuminance = 100.0;
constexpr double kBackgroundLuminance = 20.0;
constexpr double kSurroundExponent = 0.59;
constexpr double kChromaticInduction = 0.9;
constexpr double kCompressionOffset = 0.2713 * kCamReference;
constexpr Primaries kCam16Primaries{{0.8336, 0.1735}, {2.3854, -1.4659}, {0.087, -0.125}, {0.333, 0.333}};

double adaptation_luminance_factor() {
  const double k = 1.0 / (5.0 * kAdaptingLuminance + 1.0);
  const double k4 = k * k * k * k;
  return 0.2 * k4 * 5.0 * kAdaptingLuminance +
         0.1 * (1.0 - k4) * (1.0 - k4) * std::cbrt(5.0 * kAdaptingLuminance);
}

double model_gamma() { return kSurroundExponent * (1.48 + std::sqrt(kBackgroundLuminance / kCamReference)); }

double cone_compress(double value) {
  const double response = std::pow(std::abs(value), 0.42);
  return std::copysign(response / (kCompressionOffset + response), value);
}

double cone_expand(double value) {
  const double limited = std::min(std::abs(value), 0.99);
  return std::copysign(std::pow(kCompressionOffset * limited / (1.0 - limited), 1.0 / 0.42), value);
}

struct Cam {
  Matrix3 to_cone{}, from_cone{}, to_aab{}, from_aab{};
  double luminance_factor = 0.0, cz = 1.0, white = 1.0;
};

Cam make_cam(const Primaries& primaries) {
  Cam cam;
  const double factor = adaptation_luminance_factor();
  const Matrix3 rgb_to_cam16 = multiply(invert(rgb_to_xyz(kCam16Primaries)), rgb_to_xyz(primaries));
  const double white_luminance = multiply(rgb_to_xyz(primaries), Vector3{kCamReference, kCamReference, kCamReference})[1];
  const Vector3 white = multiply(rgb_to_cam16, Vector3{kCamReference, kCamReference, kCamReference});
  Vector3 discount{};
  Vector3 adapted_white{};
  for (std::size_t channel = 0; channel < 3; ++channel) {
    discount[channel] = factor / kCamReference * white_luminance / white[channel];
    adapted_white[channel] = cone_compress(discount[channel] * white[channel]);
  }
  Matrix3 scaled = rgb_to_cam16;
  for (auto& value : scaled) value *= kCamReference;
  cam.to_cone = scale_rows(discount, scaled);
  cam.from_cone = invert(cam.to_cone);
  constexpr double kScale = 4.0 * kCamReference;
  const Matrix3 opponent{2.0 * kScale,  kScale,          kScale / 20.0,          kScale,        -12.0 / 11.0 * kScale,
                         kScale / 11.0, kScale / 9.0,    kScale / 9.0,           -2.0 / 9.0 * kScale};
  const double achromatic_white =
      opponent[0] * adapted_white[0] + opponent[1] * adapted_white[1] + opponent[2] * adapted_white[2];
  const double chroma = 43.0 * kChromaticInduction;
  cam.to_aab = scale_rows({1.0 / achromatic_white, chroma, chroma}, opponent);
  cam.from_aab = invert(cam.to_aab);
  cam.luminance_factor = factor / kCamReference;
  cam.cz = model_gamma();
  cam.white = cone_compress(factor);
  return cam;
}

Vector3 rgb_to_aab(const Cam& cam, const Vector3& rgb) {
  auto cone = multiply(cam.to_cone, rgb);
  for (auto& value : cone) value = cone_compress(value);
  return multiply(cam.to_aab, cone);
}

Vector3 aab_to_rgb(const Cam& cam, const Vector3& aab) {
  auto cone = multiply(cam.from_aab, aab);
  for (auto& value : cone) value = cone_expand(value);
  return multiply(cam.from_cone, cone);
}

double wrap_hue(double hue) {
  hue = std::fmod(hue, 360.0);
  if (hue < 0.0) hue += 360.0;
  return hue >= 360.0 ? hue - 360.0 : hue;
}

Vector3 aab_to_jmh(const Cam& cam, const Vector3& aab) {
  if (aab[0] <= 0.0) return {0.0, 0.0, 0.0};
  return {100.0 * std::pow(aab[0], cam.cz), std::hypot(aab[1], aab[2]),
          wrap_hue(std::atan2(aab[2], aab[1]) * 180.0 / std::numbers::pi)};
}

Vector3 jmh_to_aab(const Cam& cam, const Vector3& jmh) {
  const double radians = jmh[2] * std::numbers::pi / 180.0;
  return {std::pow(jmh[0] / 100.0, 1.0 / cam.cz), jmh[1] * std::cos(radians), jmh[1] * std::sin(radians)};
}

Vector3 rgb_to_jmh(const Cam& cam, const Vector3& rgb) { return aab_to_jmh(cam, rgb_to_aab(cam, rgb)); }
Vector3 jmh_to_rgb(const Cam& cam, const Vector3& jmh) { return aab_to_rgb(cam, jmh_to_aab(cam, jmh)); }

double achromatic_to_luminance(const Cam& cam, double achromatic) {
  return cone_expand(cam.white * achromatic) / cam.luminance_factor;
}

double luminance_to_lightness(const Cam& cam, double luminance) {
  const double response = cone_compress(std::abs(luminance) * cam.luminance_factor);
  return std::copysign(100.0 * std::pow(response / cam.white, cam.cz), luminance);
}

constexpr double kToneContrast = 1.15;
constexpr double kToneFlare = 0.04;

struct Tonescale {
  double s2 = 0.0, m2 = 0.0, grey = 0.0, forward_limit = 0.0, log_peak = 0.0;
};

Tonescale make_tonescale(double peak) {
  constexpr double kWhite = 100.0;
  constexpr double kGrey = 0.18;
  constexpr double kGreyNits = 10.013;
  constexpr double kGreyGain = 0.14;
  const double hit = 128.0 + 768.0 * std::log(peak / kWhite) / std::log(100.0);
  const double m0 = peak / kWhite;
  const double m1 = 0.5 * (m0 + std::sqrt(m0 * (m0 + 4.0 * kToneFlare)));
  const double u = std::pow((hit / m1) / (hit / m1 + 1.0), kToneContrast);
  const double m = m1 / u;
  const double stops = std::log2(peak / 100.0);
  Tonescale result;
  result.grey = kGreyNits / kWhite * (1.0 + stops * kGreyGain);
  const double grey_inner = 0.5 * (result.grey + std::sqrt(result.grey * (result.grey + 4.0 * kToneFlare)));
  const double grey_ratio = std::pow(grey_inner / m, 1.0 / kToneContrast);
  const double grey_source = -(m1 * grey_ratio) / (grey_ratio - 1.0);
  const double w2 = kGrey / grey_source;
  result.s2 = w2 * m1 * kCamReference;
  const double u2 = std::pow((hit / m1) / (hit / m1 + w2), kToneContrast);
  result.m2 = m1 / u2;
  result.forward_limit = 8.0 * hit;
  result.log_peak = std::log10(peak / kWhite);
  return result;
}

double apply_tonescale(const Tonescale& tonescale, double luminance) {
  const double f = tonescale.m2 * std::pow(luminance / (luminance + tonescale.s2), kToneContrast);
  return std::max(0.0, f * f / (f + kToneFlare)) * kCamReference;
}

constexpr std::size_t kHues = 360;
constexpr std::size_t kTableSize = kHues + 2;
using Table = std::array<double, kTableSize>;

constexpr double kSmoothCusps = 0.12;
constexpr double kSmoothM = 0.27;
constexpr double kCuspMidBlend = 1.3;
constexpr double kFocusGainBlend = 0.3;
constexpr double kFocusDistance = 1.35;
constexpr double kFocusDistanceScaling = 1.75;
constexpr double kCompressionThreshold = 0.75;

struct Aces20 {
  Cam input, limit;
  Matrix3 ap1_to_ap0{};
  Tonescale tonescale;
  double limit_j = 0.0, gamma_inverse = 0.0;
  double saturation = 0.0, saturation_threshold = 0.0, compression = 0.0, chroma_scale = 0.0;
  double mid_j = 0.0, focus_distance = 0.0, lower_gamma_inverse = 0.0, peak = 0.0;
  std::array<int, 2> search{0, 1};
  Table reach{}, hue{}, cusp_j{}, cusp_m{}, upper_gamma_inverse{};
  std::shared_ptr<const ViewTable> table;
};

double toe(double x, double limit, double k1_in, double k2_in) {
  if (x > limit) return x;
  const double k2 = std::max(k2_in, 0.001);
  const double k1 = std::sqrt(k1_in * k1_in + k2 * k2);
  const double k3 = (limit + k1) / (limit + k2);
  const double minus_b = k3 * x - k1;
  return 0.5 * (minus_b + std::sqrt(minus_b * minus_b + 4.0 * k2 * k3 * x));
}

double chroma_norm(double hue, double scale) {
  const double radians = hue * std::numbers::pi / 180.0;
  const double c1 = std::cos(radians), s1 = std::sin(radians);
  const double c2 = 2.0 * c1 * c1 - 1.0, s2 = 2.0 * c1 * s1;
  const double c3 = 4.0 * c1 * c1 * c1 - 3.0 * c1, s3 = 3.0 * s1 - 4.0 * s1 * s1 * s1;
  return (11.34072 * c1 + 16.46899 * c2 + 7.88380 * c3 + 14.66441 * s1 - 6.37224 * s2 + 9.19364 * s3 + 77.12896) *
         scale;
}

double focus_gain(double j, double threshold, double limit_j, double distance) {
  double gain = limit_j * distance;
  if (j > threshold) {
    const double adjustment = std::log10((limit_j - threshold) / std::max(0.0001, limit_j - j));
    gain *= adjustment * adjustment + 1.0;
  }
  return gain;
}

double axis_intersection(double j, double m, double focus_j, double limit_j, double gain) {
  const double scaled = m / gain;
  const double a = scaled / focus_j;
  if (j < focus_j) {
    const double b = 1.0 - scaled;
    return 2.0 * j / (b + std::sqrt(b * b + 4.0 * a * j));
  }
  const double b = -(1.0 + scaled + limit_j * a);
  const double c = limit_j * scaled + j;
  return -2.0 * c / (b - std::sqrt(b * b - 4.0 * a * c));
}

double compression_slope(double intersect, double focus_j, double limit_j, double gain) {
  const double direction = intersect < focus_j ? intersect : limit_j - intersect;
  return direction * (intersect - focus_j) / (focus_j * gain);
}

double hull_intersection(double intersect, double slope, double gamma_inverse, double j_max, double m_max,
                         double reference) {
  const double shifted = reference * std::pow(std::max(intersect / reference, 0.0), gamma_inverse);
  return shifted * m_max / (j_max - slope * m_max);
}

double smooth_minimum(double a, double b, double reference) {
  const double width = kSmoothCusps * reference;
  const double h = std::max(width - std::abs(a - b), 0.0) / width;
  return std::min(a, b) - h * h * h * width / 6.0;
}

double gamut_boundary(double cusp_j, double cusp_m, double limit_j, double upper_inverse, double lower_inverse,
                      double intersect, double slope, double cusp_intersect) {
  const double lower = hull_intersection(intersect, slope, lower_inverse, cusp_j, cusp_m, cusp_intersect);
  const double upper = hull_intersection(limit_j - intersect, -slope, upper_inverse, limit_j - cusp_j, cusp_m,
                                         limit_j - cusp_intersect);
  return smooth_minimum(lower, upper, cusp_m);
}

double focus_lightness(double cusp_j, double mid_j, double limit_j) {
  const double t = std::min(1.0, kCuspMidBlend - cusp_j / limit_j);
  return cusp_j + (mid_j - cusp_j) * t;
}

double compress_distance(double m, double boundary, double reach) {
  const double proportion = std::max(boundary / reach, kCompressionThreshold);
  const double threshold = proportion * boundary;
  if (m <= threshold || proportion >= 1.0) return m;
  const double offset = m - threshold;
  const double gamut_offset = boundary - threshold;
  const double reach_offset = reach - threshold;
  const double scale = reach_offset / (reach_offset / gamut_offset - 1.0);
  const double normalized = offset / scale;
  return threshold + scale * normalized / (1.0 + normalized);
}

std::array<Vector3, 6> cube_corners() {
  return {Vector3{1, 0, 0}, Vector3{1, 1, 0}, Vector3{0, 1, 0}, Vector3{0, 1, 1}, Vector3{0, 0, 1}, Vector3{1, 0, 1}};
}

struct CornerCycle {
  std::array<Vector3, 8> rgb{}, jmh{};
};

CornerCycle cycle(const std::array<Vector3, 6>& rgb, const std::array<Vector3, 6>& jmh) {
  std::size_t lowest = 0;
  for (std::size_t corner = 1; corner < 6; ++corner)
    if (jmh[corner][2] < jmh[lowest][2]) lowest = corner;
  CornerCycle result;
  for (std::size_t corner = 0; corner < 6; ++corner) {
    result.rgb[corner + 1] = rgb[(corner + lowest) % 6];
    result.jmh[corner + 1] = jmh[(corner + lowest) % 6];
  }
  result.rgb[0] = result.rgb[6];
  result.rgb[7] = result.rgb[1];
  result.jmh[0] = result.jmh[6];
  result.jmh[7] = result.jmh[1];
  result.jmh[0][2] -= 360.0;
  result.jmh[7][2] += 360.0;
  return result;
}

void build_reach_table(Aces20& aces, const Cam& reach) {
  for (std::size_t index = 0; index < kHues; ++index) {
    const double hue = static_cast<double>(index);
    const auto outside = [&](double m) {
      const auto rgb = jmh_to_rgb(reach, {aces.limit_j, m, hue});
      return rgb[0] < 0.0 || rgb[1] < 0.0 || rgb[2] < 0.0;
    };
    double low = 0.0, high = 50.0;
    while (high < 1300.0 && !outside(high)) {
      low = high;
      high += 50.0;
    }
    while (high - low > 1e-2) {
      const double middle = 0.5 * (low + high);
      (outside(middle) ? high : low) = middle;
    }
    aces.reach[index + 1] = high;
  }
  aces.reach[0] = aces.reach[kHues];
  aces.reach[kHues + 1] = aces.reach[1];
}

void build_hue_table(Aces20& aces, const Cam& reach) {
  const auto corners = cube_corners();
  std::array<Vector3, 6> reach_jmh{}, limit_rgb{}, limit_jmh{};
  const double limit_a = std::pow(aces.limit_j / 100.0, 1.0 / reach.cz);
  for (std::size_t corner = 0; corner < 6; ++corner) {
    double low = 0.0, high = aces.tonescale.forward_limit;
    while (high - low > 1e-3) {
      const double middle = 0.5 * (low + high);
      const double a = rgb_to_aab(reach, {middle * corners[corner][0], middle * corners[corner][1],
                                          middle * corners[corner][2]})[0];
      if (a == limit_a) {
        high = middle;
        break;
      }
      (a < limit_a ? low : high) = middle;
    }
    reach_jmh[corner] = rgb_to_jmh(reach, {high * corners[corner][0], high * corners[corner][1],
                                           high * corners[corner][2]});
    const double scale = aces.peak / kCamReference;
    limit_rgb[corner] = {scale * corners[corner][0], scale * corners[corner][1], scale * corners[corner][2]};
    limit_jmh[corner] = rgb_to_jmh(aces.limit, limit_rgb[corner]);
  }
  const auto reach_cycle = cycle(corners, reach_jmh);
  const auto limit_cycle = cycle(limit_rgb, limit_jmh);

  std::vector<double> hues;
  std::size_t reach_index = 1, limit_index = 1;
  while (reach_index < 7 || limit_index < 7) {
    const double reach_hue = reach_cycle.jmh[reach_index][2];
    const double limit_hue = limit_cycle.jmh[limit_index][2];
    if (reach_hue == limit_hue) {
      hues.push_back(reach_hue);
      ++reach_index;
      ++limit_index;
    } else if (reach_hue < limit_hue) {
      hues.push_back(reach_hue);
      ++reach_index;
    } else {
      hues.push_back(limit_hue);
      ++limit_index;
    }
  }

  std::vector<std::size_t> counts(hues.size(), 0);
  std::size_t previous = static_cast<std::size_t>(-1);
  std::size_t minimum = hues.front() == 0.0 ? 0 : 1;
  for (std::size_t index = 0; index < hues.size(); ++index) {
    std::size_t position = std::min(
        std::max(static_cast<std::size_t>(std::llround(hues[index] * kHues / 360.0)), minimum), kHues - 1);
    if (previous == position) {
      if (index > 1 && counts[index - 2] != counts[index - 1] - 1) --counts[index - 1];
      else ++position;
    }
    counts[index] = std::min(position, kHues - 1);
    previous = minimum = position;
  }
  std::size_t filled = 0;
  const auto fill = [&](std::size_t samples, double lower, double upper) {
    const double step = (upper - lower) / static_cast<double>(samples);
    for (std::size_t sample = 0; sample < samples; ++sample)
      aces.hue[filled + 1 + sample] = lower + static_cast<double>(sample) * step;
    filled += samples;
  };
  fill(counts[0], 0.0, hues[0]);
  for (std::size_t index = 1; index < hues.size(); ++index)
    fill(counts[index] - counts[index - 1], hues[index - 1], hues[index]);
  fill(kHues - filled, hues.back(), 360.0);
  aces.hue[0] = aces.hue[kHues] - 360.0;
  aces.hue[kHues + 1] = aces.hue[1] + 360.0;

  double previous_corner = 0.0, previous_t = 0.0;
  for (std::size_t index = 1; index <= kHues; ++index) {
    const double hue = aces.hue[index];
    std::size_t upper = 1;
    for (std::size_t corner = 1; corner < 8; ++corner)
      if (limit_cycle.jmh[corner][2] > hue) {
        upper = corner;
        break;
      }
    const std::size_t lower = upper - 1;
    Vector3 jmh{};
    if (limit_cycle.jmh[lower][2] == hue) {
      jmh = limit_cycle.jmh[lower];
    } else {
      const auto& from = limit_cycle.rgb[lower];
      const auto& to = limit_cycle.rgb[upper];
      const auto at = [&](double t) {
        return rgb_to_jmh(aces.limit, {from[0] + (to[0] - from[0]) * t, from[1] + (to[1] - from[1]) * t,
                                       from[2] + (to[2] - from[2]) * t});
      };
      double low = static_cast<double>(upper) == previous_corner ? previous_t : 0.0, high = 1.0;
      while (high - low > 1e-7) {
        const double middle = 0.5 * (low + high);
        const double found = at(middle)[2];
        if (found < limit_cycle.jmh[lower][2]) high = middle;
        else if (found >= limit_cycle.jmh[upper][2]) low = middle;
        else if (found > hue) high = middle;
        else low = middle;
      }
      const double t = 0.5 * (low + high);
      jmh = at(t);
      previous_corner = static_cast<double>(upper);
      previous_t = t;
    }
    aces.cusp_j[index] = jmh[0];
    aces.cusp_m[index] = jmh[1] * (1.0 + kSmoothM * kSmoothCusps);
  }
  aces.cusp_j[0] = aces.cusp_j[kHues];
  aces.cusp_m[0] = aces.cusp_m[kHues];
  aces.cusp_j[kHues + 1] = aces.cusp_j[1];
  aces.cusp_m[kHues + 1] = aces.cusp_m[1];

  for (std::size_t index = 1; index <= kHues; ++index) {
    const int delta = static_cast<int>(index) - static_cast<int>(1 + static_cast<std::size_t>(aces.hue[index]));
    aces.search[0] = std::min(aces.search[0], delta);
    aces.search[1] = std::max(aces.search[1], delta + 1);
  }
}

void build_upper_gamma_table(Aces20& aces) {
  constexpr std::array<double, 5> kPositions{0.01, 0.1, 0.5, 0.8, 0.99};
  const double luminance_limit = aces.peak / kCamReference;
  for (std::size_t index = 1; index <= kHues; ++index) {
    const double hue = aces.hue[index];
    const double cusp_j = aces.cusp_j[index], cusp_m = aces.cusp_m[index];
    const double threshold = cusp_j + (aces.limit_j - cusp_j) * kFocusGainBlend;
    const double focus_j = focus_lightness(cusp_j, aces.mid_j, aces.limit_j);
    struct Sample {
      double intersect, slope, cusp_intersect;
    };
    std::array<Sample, 5> samples{};
    for (std::size_t sample = 0; sample < samples.size(); ++sample) {
      const double j = cusp_j + (aces.limit_j - cusp_j) * kPositions[sample];
      const double gain = focus_gain(j, threshold, aces.limit_j, aces.focus_distance);
      const double intersect = axis_intersection(j, cusp_m, focus_j, aces.limit_j, gain);
      samples[sample] = {intersect, compression_slope(intersect, focus_j, aces.limit_j, gain),
                         axis_intersection(cusp_j, cusp_m, focus_j, aces.limit_j, gain)};
    }
    const auto fits = [&](double gamma) {
      for (const auto& sample : samples) {
        const double m = gamut_boundary(cusp_j, cusp_m, aces.limit_j, 1.0 / gamma, aces.lower_gamma_inverse,
                                        sample.intersect, sample.slope, sample.cusp_intersect);
        const auto rgb = jmh_to_rgb(aces.limit, {sample.intersect + sample.slope * m, m, hue});
        if (rgb[0] <= luminance_limit && rgb[1] <= luminance_limit && rgb[2] <= luminance_limit) return false;
      }
      return true;
    };
    double low = 0.0, high = 0.4;
    while (high < 5.0 && !fits(high)) {
      low = high;
      high += 0.4;
    }
    while (high - low > 1e-5) {
      const double middle = 0.5 * (low + high);
      (fits(middle) ? high : low) = middle;
    }
    aces.upper_gamma_inverse[index] = 1.0 / high;
  }
  aces.upper_gamma_inverse[0] = aces.upper_gamma_inverse[kHues];
  aces.upper_gamma_inverse[kHues + 1] = aces.upper_gamma_inverse[1];
}

std::shared_ptr<const ViewTable> pack(const Aces20& aces) {
  auto table = std::make_shared<ViewTable>();
  table->width = kTableSize;
  table->height = 5;
  table->words.reserve(kTableSize * 5);
  for (const Table* row : {&aces.hue, &aces.cusp_j, &aces.cusp_m, &aces.upper_gamma_inverse, &aces.reach})
    for (const double value : *row) table->words.push_back(std::bit_cast<std::uint32_t>(static_cast<float>(value)));
  return table;
}

std::shared_ptr<const Aces20> make_aces_2_0(double peak, const Primaries& limiting) {
  auto aces = std::make_shared<Aces20>();
  aces->peak = peak;
  aces->input = make_cam(kAcesAp0Primaries);
  aces->limit = make_cam(limiting);
  const Cam reach = make_cam(kAcesAp1Primaries);
  aces->ap1_to_ap0 = multiply(invert(rgb_to_xyz(kAcesAp0Primaries)), rgb_to_xyz(kAcesAp1Primaries));
  aces->tonescale = make_tonescale(peak);
  aces->limit_j = luminance_to_lightness(aces->input, peak);
  aces->gamma_inverse = 1.0 / model_gamma();
  const double log_peak = aces->tonescale.log_peak;
  aces->compression = 2.4 + 2.4 * 3.3 * log_peak;
  aces->saturation = std::max(0.2, 1.3 - 1.3 * 0.69 * log_peak);
  aces->saturation_threshold = 0.5 / peak;
  aces->chroma_scale = std::pow(0.03379 * peak, 0.30596) - 0.45135;
  aces->mid_j = luminance_to_lightness(aces->input, aces->tonescale.grey * kCamReference);
  aces->focus_distance = kFocusDistance + kFocusDistance * kFocusDistanceScaling * log_peak;
  aces->lower_gamma_inverse = 1.0 / (1.14 + 0.07 * log_peak);
  build_reach_table(*aces, reach);
  build_hue_table(*aces, reach);
  build_upper_gamma_table(*aces);
  aces->table = pack(*aces);
  return aces;
}

std::shared_ptr<const Aces20> aces_2_0(double peak, const Primaries& limiting) {
  static std::mutex mutex;
  static std::map<std::tuple<long, double, double, double, double, double, double, double, double>,
                  std::shared_ptr<const Aces20>>
      cache;
  const auto key = std::make_tuple(std::lround(peak), limiting.red.x, limiting.red.y, limiting.green.x,
                                   limiting.green.y, limiting.blue.x, limiting.blue.y, limiting.white.x,
                                   limiting.white.y);
  std::lock_guard lock(mutex);
  auto& entry = cache[key];
  if (entry == nullptr) entry = make_aces_2_0(static_cast<double>(std::lround(peak)), limiting);
  return entry;
}

std::size_t lookup_hue(const Aces20& aces, double hue) {
  std::size_t index = 1 + static_cast<std::size_t>(hue);
  std::size_t low = static_cast<std::size_t>(std::max(0, static_cast<int>(index) + aces.search[0]));
  std::size_t high = std::min(kHues + 1, static_cast<std::size_t>(static_cast<int>(index) + aces.search[1]));
  while (low + 1 < high) {
    (hue > aces.hue[index] ? low : high) = index;
    index = (low + high) / 2;
  }
  return std::max<std::size_t>(1, high);
}

void store_rows(std::array<float, kViewConstants>& constants, std::size_t first, const Matrix3& matrix) {
  for (std::size_t row = 0; row < 3; ++row)
    for (std::size_t column = 0; column < 3; ++column)
      constants[(first + row) * 4 + column] = static_cast<float>(matrix[row * 3 + column]);
}

}  // namespace

double acescc_decode(double encoded) {
  if (encoded < (9.72 - 15.0) / 17.52) return (std::exp2(encoded * 17.52 - 9.72) - std::exp2(-16.0)) * 2.0;
  if (encoded < (std::log2(kHalfMaximum) + 9.72) / 17.52) return std::exp2(encoded * 17.52 - 9.72);
  return kHalfMaximum;
}

double acescc_encode(double linear) {
  if (linear <= 0.0) return (-16.0 + 9.72) / 17.52;
  if (linear < std::exp2(-15.0)) return (std::log2(std::exp2(-16.0) + linear * 0.5) + 9.72) / 17.52;
  return (std::log2(linear) + 9.72) / 17.52;
}

namespace {
constexpr double kCctBreak = 0.0078125;
constexpr double kCctBreakEncoded = 0.155251141552511;
constexpr double kCctSlope = 10.5402377416545;
constexpr double kCctOffset = 0.0729055341958355;
}  // namespace

double acescct_decode(double encoded) {
  if (encoded <= kCctBreakEncoded) return (encoded - kCctOffset) / kCctSlope;
  return std::exp2(encoded * 17.52 - 9.72);
}

double acescct_encode(double linear) {
  if (linear <= kCctBreak) return kCctSlope * linear + kCctOffset;
  return (std::log2(linear) + 9.72) / 17.52;
}

std::array<double, 3> aces_1_3_view(const std::array<double, 3>& input) {
  const auto& matrices = aces_1_3_matrices();
  Vector3 aces = input;
  const double maximum = std::max({aces[0], aces[1], aces[2]});
  const double minimum = std::min({aces[0], aces[1], aces[2]});
  const double saturation = (std::max(maximum, 1e-10) - std::max(minimum, 1e-10)) / std::max(maximum, 1e-2);
  const double r = aces[0], g = aces[1], b = aces[2];
  const double chroma = std::sqrt(std::max(b * (b - g) + g * (g - r) + r * (r - b), 0.0));
  const double yc = (r + g + b + 1.75 * chroma) / 3.0;
  const double glow = 1.0 + glow_gain(yc, 0.05 * sigmoid((saturation - 0.4) / 0.2), 0.08);
  for (auto& value : aces) value *= glow;
  double hue = 0.0;
  if (!(aces[0] == aces[1] && aces[1] == aces[2]))
    hue = std::atan2(std::sqrt(3.0) * (aces[1] - aces[2]), 2.0 * aces[0] - aces[1] - aces[2]) * 180.0 /
          std::numbers::pi;
  if (hue > 180.0) hue -= 360.0;
  aces[0] += hue_window(hue, 135.0) * saturation * (0.03 - aces[0]) * (1.0 - 0.82);
  for (auto& value : aces) value = clamp_positive(value);
  auto rgb = multiply(matrices.ap0_to_ap1, aces);
  for (auto& value : rgb) value = std::clamp(value, 0.0, kHalfMaximum);
  rgb = multiply(saturation_matrix(0.96, matrices.ap1_to_xyz), rgb);
  for (auto& value : rgb)
    value = (cinema_tonescale(scene_tonescale(value)) - kCinemaBlack) / (kCinemaWhite - kCinemaBlack);
  auto xyz = multiply(matrices.ap1_to_xyz, rgb);
  const double luminance = xyz[1];
  for (auto& value : xyz) value = luminance > 0.0 ? value * std::pow(luminance, 0.9811) / luminance : 0.0;
  rgb = multiply(saturation_matrix(0.93, matrices.ap1_to_xyz), multiply(matrices.xyz_to_ap1, xyz));
  rgb = multiply(matrices.ap1_to_display, rgb);
  for (auto& value : rgb) value = std::clamp(value, 0.0, 1.0);
  return rgb;
}

std::array<double, 3> aces_2_0_view(const std::array<double, 3>& input, double peak, const Primaries& limiting) {
  const auto aces = aces_2_0(peak, limiting);
  const auto& p = *aces;
  const Matrix3 ap0_to_ap1 = invert(p.ap1_to_ap0);
  auto ap1 = multiply(ap0_to_ap1, input);
  for (auto& value : ap1) value = std::clamp(value, 0.0, p.tonescale.forward_limit);
  const auto aab = rgb_to_aab(p.input, multiply(p.ap1_to_ap0, ap1));
  if (aab[0] <= 0.0) return {0.0, 0.0, 0.0};
  const auto jmh = aab_to_jmh(p.input, aab);
  const double hue = jmh[2];
  const std::size_t base = static_cast<std::size_t>(hue);
  const double reach = p.reach[base + 1] + (p.reach[base + 2] - p.reach[base + 1]) * (hue - base);
  const double norm = chroma_norm(hue, p.chroma_scale);
  const double tone_j =
      luminance_to_lightness(p.input, apply_tonescale(p.tonescale, achromatic_to_luminance(p.input, aab[0])));
  double j = tone_j;
  double m = jmh[1];
  if (m != 0.0) {
    const double nj = tone_j / p.limit_j;
    const double snj = std::max(0.0, 1.0 - nj);
    const double limit = std::pow(nj, p.gamma_inverse) * reach / norm;
    m = m * std::pow(tone_j / jmh[0], p.gamma_inverse) / norm;
    m = limit - toe(limit - m, limit - 0.001, snj * p.saturation, std::sqrt(nj * nj + p.saturation_threshold));
    m = toe(m, limit, nj * p.compression, snj) * norm;
  }
  if (j <= 0.0) {
    j = 0.0;
    m = 0.0;
  } else if (m <= 0.0 || j > p.limit_j) {
    m = 0.0;
  } else {
    const std::size_t upper = lookup_hue(p, hue);
    const double t = (hue - p.hue[upper - 1]) / (p.hue[upper] - p.hue[upper - 1]);
    const double cusp_j = p.cusp_j[upper - 1] + (p.cusp_j[upper] - p.cusp_j[upper - 1]) * t;
    const double cusp_m = p.cusp_m[upper - 1] + (p.cusp_m[upper] - p.cusp_m[upper - 1]) * t;
    const double upper_inverse =
        p.upper_gamma_inverse[upper - 1] + (p.upper_gamma_inverse[upper] - p.upper_gamma_inverse[upper - 1]) * t;
    const double focus_j = focus_lightness(cusp_j, p.mid_j, p.limit_j);
    const double threshold = cusp_j + (p.limit_j - cusp_j) * kFocusGainBlend;
    const double gain = focus_gain(j, threshold, p.limit_j, p.focus_distance);
    const double intersect = axis_intersection(j, m, focus_j, p.limit_j, gain);
    const double slope = compression_slope(intersect, focus_j, p.limit_j, gain);
    const double cusp_intersect = axis_intersection(cusp_j, cusp_m, focus_j, p.limit_j, gain);
    const double boundary = gamut_boundary(cusp_j, cusp_m, p.limit_j, upper_inverse, p.lower_gamma_inverse,
                                           intersect, slope, cusp_intersect);
    if (boundary <= 0.0) {
      m = 0.0;
    } else {
      const double reach_boundary = hull_intersection(intersect, slope, p.gamma_inverse, p.limit_j, reach, p.limit_j);
      m = compress_distance(m, boundary, reach_boundary);
      j = intersect + m * slope;
    }
  }
  auto rgb = jmh_to_rgb(p.limit, {j, m, hue});
  for (auto& value : rgb) value = std::clamp(value, 0.0, p.peak / kCamReference);
  return rgb;
}

void set_view(ColorTransform& transform, const Primaries& source, View view, double peak, const Primaries& limiting) {
  auto& constants = transform.view_constants;
  constants.fill(0.0F);
  transform.view = view;
  transform.view_table.reset();
  constants[0] = static_cast<float>(view);
  if (view == View::aces_1_3) {
    const auto& matrices = aces_1_3_matrices();
    constants[2] = 1.0F;
    store_rows(constants, 1, conversion_matrix(source, kAcesAp0Primaries));
    store_rows(constants, 4, matrices.ap0_to_ap1);
    store_rows(constants, 7, matrices.ap1_to_xyz);
    store_rows(constants, 10, matrices.xyz_to_ap1);
    store_rows(constants, 13, matrices.ap1_to_display);
    return;
  }
  if (view != View::aces_2_0) return;
  const auto aces = aces_2_0(peak, limiting);
  const auto& p = *aces;
  transform.view_table = p.table;
  store_rows(constants, 1, conversion_matrix(source, kAcesAp1Primaries));
  store_rows(constants, 4, multiply(p.input.to_cone, p.ap1_to_ap0));
  store_rows(constants, 7, p.input.to_aab);
  store_rows(constants, 10, p.limit.from_aab);
  store_rows(constants, 13, p.limit.from_cone);
  const std::array<double, 15> scalars{p.peak / kCamReference,
                                       p.focus_distance,
                                       p.lower_gamma_inverse,
                                       static_cast<double>(p.search[0]),
                                       static_cast<double>(p.search[1]),
                                       p.input.luminance_factor,
                                       p.input.cz,
                                       p.input.white,
                                       p.tonescale.s2,
                                       p.tonescale.m2,
                                       p.tonescale.forward_limit,
                                       p.saturation,
                                       p.saturation_threshold,
                                       p.compression,
                                       p.chroma_scale};
  constexpr std::array<std::size_t, 15> kSlots{2, 3, 7, 11, 15, 19, 23, 27, 31, 35, 39, 43, 47, 51, 55};
  for (std::size_t index = 0; index < scalars.size(); ++index)
    constants[kSlots[index]] = static_cast<float>(scalars[index]);
  constants[59] = static_cast<float>(p.limit_j);
  constants[63] = static_cast<float>(p.mid_j);
}

}  // namespace zwwm::renderer
