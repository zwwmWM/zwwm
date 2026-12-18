#include "captures.hpp"

#include "loop.hpp"

#include <chrono>
#include <memory>
#include <utility>

Captures::Captures(CaptureClient& client, Loop& loop) : client_(client), loop_(loop) {
  client_.on_captured = [this](std::uint64_t id, CaptureFrame frame) { finish(id, std::move(frame)); };
  client_.on_failed = [this](std::uint64_t id) { finish(id, std::nullopt); };
}

void Captures::finish(std::uint64_t id, std::optional<CaptureFrame> frame) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  Pending& request = found->second;
  if (!frame && request.toplevel != 0 && ++request.attempts < 20) {
    request.timer = loop_.after(std::chrono::milliseconds(50), [this, id] {
      const auto again = pending_.find(id);
      if (again == pending_.end()) return;
      again->second.timer = 0;
      const auto& target = again->second.target;
      if (!client_.request_toplevel(id, again->second.toplevel, again->second.cursor, target ? &*target : nullptr))
        finish(id, std::nullopt);
    });
    return;
  }
  Done done = std::move(request.done);
  pending_.erase(found);
  if (done) done(std::move(frame));
}

std::uint64_t Captures::output(std::uint64_t output, bool cursor, Done done, std::optional<DmabufTarget> target) {
  const std::uint64_t id = next_++;
  pending_.emplace(id, Pending{.done = std::move(done)});
  if (client_.request_output(id, output, cursor, target ? &*target : nullptr)) return id;
  pending_.erase(id);
  return 0;
}

std::uint64_t Captures::toplevel(std::uint64_t toplevel, bool cursor, Done done, std::optional<DmabufTarget> target) {
  const std::uint64_t id = next_++;
  pending_.emplace(id, Pending{.done = std::move(done), .toplevel = toplevel, .cursor = cursor, .target = target});
  if (client_.request_toplevel(id, toplevel, cursor, target ? &*target : nullptr)) return id;
  pending_.erase(id);
  return 0;
}

void Captures::cancel(std::uint64_t id) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  if (found->second.timer != 0) loop_.cancel(found->second.timer);
  pending_.erase(found);
  client_.cancel(id);
}

void Captures::freeze(std::function<void(std::optional<std::vector<zwui::ScreenFrame>>)> done) {
  struct State {
    std::vector<zwui::ScreenFrame> frames;
    std::size_t waiting = 0;
    bool failed = false;
    std::function<void(std::optional<std::vector<zwui::ScreenFrame>>)> done;
  };
  auto state = std::make_shared<State>();
  state->done = std::move(done);
  const std::vector<MonitorSource> monitors = client_.monitors();
  state->frames.resize(monitors.size());
  state->waiting = monitors.size();
  if (monitors.empty()) {
    state->done(std::nullopt);
    return;
  }
  for (std::size_t index = 0; index < monitors.size(); ++index) {
    const MonitorSource monitor = monitors[index];
    const auto arrived = [state, index, monitor](std::optional<CaptureFrame> frame) {
      if (frame)
        state->frames[index] = {monitor.name, zwui::upright(to_bitmap(*frame), monitor.transform),
                                zwui::upright(to_hdr_bitmap(*frame), monitor.transform)};
      else state->failed = true;
      if (--state->waiting != 0) return;
      if (state->failed) state->done(std::nullopt);
      else state->done(std::move(state->frames));
    };
    if (output(monitor.id, false, arrived) == 0) arrived(std::nullopt);
  }
}

std::vector<zwui::WindowBox> Captures::windows() const {
  std::vector<zwui::WindowBox> result;
  for (const ToplevelSource& window : client_.toplevels())
    result.push_back({window.id, window.title, window.app_id, window.output,
                      {window.x, window.y, window.width, window.height}});
  return result;
}

vw::Bitmap to_bitmap(const CaptureFrame& frame) {
  if (frame.hdr && frame.ten_bit)
    return zwui::from_pq_xbgr2101010(frame.xrgb.data(), frame.width, frame.height, frame.width * 4U,
                                     frame.reference_luminance);
  if (frame.ten_bit) return zwui::from_xbgr2101010(frame.xrgb.data(), frame.width, frame.height, frame.width * 4U, false);
  return zwui::from_xrgb(frame.xrgb.data(), frame.width, frame.height, frame.width * 4U, false);
}

vw::Bitmap to_hdr_bitmap(const CaptureFrame& frame) {
  if (!frame.hdr || !frame.ten_bit) return {};
  return zwui::from_xbgr2101010(frame.xrgb.data(), frame.width, frame.height, frame.width * 4U, false);
}
