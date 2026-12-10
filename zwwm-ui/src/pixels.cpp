#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include "zwwm-ui/pixels.hpp"

#include <algorithm>
#include <cctype>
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

std::uint32_t pixel(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y) {
  return (*bitmap.rgba)[static_cast<std::size_t>(y) * bitmap.width + x];
}

std::string lower(std::string_view text) {
  std::string result(text);
  std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return result;
}

void append(void* context, void* data, int size) {
  if (size > 0) static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
}

}  // namespace

vw::Bitmap make_bitmap(std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t> rgba) {
  return vw::Bitmap{.width = width, .height = height,
                    .rgba = std::make_shared<const std::vector<std::uint32_t>>(std::move(rgba))};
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

vw::Bitmap crop(const vw::Bitmap& bitmap, Rect area) {
  if (bitmap.empty() || !bitmap.rgba) return {};
  const int width = static_cast<int>(bitmap.width);
  const int height = static_cast<int>(bitmap.height);
  const int left = std::clamp(area.x, 0, width);
  const int top = std::clamp(area.y, 0, height);
  const int right = std::clamp(area.x + area.width, left, width);
  const int bottom = std::clamp(area.y + area.height, top, height);
  if (right <= left || bottom <= top) return {};
  std::vector<std::uint32_t> pixels;
  pixels.reserve(static_cast<std::size_t>(right - left) * static_cast<std::size_t>(bottom - top));
  for (int y = top; y < bottom; ++y) {
    const auto row = bitmap.rgba->begin() + static_cast<std::ptrdiff_t>(y) * width;
    pixels.insert(pixels.end(), row + left, row + right);
  }
  return make_bitmap(static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top),
                     std::move(pixels));
}

vw::Bitmap upright(const vw::Bitmap& bitmap, int wl_transform) {
  const int turn = wl_transform & 3;
  if (turn == 0 || bitmap.empty() || !bitmap.rgba) return bitmap;
  const std::uint32_t bw = bitmap.width;
  const std::uint32_t bh = bitmap.height;
  const bool swap = turn != 2;
  const std::uint32_t width = swap ? bh : bw;
  const std::uint32_t height = swap ? bw : bh;
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint32_t sx = x;
      std::uint32_t sy = y;
      if (turn == 1) { sx = bw - 1 - y; sy = x; }
      else if (turn == 2) { sx = bw - 1 - x; sy = bh - 1 - y; }
      else { sx = y; sy = bh - 1 - x; }
      pixels[static_cast<std::size_t>(y) * width + x] = pixel(bitmap, sx, sy);
    }
  }
  return make_bitmap(width, height, std::move(pixels));
}

std::array<double, 3> color_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y) {
  if (bitmap.empty() || !bitmap.rgba || x >= bitmap.width || y >= bitmap.height) return {0, 0, 0};
  const std::uint32_t value = pixel(bitmap, x, y);
  return {static_cast<double>(value & 0xffU) / 255.0, static_cast<double>((value >> 8U) & 0xffU) / 255.0,
          static_cast<double>((value >> 16U) & 0xffU) / 255.0};
}

bool supported_extension(std::string_view extension) {
  const std::string name = lower(extension);
  return name == "png" || name == "jpg" || name == "jpeg" || name == "bmp" || name == "tga" || name == "ppm";
}

std::string encode(const vw::Bitmap& bitmap, std::string_view extension) {
  if (bitmap.empty() || !bitmap.rgba) return {};
  const int width = static_cast<int>(bitmap.width);
  const int height = static_cast<int>(bitmap.height);
  std::vector<unsigned char> rgb(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3U);
  for (std::size_t index = 0; index < bitmap.rgba->size(); ++index) {
    const std::uint32_t value = (*bitmap.rgba)[index];
    rgb[index * 3U] = static_cast<unsigned char>(value & 0xffU);
    rgb[index * 3U + 1U] = static_cast<unsigned char>((value >> 8U) & 0xffU);
    rgb[index * 3U + 2U] = static_cast<unsigned char>((value >> 16U) & 0xffU);
  }
  const std::string name = lower(extension);
  std::string bytes;
  int result = 0;
  if (name == "png") result = stbi_write_png_to_func(append, &bytes, width, height, 3, rgb.data(), width * 3);
  else if (name == "bmp") result = stbi_write_bmp_to_func(append, &bytes, width, height, 3, rgb.data());
  else if (name == "tga") result = stbi_write_tga_to_func(append, &bytes, width, height, 3, rgb.data());
  else if (name == "jpg" || name == "jpeg")
    result = stbi_write_jpg_to_func(append, &bytes, width, height, 3, rgb.data(), 90);
  else if (name == "ppm") {
    bytes = "P6\n" + std::to_string(width) + ' ' + std::to_string(height) + "\n255\n";
    bytes.append(reinterpret_cast<const char*>(rgb.data()), rgb.size());
    result = 1;
  }
  return result == 0 ? std::string{} : bytes;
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
