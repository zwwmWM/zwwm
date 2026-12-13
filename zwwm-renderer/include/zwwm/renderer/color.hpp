#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace zwwm::renderer {

enum class TransferFunction : std::uint32_t { linear = 0, srgb = 1, power = 2, pq = 3, hlg = 4, acescc = 5, acescct = 6 };
enum class View : std::uint32_t { none = 0, aces_1_3 = 1, aces_2_0 = 2 };

struct Chromaticity {
  double x = 0.0, y = 0.0;
  bool operator==(const Chromaticity&) const = default;
};

struct Primaries {
  Chromaticity red, green, blue, white;
  bool operator==(const Primaries&) const = default;
};

inline constexpr Primaries kBt709Primaries{{0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290}};
inline constexpr Primaries kBt2020Primaries{{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290}};
inline constexpr Primaries kDisplayP3Primaries{{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}, {0.3127, 0.3290}};
inline constexpr Primaries kAcesAp0Primaries{{0.7347, 0.2653}, {0.0, 1.0}, {0.0001, -0.0770}, {0.32168, 0.33767}};
inline constexpr Primaries kAcesAp1Primaries{{0.713, 0.293}, {0.165, 0.830}, {0.128, 0.044}, {0.32168, 0.33767}};
inline constexpr double kPqMaximumLuminance = 10000.0;
inline constexpr double kReferenceWhite = 203.0;

using Matrix3 = std::array<double, 9>;

struct ViewTable {
  std::uint32_t width = 0, height = 0;
  std::vector<std::uint32_t> words;
};

inline constexpr std::size_t kViewConstants = 64;

struct ColorTransform {
  std::array<float, 9> matrix{1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F};
  TransferFunction input = TransferFunction::srgb;
  float input_exponent = 1.0F;
  float scale = 1.0F;
  float peak = 0.0F;
  TransferFunction output = TransferFunction::srgb;
  float output_exponent = 1.0F;
  View view = View::none;
  std::array<float, kViewConstants> view_constants{};
  std::shared_ptr<const ViewTable> view_table;
  bool operator==(const ColorTransform&) const = default;
};

struct ImageDescription {
  TransferFunction transfer = TransferFunction::srgb;
  double exponent = 1.0;
  Primaries primaries = kBt709Primaries;
  double minimum_luminance = 0.2;
  double maximum_luminance = 80.0;
  double reference_luminance = 80.0;
  View view = View::none;
  bool operator==(const ImageDescription&) const = default;
};

[[nodiscard]] Matrix3 multiply(const Matrix3& left, const Matrix3& right);
[[nodiscard]] std::array<double, 3> multiply(const Matrix3& matrix, const std::array<double, 3>& vector);
[[nodiscard]] Matrix3 invert(const Matrix3& matrix);
[[nodiscard]] Matrix3 rgb_to_xyz(const Primaries& primaries);
[[nodiscard]] Matrix3 conversion_matrix(const Primaries& from, const Primaries& to);
[[nodiscard]] std::array<float, 9> to_float(const Matrix3& matrix);
[[nodiscard]] bool valid_primaries(const Primaries& primaries);

[[nodiscard]] double srgb_decode(double encoded);
[[nodiscard]] double srgb_encode(double linear);
[[nodiscard]] double pq_decode(double encoded);
[[nodiscard]] double pq_encode(double normalized);
[[nodiscard]] double acescc_decode(double encoded);
[[nodiscard]] double acescc_encode(double linear);
[[nodiscard]] double acescct_decode(double encoded);
[[nodiscard]] double acescct_encode(double linear);

[[nodiscard]] std::optional<ColorTransform> working_space_transform(const ImageDescription& description,
                                                                   bool extended_output,
                                                                   double output_reference = kReferenceWhite,
                                                                   double output_maximum = kReferenceWhite);
[[nodiscard]] std::array<double, 3> aces_1_3_view(const std::array<double, 3>& aces);
[[nodiscard]] std::array<double, 3> aces_2_0_view(const std::array<double, 3>& aces, double peak_luminance,
                                                  const Primaries& limiting);
[[nodiscard]] ColorTransform output_encoding(double reference_luminance, double maximum_luminance);
[[nodiscard]] std::uint32_t encode_pixel(std::uint32_t argb, const ColorTransform& transform);

}  // namespace zwwm::renderer
