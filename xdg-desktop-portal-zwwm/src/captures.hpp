#pragma once

#include "capture_client.hpp"

#include <zwwm-ui/selection.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

// Routes CaptureClient results to per-request callbacks.
class Captures {
 public:
  using Done = std::function<void(std::optional<CaptureFrame>)>;

  explicit Captures(CaptureClient& client);

  CaptureClient& client() { return client_; }
  // 0 when the request could not be made; done is not called then.
  std::uint64_t output(std::uint64_t output, bool cursor, Done done);
  std::uint64_t toplevel(std::uint64_t toplevel, bool cursor, Done done);
  void cancel(std::uint64_t id);

  // Every output, frozen and upright, for the selection overlay; nullopt on failure.
  void freeze(std::function<void(std::optional<std::vector<zwui::ScreenFrame>>)> done);
  std::vector<zwui::WindowBox> windows() const;

 private:
  void finish(std::uint64_t id, std::optional<CaptureFrame> frame);

  CaptureClient& client_;
  std::unordered_map<std::uint64_t, Done> pending_;
  std::uint64_t next_ = 1;
};

vw::Bitmap to_bitmap(const CaptureFrame& frame);
