#include "zwwm/renderer/color.hpp"

#include "aces.hpp"

#include <algorithm>
#include <cmath>

namespace zwwm::renderer {
namespace {

constexpr double kPqM1 = 0.1593017578125;
constexpr double kPqM2 = 78.84375;
constexpr double kPqC1 = 0.8359375;
constexpr double kPqC2 = 18.8515625;
constexpr double kPqC3 = 18.6875;

}  // namespace

Matrix3 invert(const Matrix3& m) {
  const double a = m[4] * m[8] - m[5] * m[7];
  const double b = m[5] * m[6] - m[3] * m[8];
  const double c = m[3] * m[7] - m[4] * m[6];
  const double determinant = m[0] * a + m[1] * b + m[2] * c;
  if (std::abs(determinant) < 1e-12) return {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double s = 1.0 / determinant;
  return {a * s, (m[2] * m[7] - m[1] * m[8]) * s, (m[1] * m[5] - m[2] * m[4]) * s,
          b * s, (m[0] * m[8] - m[2] * m[6]) * s, (m[2] * m[3] - m[0] * m[5]) * s,
          c * s, (m[1] * m[6] - m[0] * m[7]) * s, (m[0] * m[4] - m[1] * m[3]) * s};
}

namespace {

std::array<double, 3> xyz(Chromaticity point) {
  return {point.x / point.y, 1.0, (1.0 - point.x - point.y) / point.y};
}

double decode(double value, TransferFunction function, double exponent) {
  switch (function) {
    case TransferFunction::srgb: return srgb_decode(value);
    case TransferFunction::power: return std::copysign(std::pow(std::abs(value), exponent), value);
    case TransferFunction::pq: return pq_decode(value);
    case TransferFunction::acescc: return acescc_decode(value);
    case TransferFunction::acescct: return acescct_decode(value);
    default: return value;
  }
}

double encode(double value, TransferFunction function, double exponent) {
  switch (function) {
    case TransferFunction::srgb: return srgb_encode(value);
    case TransferFunction::power: return std::copysign(std::pow(std::abs(value), 1.0 / exponent), value);
    case TransferFunction::pq: return pq_encode(value);
    case TransferFunction::acescc: return acescc_encode(value);
    case TransferFunction::acescct: return acescct_encode(value);
    default: return value;
  }
}

}  // namespace

Matrix3 multiply(const Matrix3& left, const Matrix3& right) {
  Matrix3 result{};
  for (int row = 0; row < 3; ++row)
    for (int column = 0; column < 3; ++column)
      for (int index = 0; index < 3; ++index)
        result[row * 3 + column] += left[row * 3 + index] * right[index * 3 + column];
  return result;
}

std::array<double, 3> multiply(const Matrix3& matrix, const std::array<double, 3>& vector) {
  return {matrix[0] * vector[0] + matrix[1] * vector[1] + matrix[2] * vector[2],
          matrix[3] * vector[0] + matrix[4] * vector[1] + matrix[5] * vector[2],
          matrix[6] * vector[0] + matrix[7] * vector[1] + matrix[8] * vector[2]};
}

bool valid_primaries(const Primaries& primaries) {
  for (const auto& point : {primaries.red, primaries.green, primaries.blue, primaries.white})
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || point.y <= 0.0 || point.x < -1.0 || point.x > 2.0 ||
        point.y > 2.0) return false;
  const auto& r = primaries.red;
  const auto& g = primaries.green;
  const auto& b = primaries.blue;
  return std::abs((g.x - r.x) * (b.y - r.y) - (b.x - r.x) * (g.y - r.y)) > 1e-6;
}

Matrix3 rgb_to_xyz(const Primaries& primaries) {
  const auto r = xyz(primaries.red);
  const auto g = xyz(primaries.green);
  const auto b = xyz(primaries.blue);
  const Matrix3 columns{r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]};
  const auto s = multiply(invert(columns), xyz(primaries.white));
  return {r[0] * s[0], g[0] * s[1], b[0] * s[2], r[1] * s[0], g[1] * s[1], b[1] * s[2],
          r[2] * s[0], g[2] * s[1], b[2] * s[2]};
}

Matrix3 conversion_matrix(const Primaries& from, const Primaries& to) {
  constexpr Matrix3 bradford{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
  Matrix3 adaptation{1, 0, 0, 0, 1, 0, 0, 0, 1};
  if (from.white != to.white) {
    const auto source = multiply(bradford, xyz(from.white));
    const auto target = multiply(bradford, xyz(to.white));
    const Matrix3 scale{target[0] / source[0], 0, 0, 0, target[1] / source[1], 0, 0, 0, target[2] / source[2]};
    adaptation = multiply(invert(bradford), multiply(scale, bradford));
  }
  return multiply(invert(rgb_to_xyz(to)), multiply(adaptation, rgb_to_xyz(from)));
}

std::array<float, 9> to_float(const Matrix3& matrix) {
  std::array<float, 9> result{};
  std::transform(matrix.begin(), matrix.end(), result.begin(), [](double value) { return static_cast<float>(value); });
  return result;
}

double srgb_decode(double encoded) {
  const double magnitude = std::abs(encoded);
  const double linear = magnitude <= 0.04045 ? magnitude / 12.92 : std::pow((magnitude + 0.055) / 1.055, 2.4);
  return std::copysign(linear, encoded);
}

double srgb_encode(double linear) {
  const double magnitude = std::abs(linear);
  const double encoded = magnitude <= 0.0031308 ? magnitude * 12.92 : 1.055 * std::pow(magnitude, 1.0 / 2.4) - 0.055;
  return std::copysign(encoded, linear);
}

double pq_decode(double encoded) {
  const double power = std::pow(std::clamp(encoded, 0.0, 1.0), 1.0 / kPqM2);
  return std::pow(std::max(power - kPqC1, 0.0) / (kPqC2 - kPqC3 * power), 1.0 / kPqM1);
}

double pq_encode(double normalized) {
  const double power = std::pow(std::clamp(normalized, 0.0, 1.0), kPqM1);
  return std::pow((kPqC1 + kPqC2 * power) / (1.0 + kPqC3 * power), kPqM2);
}

std::optional<ColorTransform> working_space_transform(const ImageDescription& description, bool extended_output,
                                                     double output_reference, double output_maximum) {
  if (description.view != View::none) {
    ColorTransform transform;
    transform.input = description.transfer;
    transform.input_exponent = static_cast<float>(description.exponent);
    transform.output = TransferFunction::srgb;
    if (description.view == View::aces_1_3) {
      set_view(transform, description.primaries, View::aces_1_3, 100.0, kBt709Primaries);
      return transform;
    }
    const double reference = std::clamp(output_reference, 1.0, kPqMaximumLuminance);
    const double peak = extended_output ? std::clamp(output_maximum, std::max(reference, 100.0), kPqMaximumLuminance)
                                        : 100.0;
    const Primaries& limiting = extended_output ? kDisplayP3Primaries : kBt709Primaries;
    set_view(transform, description.primaries, View::aces_2_0, peak, limiting);
    if (extended_output) {
      transform.matrix = to_float(conversion_matrix(kDisplayP3Primaries, kBt709Primaries));
      transform.scale = static_cast<float>(100.0 / reference);
    }
    return transform;
  }
  const double reference = std::max(description.reference_luminance, 1e-3);
  double scale = description.maximum_luminance / reference;
  if (description.transfer == TransferFunction::pq) scale = kPqMaximumLuminance / reference;
  else if (description.transfer == TransferFunction::hlg) scale = 10.0 * description.maximum_luminance / reference;
  const bool same_primaries = description.primaries == kBt709Primaries;
  if (description.transfer == TransferFunction::srgb && same_primaries && std::abs(scale - 1.0) < 1e-6)
    return std::nullopt;
  ColorTransform transform;
  if (!same_primaries) transform.matrix = to_float(conversion_matrix(description.primaries, kBt709Primaries));
  transform.input = description.transfer;
  transform.input_exponent = static_cast<float>(description.exponent);
  transform.scale = static_cast<float>(scale);
  transform.peak = extended_output || (scale <= 1.0 && description.transfer != TransferFunction::pq &&
                                       description.transfer != TransferFunction::hlg &&
                                       description.transfer != TransferFunction::linear) ? 0.0F : 1.0F;
  transform.output = TransferFunction::srgb;
  return transform;
}

ColorTransform output_encoding(double reference_luminance, double maximum_luminance) {
  ColorTransform transform;
  transform.matrix = to_float(conversion_matrix(kBt709Primaries, kBt2020Primaries));
  transform.input = TransferFunction::srgb;
  transform.scale = static_cast<float>(reference_luminance / kPqMaximumLuminance);
  transform.peak = static_cast<float>(std::clamp(maximum_luminance, reference_luminance, kPqMaximumLuminance) /
                                      kPqMaximumLuminance);
  transform.output = TransferFunction::pq;
  return transform;
}

std::uint32_t encode_pixel(std::uint32_t argb, const ColorTransform& transform) {
  const std::uint32_t alpha = argb >> 24U;
  if (alpha == 0) return 0;
  const double coverage = alpha / 255.0;
  std::array<double, 3> color{};
  for (int channel = 0; channel < 3; ++channel)
    color[static_cast<std::size_t>(channel)] = decode(
        std::min(1.0, ((argb >> (16U - 8U * static_cast<std::uint32_t>(channel))) & 0xffU) / 255.0 / coverage),
        transform.input, transform.input_exponent);
  Matrix3 matrix{};
  std::copy(transform.matrix.begin(), transform.matrix.end(), matrix.begin());
  color = multiply(matrix, color);
  const double peak = transform.peak;
  double maximum = 0.0;
  for (auto& value : color) {
    value *= transform.scale;
    maximum = std::max(maximum, value);
  }
  if (peak > 0.0 && maximum > 0.75 * peak) {
    const double knee = 0.75 * peak;
    const double mapped = knee + (peak - knee) * (1.0 - std::exp(-(maximum - knee) / (peak - knee)));
    for (auto& value : color) value *= mapped / maximum;
  }
  std::uint32_t pixel = alpha << 24U;
  for (int channel = 0; channel < 3; ++channel) {
    const double encoded = std::clamp(encode(color[static_cast<std::size_t>(channel)], transform.output,
                                             transform.output_exponent), 0.0, 1.0);
    pixel |= static_cast<std::uint32_t>(std::lround(encoded * coverage * 255.0))
             << (16U - 8U * static_cast<std::uint32_t>(channel));
  }
  return pixel;
}

}  // namespace zwwm::renderer
