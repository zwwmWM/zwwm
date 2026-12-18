#pragma once

#include <vw/scene.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// vw::Bitmap helpers for captures, eight bits a channel (rgba) or sixteen
// (rgba16, from 10-bit outputs): build, crop, orient and encode.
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
vw::Bitmap make_deep_bitmap(std::uint32_t width, std::uint32_t height, std::vector<std::uint64_t> rgba16);
// XRGB8888 rows (wl_shm) into an opaque bitmap; flips when y_invert.
vw::Bitmap from_xrgb(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                     bool y_invert);
// XBGR2101010 rows into a sixteen-bit bitmap.
vw::Bitmap from_xbgr2101010(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                            bool y_invert);
// Tone-maps PQ BT.2020 to SDR sRGB BT.709, as zwwm does for 8-bit captures of HDR outputs.
class PqToSdr {
 public:
  explicit PqToSdr(double reference_luminance);
  // red, green, blue at sixteen bits, from an XBGR2101010 PQ word
  std::array<std::uint16_t, 3> rgb16(std::uint32_t word) const;

 private:
  std::array<float, 1024> linear_{};
  std::array<std::uint16_t, 4096> encode_{};
};
// XBGR2101010 PQ rows into a sixteen-bit SDR bitmap, for display and SDR formats.
vw::Bitmap from_pq_xbgr2101010(const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                               double reference_luminance);
vw::Bitmap crop(const vw::Bitmap& bitmap, Rect area);
// Turns a capture in wl_output buffer orientation upright; flipped transforms count as unflipped.
vw::Bitmap upright(const vw::Bitmap& bitmap, int wl_transform);
// The pixel's colour as 0-1 red, green, blue, at the bitmap's full depth.
std::array<double, 3> color_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y);
// The pixel as 8-bit RGBA (red in the low byte), for drawing.
std::uint32_t rgba8_at(const vw::Bitmap& bitmap, std::uint32_t x, std::uint32_t y);

// Formats by file extension: png and ppm (sixteen bits for deep bitmaps), bmp
// (eight). Empty on failure.
std::string encode(const vw::Bitmap& bitmap, std::string_view extension);
// PNG: RGB or RGBA, eight or sixteen bits a channel to match the bitmap (png.cpp).
// pq tags the samples as PQ BT.2020 (cICP), for HDR captures.
std::string encode_png(const vw::Bitmap& bitmap, bool pq = false);
bool supported_extension(std::string_view extension);
// Writes through a temporary file and a rename, readable by the owner only.
bool write_private(const std::filesystem::path& path, std::string_view bytes);

// $XDG_PICTURES_DIR (also from user-dirs.dirs), else ~/Pictures.
std::filesystem::path pictures_directory();
// "Screenshot_2026-12-10_14-03-22.png"
std::string timestamped_name(std::string_view extension = "png");

}  // namespace zwui
