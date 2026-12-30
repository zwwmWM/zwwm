#include "zwwm/config_notifier.hpp"

#include <zwayland/server/event_loop.hpp>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace zwwm {
namespace {

constexpr const char* kHelper = "zwwm-notify";
// The helper reads each message into a 4096-byte buffer.
constexpr std::size_t kMaximumMessage = 4096;
constexpr std::uint32_t kFirstRetryMs = 1000;
constexpr std::uint32_t kLongestRetryMs = 60000;
constexpr auto kStableAfter = std::chrono::seconds(10);

std::string helper_path() {
  std::error_code error;
  const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error) return kHelper;
  const auto bundled = self.parent_path() / kHelper;
  return access(bundled.c_str(), X_OK) == 0 ? bundled.string() : std::string(kHelper);
}

void clip(std::string& message) {
  if (message.size() <= kMaximumMessage) return;
  std::size_t size = kMaximumMessage;
  while (size > 0 && (static_cast<unsigned char>(message[size]) & 0xc0U) == 0x80U) --size;
  message.resize(size);
}

}  // namespace

ConfigNotifier::ConfigNotifier(zwayland::server::EventLoop* event_loop) : event_loop_(event_loop) {}

ConfigNotifier::~ConfigNotifier() {
  disconnect();
  if (retry_timer_ >= 0) event_loop_->remove(retry_timer_);
}

void ConfigNotifier::start() {
  started_ = true;
  update();
}

void ConfigNotifier::report(ConfigProblem problem, const std::string& message) {
  auto& current = problems_[static_cast<std::size_t>(problem)];
  if (current == message) return;
  current = message;
  if (!message.empty()) std::fprintf(stderr, "zwwm: %s\n", message.c_str());
  update();
}

std::string ConfigNotifier::text() const {
  std::string joined;
  for (const auto& problem : problems_) {
    if (problem.empty()) continue;
    if (!joined.empty()) joined += '\n';
    joined += problem;
  }
  clip(joined);
  return joined;
}

void ConfigNotifier::update() {
  if (!started_) return;
  const std::string message = text();
  if (message.empty()) {
    disconnect();
    if (retry_timer_ >= 0) event_loop_->remove(std::exchange(retry_timer_, -1));
    retry_ms_ = 0;
    return;
  }
  if (socket_) {
    // A helper that is gone or stuck is replaced, and starts with the current text.
    if (!send(message)) schedule_launch();
  } else if (retry_timer_ < 0) {
    launch();
  }
}

bool ConfigNotifier::send(const std::string& message) const {
  return ::send(socket_.get(), message.data(), message.size(), MSG_DONTWAIT | MSG_NOSIGNAL) >= 0;
}

void ConfigNotifier::disconnect() {
  if (!socket_) return;
  event_loop_->remove(socket_.get());
  socket_.reset();
}

void ConfigNotifier::schedule_launch() {
  disconnect();
  if (retry_timer_ >= 0) return;
  // Backs off while the helper keeps failing, such as in a build without vw.
  const bool stable = std::chrono::steady_clock::now() - launched_at_ > kStableAfter;
  retry_ms_ = retry_ms_ == 0 || stable ? kFirstRetryMs : std::min(retry_ms_ * 2, kLongestRetryMs);
  retry_timer_ = event_loop_->add_timer(retry_ms_, [this] {
    retry_timer_ = -1;
    launch();
  });
}

void ConfigNotifier::launch() {
  launched_at_ = std::chrono::steady_clock::now();
  if (!spawn_helper()) {
    std::fprintf(stderr, "zwwm: could not start %s: %s\n", kHelper, std::strerror(errno));
    schedule_launch();
    return;
  }
  // The helper never writes, so a readable socket means it exited.
  event_loop_->add_fd(socket_.get(), zwayland::server::kEventReadable, [this](int, int) {
    schedule_launch();
    return true;
  });
  if (!send(text())) schedule_launch();
}

bool ConfigNotifier::spawn_helper() {
  int sockets[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0) return false;
  socket_.reset(sockets[0]);
  const UniqueFd helper_end(sockets[1]);
  const std::string helper = helper_path();
  const pid_t child = fork();
  if (child < 0) {
    socket_.reset();
    return false;
  }
  if (child == 0) {
    // The second fork hands the helper to init, so the compositor never has to reap it.
    const pid_t grandchild = fork();
    if (grandchild != 0) _exit(grandchild < 0 ? 126 : 0);
    sigset_t none;
    sigemptyset(&none);
    (void)sigprocmask(SIG_SETMASK, &none, nullptr);
    if (dup2(helper_end.get(), STDIN_FILENO) < 0) _exit(126);
    execlp(helper.c_str(), helper.c_str(), static_cast<char*>(nullptr));
    constexpr std::string_view failure = "zwwm: could not run zwwm-notify\n";
    [[maybe_unused]] const auto written = write(STDERR_FILENO, failure.data(), failure.size());
    _exit(127);
  }
  while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
  return true;
}

}  // namespace zwwm
