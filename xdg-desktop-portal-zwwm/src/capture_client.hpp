#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <utility>
#include <vector>

class Loop;

struct ToplevelSource {
  std::uint64_t id = 0;
  std::string title;
  std::string app_id;
  // Decorated logical rectangle on `output`.
  int x = 0, y = 0, width = 0, height = 0;
  std::uint32_t state = 0;
  std::string output;
};

struct MonitorSource {
  std::uint64_t id = 0;
  std::string name;
  std::string description;
  int x = 0, y = 0;
  int width = 0, height = 0;
  int transform = 0;
};

struct DmabufPlane {
  int fd = -1;
  std::uint32_t offset = 0, stride = 0;
};

// A buffer the compositor renders the frame into on the GPU, such as a PipeWire DMA-BUF.
struct DmabufTarget {
  std::uint64_t key = 0;
  std::uint32_t format = 0, width = 0, height = 0;
  std::uint64_t modifier = 0;
  std::vector<DmabufPlane> planes;
};

// One captured frame, top row first: XRGB8888 words, or XBGR2101010 from a 10-bit output.
struct CaptureFrame {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint32_t> xrgb;
  bool ten_bit = false;
  // The frame went into the request's DmabufTarget; xrgb is empty.
  bool dmabuf = false;
  // The frame offered no layout matching the request's target, so nothing was captured;
  // dmabuf_device and dmabuf_modifiers say what it does take.
  bool unrendered = false;
  // What the compositor renders this source into: its GPU, and DRM format and modifier pairs.
  std::optional<dev_t> dmabuf_device;
  std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabuf_modifiers;
  // An HDR output, with its SDR reference white and peak in cd/m².
  bool hdr = false;
  std::uint32_t reference_luminance = 0, maximum_luminance = 0;
  std::uint64_t seconds = 0;
  std::uint32_t nanoseconds = 0;
};

// zwwm's privileged capture connection, authorized by the inherited capability socket.
class CaptureClient {
 public:
  struct Impl;

  CaptureClient(int capability_fd, Loop& loop);
  ~CaptureClient();
  CaptureClient(const CaptureClient&) = delete;
  CaptureClient& operator=(const CaptureClient&) = delete;

  bool start();
  // For vw::App::on_event.
  int fd() const;
  int capability_fd() const;
  bool drain();
  bool drain_capability();

  // Output 0 is the first output. With a target the frame is rendered into it on the GPU and
  // never falls back to shared memory; without one it arrives through shared memory.
  bool request_output(std::uint64_t request, std::uint64_t output = 0, bool cursor = false,
                      const DmabufTarget* target = nullptr);
  bool request_toplevel(std::uint64_t request, std::uint64_t toplevel, bool cursor = false,
                        const DmabufTarget* target = nullptr);
  void cancel(std::uint64_t request);
  // Drops the wl_buffer made for a target that is going away.
  void forget_target(std::uint64_t key);

  std::vector<ToplevelSource> toplevels() const;
  std::vector<MonitorSource> monitors() const;
  const MonitorSource* monitor(std::uint64_t id) const;
  std::uint32_t cursor_modes() const;
  const std::string& error() const;

  std::function<void(std::uint64_t request, CaptureFrame frame)> on_captured;
  std::function<void(std::uint64_t request)> on_failed;
  std::function<void()> on_toplevels_changed;
  std::function<void(std::uint64_t seconds, std::uint32_t nanoseconds)> on_presented;
  std::function<void()> on_disconnected;

 private:
  std::unique_ptr<Impl> impl_;
  mutable std::vector<MonitorSource> monitor_cache_;
};
