#pragma once

#include <cstdint>
#include <optional>
#include <sys/types.h>
#include <utility>
#include <vector>

#include "zwwm/output.hpp"
#include "zwwm/renderer/dmabuf.hpp"

namespace zwwm {

// A client DMA-BUF the capture is rendered into on the GPU; key identifies its wl_buffer.
struct CaptureTarget {
  const renderer::DmabufAttributes* dmabuf = nullptr;
  std::uint64_t key = 0;
  std::uint32_t x = 0, y = 0;
};

struct OutputCapture {
  OutputId output;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // Top-down pixels in native byte order: XRGB8888, or XBGR2101010 when ten_bit.
  std::vector<std::uint32_t> pixels;
  bool ten_bit = false;
  // Caller-set: probe fills only size and depth; a target receives the frame instead of pixels.
  bool probe = false;
  CaptureTarget target;
  // Caller-set: 10-bit readbacks of an HDR output carry its PQ BT.2020 signal, not tone-mapped sRGB.
  bool hdr_signal = false;
  // Filled by the backend: the GPU that renders the capture and the DMA-BUF layouts it renders into.
  std::optional<dev_t> device;
  std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabuf_formats;
  // An HDR output, with its SDR reference white and peak in cd/m².
  bool hdr = false;
  double reference_luminance = 0.0, maximum_luminance = 0.0;
};

}  // namespace zwwm
