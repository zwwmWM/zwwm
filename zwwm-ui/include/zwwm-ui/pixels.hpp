#pragma once

#include <vw/scene.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// 8-bit vw::Bitmap helpers: build, crop, orient and encode captures.
namespace zwui {

struct Rect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool empty() const { return width <= 0 || height <= 0; }
  bool contains(double px, double py) const { return px >= x && py >= y && px < x + width && py < y + height; }
};

vw::Bitmap make_bitmap(std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t> rgba);
// XRGB8888 rows (wl_shm) into an opaque bitmap; flips when y_invert.
vw::Bitmap from_xrgb(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                     bool y_invert);
vw::Bitmap crop(const vw::Bitmap& bitmap, Rect area);
// Turns a capture in wl_output buffer orientation upright; flipped transforms count as unflipped.
vw::Bitmap upright(const vw::Bitmap& bitmap, int wl_transform);
// The pixel's colour as 0-1 red, green, blue.
std::array<double, 3> color_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y);

// Formats by file extension: png, jpg/jpeg, bmp, tga, ppm. Empty on failure.
std::string encode(const vw::Bitmap& bitmap, std::string_view extension);
bool supported_extension(std::string_view extension);
// Writes through a temporary file and a rename, readable by the owner only.
bool write_private(const std::filesystem::path& path, std::string_view bytes);

// $XDG_PICTURES_DIR (also from user-dirs.dirs), else ~/Pictures.
std::filesystem::path pictures_directory();
// "Screenshot_2026-12-10_14-03-22.png"
std::string timestamped_name(std::string_view extension = "png");

}  // namespace zwui
