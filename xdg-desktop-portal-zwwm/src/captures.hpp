#pragma once

#include "capture_client.hpp"

#include <zwwm-ui/selection.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

class Loop;

// Routes CaptureClient results to per-request callbacks. Window captures are
// retried: zwwm draws a window for capture only once it is asked for.
class Captures {
 public:
  using Done = std::function<void(std::optional<CaptureFrame>)>;

  Captures(CaptureClient& client, Loop& loop);

  CaptureClient& client() { return client_; }
  // 0 when the request could not be made; done is not called then.
  std::uint64_t output(std::uint64_t output, bool cursor, Done done, std::optional<DmabufTarget> target = std::nullopt);
  std::uint64_t toplevel(std::uint64_t toplevel, bool cursor, Done done,
                         std::optional<DmabufTarget> target = std::nullopt);
  void cancel(std::uint64_t id);

  // Every output, frozen and upright, for the selection overlay; nullopt on failure.
  void freeze(std::function<void(std::optional<std::vector<zwui::ScreenFrame>>)> done);
  std::vector<zwui::WindowBox> windows() const;

 private:
  struct Pending {
    Done done;
    // Non-zero for a window capture, which is retried.
    std::uint64_t toplevel = 0;
    bool cursor = false;
    std::optional<DmabufTarget> target;
    int attempts = 0;
    std::uint64_t timer = 0;
  };
  void finish(std::uint64_t id, std::optional<CaptureFrame> frame);

  CaptureClient& client_;
  Loop& loop_;
  std::unordered_map<std::uint64_t, Pending> pending_;
  std::uint64_t next_ = 1;
};

// At the frame's depth: sixteen bits a channel from a 10-bit output. SDR, tone-mapped from an HDR one.
vw::Bitmap to_bitmap(const CaptureFrame& frame);
// The frame as captured, PQ BT.2020 at sixteen bits; empty unless the source is HDR.
vw::Bitmap to_hdr_bitmap(const CaptureFrame& frame);
