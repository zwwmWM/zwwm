#include "zwwm-ui/pixels.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace zwui {
namespace {

std::string lower(std::string_view text) {
  std::string result(text);
  std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return result;
}

// Builds a bitmap of the same depth as `like` from a pixel function over the new size.
template <typename Source>
vw::Bitmap remap(const vw::Bitmap& like, std::uint32_t width, std::uint32_t height, Source source) {
  const std::size_t count = static_cast<std::size_t>(width) * height;
  if (like.rgba16) {
    std::vector<std::uint64_t> pixels(count);
    for (std::uint32_t y = 0; y < height; ++y)
      for (std::uint32_t x = 0; x < width; ++x) {
        const auto [sx, sy] = source(x, y);
        pixels[static_cast<std::size_t>(y) * width + x] = (*like.rgba16)[static_cast<std::size_t>(sy) * like.width + sx];
      }
    return make_deep_bitmap(width, height, std::move(pixels));
  }
  std::vector<std::uint32_t> pixels(count);
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto [sx, sy] = source(x, y);
      pixels[static_cast<std::size_t>(y) * width + x] = (*like.rgba)[static_cast<std::size_t>(sy) * like.width + sx];
    }
  return make_bitmap(width, height, std::move(pixels));
}

}  // namespace

vw::Bitmap make_bitmap(std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t> rgba) {
  return vw::Bitmap{.width = width, .height = height,
                    .rgba = std::make_shared<const std::vector<std::uint32_t>>(std::move(rgba))};
}

vw::Bitmap make_deep_bitmap(std::uint32_t width, std::uint32_t height, std::vector<std::uint64_t> rgba16) {
  return vw::Bitmap{.width = width, .height = height,
                    .rgba16 = std::make_shared<const std::vector<std::uint64_t>>(std::move(rgba16))};
}

vw::Bitmap from_xrgb(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                     bool y_invert) {
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint32_t row = y_invert ? height - 1 - y : y;
    const unsigned char* source = bytes + static_cast<std::size_t>(row) * stride;
    std::uint32_t* target = pixels.data() + static_cast<std::size_t>(y) * width;
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint32_t value;
      std::memcpy(&value, source + static_cast<std::size_t>(x) * 4U, sizeof(value));
      target[x] = ((value >> 16U) & 0xffU) | (value & 0xff00U) | ((value & 0xffU) << 16U) | 0xff000000U;
    }
  }
  return make_bitmap(width, height, std::move(pixels));
}

vw::Bitmap from_xbgr2101010(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                            bool y_invert) {
  std::vector<std::uint64_t> pixels(static_cast<std::size_t>(width) * height);
  const auto* bytes = static_cast<const unsigned char*>(data);
  const auto widen = [](std::uint32_t value) { return static_cast<std::uint64_t>((value << 6U) | (value >> 4U)); };
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint32_t row = y_invert ? height - 1 - y : y;
    const unsigned char* source = bytes + static_cast<std::size_t>(row) * stride;
    std::uint64_t* target = pixels.data() + static_cast<std::size_t>(y) * width;
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint32_t word;
      std::memcpy(&word, source + static_cast<std::size_t>(x) * 4U, sizeof(word));
      target[x] = widen(word & 0x3ffU) | (widen((word >> 10U) & 0x3ffU) << 16U) |
                  (widen((word >> 20U) & 0x3ffU) << 32U) | (0xffffULL << 48U);
    }
  }
  return make_deep_bitmap(width, height, std::move(pixels));
}

PqToSdr::PqToSdr(double reference_luminance) {
  const double reference = std::max(reference_luminance, 1.0);
  for (std::size_t code = 0; code < linear_.size(); ++code) {
    const double power = std::pow(static_cast<double>(code) / 1023.0, 1.0 / 78.84375);
    const double nits = 10000.0 * std::pow(std::max(power - 0.8359375, 0.0) / (18.8515625 - 18.6875 * power), 1.0 / 0.1593017578125);
    linear_[code] = static_cast<float>(nits / reference);
  }
  for (std::size_t index = 0; index < encode_.size(); ++index) {
    const double value = static_cast<double>(index) / (encode_.size() - 1);
    const double encoded = value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
    encode_[index] = static_cast<std::uint16_t>(std::lround(std::clamp(encoded, 0.0, 1.0) * 65535.0));
  }
}

std::array<std::uint16_t, 3> PqToSdr::rgb16(std::uint32_t word) const {
  constexpr std::array<std::array<float, 3>, 3> matrix{{{1.6604910F, -0.5876411F, -0.0728499F},
                                                       {-0.1245505F, 1.1328999F, -0.0083494F},
                                                       {-0.0181508F, -0.1005789F, 1.1187297F}}};
  const std::array<float, 3> wide{linear_[word & 0x3ffU], linear_[(word >> 10U) & 0x3ffU],
                                  linear_[(word >> 20U) & 0x3ffU]};
  std::array<float, 3> rgb{};
  for (std::size_t row = 0; row < 3; ++row)
    rgb[row] = std::max(0.0F, matrix[row][0] * wide[0] + matrix[row][1] * wide[1] + matrix[row][2] * wide[2]);
  // The compositor's shoulder at peak 1: values above 0.75 roll off towards white.
  const float maximum = std::max({rgb[0], rgb[1], rgb[2]});
  constexpr float knee = 0.75F, range = 0.25F;
  const float scale = maximum <= knee ? 1.0F : (knee + range * (1.0F - std::exp(-(maximum - knee) / range))) / maximum;
  const auto last = static_cast<float>(encode_.size() - 1);
  std::array<std::uint16_t, 3> result{};
  for (std::size_t channel = 0; channel < 3; ++channel)
    result[channel] = encode_[static_cast<std::size_t>(std::lround(std::clamp(rgb[channel] * scale, 0.0F, 1.0F) * last))];
  return result;
}

vw::Bitmap from_pq_xbgr2101010(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                               double reference_luminance) {
  const PqToSdr mapper(reference_luminance);
  std::vector<std::uint64_t> pixels(static_cast<std::size_t>(width) * height);
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::uint32_t y = 0; y < height; ++y) {
    const unsigned char* source = bytes + static_cast<std::size_t>(y) * stride;
    std::uint64_t* target = pixels.data() + static_cast<std::size_t>(y) * width;
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint32_t word;
      std::memcpy(&word, source + static_cast<std::size_t>(x) * 4U, sizeof(word));
      const auto rgb = mapper.rgb16(word);
      target[x] = rgb[0] | (static_cast<std::uint64_t>(rgb[1]) << 16U) | (static_cast<std::uint64_t>(rgb[2]) << 32U) |
                  (0xffffULL << 48U);
    }
  }
  return make_deep_bitmap(width, height, std::move(pixels));
}

vw::Bitmap crop(const vw::Bitmap& bitmap, Rect area) {
  if (bitmap.empty()) return {};
  const int width = static_cast<int>(bitmap.width);
  const int height = static_cast<int>(bitmap.height);
  const int left = std::clamp(area.x, 0, width);
  const int top = std::clamp(area.y, 0, height);
  const int right = std::clamp(area.x + area.width, left, width);
  const int bottom = std::clamp(area.y + area.height, top, height);
  if (right <= left || bottom <= top) return {};
  return remap(bitmap, static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top),
               [left, top](std::uint32_t x, std::uint32_t y) {
                 return std::pair{x + static_cast<std::uint32_t>(left), y + static_cast<std::uint32_t>(top)};
               });
}

vw::Bitmap upright(const vw::Bitmap& bitmap, int wl_transform) {
  const int turn = wl_transform & 3;
  if (turn == 0 || bitmap.empty()) return bitmap;
  const std::uint32_t bw = bitmap.width;
  const std::uint32_t bh = bitmap.height;
  const bool swap = turn != 2;
  return remap(bitmap, swap ? bh : bw, swap ? bw : bh, [turn, bw, bh](std::uint32_t x, std::uint32_t y) {
    if (turn == 1) return std::pair{bw - 1 - y, x};
    if (turn == 2) return std::pair{bw - 1 - x, bh - 1 - y};
    return std::pair{y, bh - 1 - x};
  });
}

std::uint32_t rgba8_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y) {
  if (bitmap.empty() || x >= bitmap.width || y >= bitmap.height) return 0xff000000U;
  const std::size_t index = static_cast<std::size_t>(y) * bitmap.width + x;
  if (bitmap.rgba16) {
    const std::uint64_t value = (*bitmap.rgba16)[index];
    return static_cast<std::uint32_t>(((value >> 8U) & 0xffU) | (((value >> 24U) & 0xffU) << 8U) |
                                      (((value >> 40U) & 0xffU) << 16U) | (((value >> 56U) & 0xffU) << 24U));
  }
  return (*bitmap.rgba)[index];
}

std::array<double, 3> color_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y) {
  if (bitmap.empty() || x >= bitmap.width || y >= bitmap.height) return {0, 0, 0};
  const std::size_t index = static_cast<std::size_t>(y) * bitmap.width + x;
  if (bitmap.rgba16) {
    const std::uint64_t value = (*bitmap.rgba16)[index];
    return {static_cast<double>(value & 0xffffU) / 65535.0, static_cast<double>((value >> 16U) & 0xffffU) / 65535.0,
            static_cast<double>((value >> 32U) & 0xffffU) / 65535.0};
  }
  const std::uint32_t value = (*bitmap.rgba)[index];
  return {static_cast<double>(value & 0xffU) / 255.0, static_cast<double>((value >> 8U) & 0xffU) / 255.0,
          static_cast<double>((value >> 16U) & 0xffU) / 255.0};
}

bool supported_extension(std::string_view extension) {
  const std::string name = lower(extension);
  return name == "png" || name == "bmp" || name == "ppm";
}

std::string encode(const vw::Bitmap& bitmap, std::string_view extension) {
  if (bitmap.empty()) return {};
  const std::string name = lower(extension);
  if (name == "png") return encode_png(bitmap);
  const std::size_t width = bitmap.width, height = bitmap.height;
  std::string bytes;
  if (name == "ppm") {
    // Sixteen bits a sample (big-endian) for deep bitmaps, eight otherwise.
    const bool deep = static_cast<bool>(bitmap.rgba16);
    bytes = "P6\n" + std::to_string(width) + ' ' + std::to_string(height) + (deep ? "\n65535\n" : "\n255\n");
    bytes.reserve(bytes.size() + width * height * (deep ? 6 : 3));
    for (std::size_t index = 0; index < width * height; ++index)
      for (const unsigned shift : {0U, 1U, 2U}) {
        if (deep) {
          const auto sample = static_cast<std::uint32_t>(((*bitmap.rgba16)[index] >> (16U * shift)) & 0xffffU);
          bytes.push_back(static_cast<char>(sample >> 8U));
          bytes.push_back(static_cast<char>(sample & 0xffU));
        } else {
          bytes.push_back(static_cast<char>(((*bitmap.rgba)[index] >> (8U * shift)) & 0xffU));
        }
      }
    return bytes;
  }
  if (name == "bmp") {
    // 24-bit BGR, bottom row first, rows padded to four bytes; BMP has no deeper format here.
    const std::size_t row = (width * 3 + 3) & ~std::size_t{3};
    const std::size_t image = row * height;
    const auto le = [&bytes](std::uint32_t value, int count) {
      for (int i = 0; i < count; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xffU));
    };
    bytes = "BM";
    le(static_cast<std::uint32_t>(54 + image), 4);
    le(0, 4);
    le(54, 4);
    le(40, 4);
    le(static_cast<std::uint32_t>(width), 4);
    le(static_cast<std::uint32_t>(height), 4);
    le(1, 2);
    le(24, 2);
    le(0, 4);
    le(static_cast<std::uint32_t>(image), 4);
    le(2835, 4);
    le(2835, 4);
    le(0, 4);
    le(0, 4);
    for (std::size_t y = height; y-- > 0;) {
      for (std::size_t x = 0; x < width; ++x) {
        const std::uint32_t value = rgba8_at(bitmap, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
        for (const unsigned shift : {16U, 8U, 0U}) bytes.push_back(static_cast<char>((value >> shift) & 0xffU));
      }
      bytes.append(row - width * 3, '\0');
    }
    return bytes;
  }
  return {};
}

bool write_private(const std::filesystem::path& path, std::string_view bytes) {
  std::string temporary = path.string() + ".XXXXXX";
  const int fd = mkstemp(temporary.data());
  if (fd < 0) return false;
  bool written = fchmod(fd, S_IRUSR | S_IWUSR) == 0;
  for (std::size_t done = 0; written && done < bytes.size();) {
    const ssize_t count = write(fd, bytes.data() + done, bytes.size() - done);
    if (count <= 0) written = false;
    else done += static_cast<std::size_t>(count);
  }
  written = fsync(fd) == 0 && written;
  written = close(fd) == 0 && written;
  if (written && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
  unlink(temporary.c_str());
  return false;
}

std::filesystem::path pictures_directory() {
  const char* home_env = std::getenv("HOME");
  const std::filesystem::path home = home_env != nullptr && *home_env != '\0' ? home_env : "/";
  if (const char* value = std::getenv("XDG_PICTURES_DIR"); value != nullptr && *value != '\0') return value;
  const char* config_env = std::getenv("XDG_CONFIG_HOME");
  const std::filesystem::path config = config_env != nullptr && *config_env != '\0' ? std::filesystem::path(config_env)
                                                                                   : home / ".config";
  std::ifstream dirs(config / "user-dirs.dirs");
  for (std::string line; std::getline(dirs, line);) {
    constexpr std::string_view key = "XDG_PICTURES_DIR=";
    if (!line.starts_with(key)) continue;
    std::string value = line.substr(key.size());
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
    if (value.starts_with("$HOME")) return home / std::filesystem::path(value.substr(5)).relative_path();
    if (value.starts_with('/')) return value;
  }
  return home / "Pictures";
}

std::string timestamped_name(std::string_view extension) {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &local);
  return "Screenshot_" + std::string(stamp) + "." + std::string(extension);
}

}  // namespace zwui
