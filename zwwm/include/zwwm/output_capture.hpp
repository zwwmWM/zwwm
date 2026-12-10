#pragma once

#include <cstdint>
#include <vector>

#include "zwwm/output.hpp"

namespace zwwm {

struct OutputCapture {
  OutputId output;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // Top-down pixels in native byte order: XRGB8888, or XBGR2101010 when ten_bit.
  std::vector<std::uint32_t> pixels;
  bool ten_bit = false;
};

}  // namespace zwwm
