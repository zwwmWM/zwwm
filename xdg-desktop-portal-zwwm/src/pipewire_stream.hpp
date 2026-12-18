#pragma once

#include "capture_client.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <utility>
#include <vector>

// A PipeWire video source. Frames go zero-copy into DMA-BUFs the compositor renders into
// (acquire, then present); consumers without DMA-BUF support get shared memory written from
// XRGB8888 / XBGR2101010 pixels (submit).
// Callbacks arrive through `post`, on the portal loop.
class PipeWireStream {
 public:
  struct Options {
    // A 10-bit or HDR source: 16-bit and 10-bit formats are offered ahead of 8-bit.
    bool deep = false;
    // An HDR source, with its reference white in cd/m². 10-bit DMA-BUFs are PQ BT.2020, and so are
    // shared-memory frames when ten_bit (the compositor reads them back as PQ).
    bool hdr = false;
    bool ten_bit = false;
    std::uint32_t reference_luminance = 203;
    // The compositor's capture GPU, and the DRM format and modifier pairs it renders into.
    std::optional<dev_t> device;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabuf_modifiers;
  };

  PipeWireStream(std::uint32_t width, std::uint32_t height, Options options,
                 std::function<void(std::function<void()>)> post);
  ~PipeWireStream();
  PipeWireStream(const PipeWireStream&) = delete;
  PipeWireStream& operator=(const PipeWireStream&) = delete;

  bool start();
  // A DMA-BUF for the next frame when one was negotiated; held until present or submit.
  std::optional<DmabufTarget> acquire();
  bool present(std::uint64_t key, std::uint64_t seconds, std::uint32_t nanoseconds);
  bool submit(const std::vector<std::uint32_t>& pixels, bool ten_bit, std::uint64_t seconds, std::uint32_t nanoseconds);
  // The source switched between SDR and HDR: renegotiates the colorimetry.
  void set_hdr(bool hdr, std::uint32_t reference_luminance);
  bool hdr() const;
  // A DMA-BUF format was negotiated: frames must come through acquire and present.
  bool dmabuf() const;
  // The source moved to another GPU or set of layouts: allocates there and renegotiates.
  void set_source(std::optional<dev_t> device, std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabuf_modifiers);
  std::optional<dev_t> source() const;
  std::uint32_t node_id() const;
  const std::string& error() const;

  std::function<void()> on_ready;
  std::function<void()> on_failed;
  std::function<void()> on_frame_needed;
  // A DMA-BUF from acquire went away; its key is not reused.
  std::function<void(std::uint64_t key)> on_buffer_removed;

 private:
  struct Impl;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::unique_ptr<Impl> impl_;
};
