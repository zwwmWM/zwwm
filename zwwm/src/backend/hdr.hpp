#pragma once

#include "zwwm/renderer/color.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace zwwm::backend_hdr {

struct DisplayColor {
  bool pq = false;
  bool bt2020 = false;
  bool has_primaries = false;
  renderer::Primaries primaries = renderer::kBt2020Primaries;
  double maximum_luminance = 0.0;
  double maximum_average = 0.0;
  double minimum_luminance = 0.0;
};

inline DisplayColor parse_edid(std::span<const std::uint8_t> edid) {
  DisplayColor color;
  if (edid.size() < 128) return color;
  const auto bits = [&](std::size_t high, std::size_t low, unsigned shift) {
    return ((static_cast<unsigned>(edid[high]) << 2U) | ((edid[low] >> shift) & 3U)) / 1024.0;
  };
  const renderer::Primaries primaries{{bits(27, 25, 6), bits(28, 25, 4)}, {bits(29, 25, 2), bits(30, 25, 0)},
                                      {bits(31, 26, 6), bits(32, 26, 4)}, {bits(33, 26, 2), bits(34, 26, 0)}};
  if (renderer::valid_primaries(primaries)) {
    color.primaries = primaries;
    color.has_primaries = true;
  }
  for (std::size_t block = 128; block + 128 <= edid.size(); block += 128) {
    if (edid[block] != 0x02) continue;
    const std::size_t end = block + std::min<std::size_t>(edid[block + 2], 127);
    for (std::size_t at = block + 4; at < end;) {
      const unsigned tag = edid[at] >> 5U;
      const std::size_t length = edid[at] & 31U;
      if (at + 1 + length > end) break;
      const auto* data = edid.data() + at + 1;
      if (tag == 7 && length >= 2) {
        if (data[0] == 0x05) color.bt2020 = (data[1] & 0x80U) != 0;
        if (data[0] == 0x06 && length >= 3) {
          color.pq = (data[1] & 0x04U) != 0;
          if (length >= 4 && data[3] != 0) color.maximum_luminance = 50.0 * std::pow(2.0, data[3] / 32.0);
          if (length >= 5 && data[4] != 0) color.maximum_average = 50.0 * std::pow(2.0, data[4] / 32.0);
          if (length >= 6 && color.maximum_luminance > 0.0)
            color.minimum_luminance = color.maximum_luminance * std::pow(data[5] / 255.0, 2.0) / 100.0;
        }
      }
      at += 1 + length;
    }
  }
  return color;
}

}  // namespace zwwm::backend_hdr
