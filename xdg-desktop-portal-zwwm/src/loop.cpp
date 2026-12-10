#include "loop.hpp"

#include <algorithm>
#include <stdexcept>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <vector>

Loop::Loop()
    : wake_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)),
      timer_(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)) {
  if (wake_ < 0 || timer_ < 0) throw std::runtime_error("could not create the portal event loop");
}

Loop::~Loop() {
  close(wake_);
  close(timer_);
}

void Loop::post(Task task) {
  {
    std::lock_guard lock(mutex_);
    tasks_.push_back(std::move(task));
  }
  const std::uint64_t one = 1;
  (void)write(wake_, &one, sizeof(one));
}

std::uint64_t Loop::after(std::chrono::milliseconds delay, Task task) {
  std::lock_guard lock(mutex_);
  const std::uint64_t id = next_timer_++;
  timers_.emplace(Clock::now() + delay, std::pair{id, std::move(task)});
  arm();
  return id;
}

void Loop::cancel(std::uint64_t timer) {
  std::lock_guard lock(mutex_);
  for (auto it = timers_.begin(); it != timers_.end(); ++it) {
    if (it->second.first != timer) continue;
    timers_.erase(it);
    break;
  }
  arm();
}

void Loop::arm() {
  itimerspec spec{};
  if (!timers_.empty()) {
    const auto wait = std::max(Clock::duration(std::chrono::nanoseconds(1)), timers_.begin()->first - Clock::now());
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(wait);
    spec.it_value.tv_sec = static_cast<time_t>(seconds.count());
    spec.it_value.tv_nsec = static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(wait - seconds).count());
    if (spec.it_value.tv_sec == 0 && spec.it_value.tv_nsec == 0) spec.it_value.tv_nsec = 1;
  }
  timerfd_settime(timer_, 0, &spec, nullptr);
}

bool Loop::drain() {
  std::uint64_t count = 0;
  (void)read(wake_, &count, sizeof(count));
  (void)read(timer_, &count, sizeof(count));
  std::vector<Task> due;
  {
    std::lock_guard lock(mutex_);
    while (!tasks_.empty()) {
      due.push_back(std::move(tasks_.front()));
      tasks_.pop_front();
    }
    const auto now = Clock::now();
    while (!timers_.empty() && timers_.begin()->first <= now) {
      due.push_back(std::move(timers_.begin()->second.second));
      timers_.erase(timers_.begin());
    }
    arm();
  }
  for (Task& task : due) task();
  return !due.empty();
}
