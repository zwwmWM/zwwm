#pragma once

#include "zwwm/unique_fd.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

namespace zwayland::server { class EventLoop; }

namespace zwwm {

enum class ConfigProblem : std::uint8_t { config, shaders };

// Keeps unsolved configuration problems on screen through the zwwm-notify helper.
class ConfigNotifier {
 public:
  explicit ConfigNotifier(zwayland::server::EventLoop* event_loop);
  ~ConfigNotifier();
  ConfigNotifier(const ConfigNotifier&) = delete;
  ConfigNotifier& operator=(const ConfigNotifier&) = delete;

  // Nothing is shown before this; the helper needs WAYLAND_DISPLAY and an output.
  void start();
  // An empty message marks the problem as solved.
  void report(ConfigProblem problem, const std::string& message);

 private:
  [[nodiscard]] std::string text() const;
  [[nodiscard]] bool send(const std::string& message) const;
  [[nodiscard]] bool spawn_helper();
  void update();
  void launch();
  void disconnect();
  void schedule_launch();

  zwayland::server::EventLoop* event_loop_;
  std::array<std::string, 2> problems_;
  UniqueFd socket_;
  std::chrono::steady_clock::time_point launched_at_;
  std::uint32_t retry_ms_ = 0;
  int retry_timer_ = -1;
  bool started_ = false;
};

}  // namespace zwwm
