#include "captures.hpp"

#include <memory>
#include <utility>

Captures::Captures(CaptureClient& client) : client_(client) {
  client_.on_captured = [this](std::uint64_t id, CaptureFrame frame) { finish(id, std::move(frame)); };
  client_.on_failed = [this](std::uint64_t id) { finish(id, std::nullopt); };
}

void Captures::finish(std::uint64_t id, std::optional<CaptureFrame> frame) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  Done done = std::move(found->second);
  pending_.erase(found);
  if (done) done(std::move(frame));
}

std::uint64_t Captures::output(std::uint64_t output, bool cursor, Done done) {
  const std::uint64_t id = next_++;
  pending_.emplace(id, std::move(done));
  if (client_.request_output(id, output, cursor)) return id;
  pending_.erase(id);
  return 0;
}

std::uint64_t Captures::toplevel(std::uint64_t toplevel, bool cursor, Done done) {
  const std::uint64_t id = next_++;
  pending_.emplace(id, std::move(done));
  if (client_.request_toplevel(id, toplevel, cursor)) return id;
  pending_.erase(id);
  return 0;
}

void Captures::cancel(std::uint64_t id) {
  if (pending_.erase(id) != 0) client_.cancel(id);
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
      if (frame) state->frames[index] = {monitor.name, zwui::upright(to_bitmap(*frame), monitor.transform)};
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
  return zwui::from_xrgb(frame.xrgb.data(), frame.width, frame.height, frame.width * 4U, false);
}
