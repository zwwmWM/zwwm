#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// A PipeWire video source fed with XRGB8888 frames. Callbacks arrive
// through `post`, on the portal loop.
class PipeWireStream {
 public:
  PipeWireStream(std::uint32_t width, std::uint32_t height, std::function<void(std::function<void()>)> post);
  ~PipeWireStream();
  PipeWireStream(const PipeWireStream&) = delete;
  PipeWireStream& operator=(const PipeWireStream&) = delete;

  bool start();
  bool submit(const std::vector<std::uint32_t>& xrgb, std::uint64_t seconds, std::uint32_t nanoseconds);
  std::uint32_t node_id() const;
  const std::string& error() const;

  std::function<void()> on_ready;
  std::function<void()> on_failed;
  std::function<void()> on_frame_needed;

 private:
  struct Impl;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::unique_ptr<Impl> impl_;
};
