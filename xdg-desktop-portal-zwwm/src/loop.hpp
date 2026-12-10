#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>

// Deferred work and timers for vw::App: hand fd() and drain() to App::on_event.
class Loop {
 public:
  using Task = std::function<void()>;

  Loop();
  ~Loop();
  Loop(const Loop&) = delete;
  Loop& operator=(const Loop&) = delete;

  // Safe from any thread; runs on the loop thread.
  void post(Task task);
  std::uint64_t after(std::chrono::milliseconds delay, Task task);
  void cancel(std::uint64_t timer);

  int fd() const { return wake_; }
  int timer_fd() const { return timer_; }
  // Runs due work; true when anything ran.
  bool drain();

 private:
  using Clock = std::chrono::steady_clock;
  void arm();

  int wake_ = -1;
  int timer_ = -1;
  std::mutex mutex_;
  std::deque<Task> tasks_;
  std::multimap<Clock::time_point, std::pair<std::uint64_t, Task>> timers_;
  std::uint64_t next_timer_ = 1;
};
