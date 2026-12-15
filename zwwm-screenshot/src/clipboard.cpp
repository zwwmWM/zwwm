#include "clipboard.hpp"

#include <wlr-data-control-unstable-v1-zwayland-client.hpp>
#include <zwayland/client/core.hpp>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <linux/close_range.h>
#include <memory>
#include <poll.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

namespace protocol = zwayland::generated;
using zwayland::client::Proxy;

struct State {
  std::unique_ptr<zwayland::client::Display> display;
  Proxy* seat = nullptr;
  Proxy* manager = nullptr;
  std::string bytes;
  std::vector<std::string> mime_types;
  bool cancelled = false;
};

void write_all(int fd, const std::string& bytes) {
  const int flags = fcntl(fd, F_GETFL);
  if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
  for (std::size_t done = 0; done < bytes.size();) {
    const ssize_t count = write(fd, bytes.data() + done, bytes.size() - done);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) break;
    done += static_cast<std::size_t>(count);
  }
  close(fd);
}

struct Registry {
  State* state;
  void global(Proxy& registry, std::uint32_t name, std::string_view interface, std::uint32_t version) const {
    if (interface == protocol::wl_seat_interface.name && state->seat == nullptr)
      state->seat = zwayland::client::core::bind(*state->display, registry, name, protocol::wl_seat_interface,
                                                 std::min(version, 2U));
    else if (interface == protocol::zwlr_data_control_manager_v1_interface.name)
      state->manager = zwayland::client::core::bind(*state->display, registry, name,
                                                    protocol::zwlr_data_control_manager_v1_interface, 1);
  }
  void global_remove(Proxy&, std::uint32_t) const {}
};

struct Seat {
  void capabilities(Proxy&, std::uint32_t) const {}
  void name(Proxy&, const std::string&) const {}
};

struct Source {
  State* state;
  void send(Proxy&, const std::string&, int fd) const { write_all(fd, state->bytes); }
  void cancelled(Proxy&) const { state->cancelled = true; }
};

struct Device {
  State* state;
  void data_offer(Proxy&, Proxy* offer) const {
    if (offer != nullptr) protocol::zwlr_data_control_offer_v1_destroy(*state->display, offer->id);
  }
  void selection(Proxy&, Proxy*) const {}
  void finished(Proxy&) const { state->cancelled = true; }
  void primary_selection(Proxy&, Proxy*) const {}
};

struct Offer {
  void offer(Proxy&, const std::string&) const {}
};

bool serve(State& state) {
  protocol::wl_seat_observe(*state.display, Seat{});
  protocol::zwlr_data_control_source_v1_observe(*state.display, Source{&state});
  protocol::zwlr_data_control_device_v1_observe(*state.display, Device{&state});
  protocol::zwlr_data_control_offer_v1_observe(*state.display, Offer{});
  const std::uint32_t source = protocol::zwlr_data_control_manager_v1_create_data_source(*state.display, state.manager->id);
  for (const std::string& mime : state.mime_types)
    protocol::zwlr_data_control_source_v1_offer(*state.display, source, mime);
  const std::uint32_t device =
      protocol::zwlr_data_control_manager_v1_get_data_device(*state.display, state.manager->id, state.seat);
  protocol::zwlr_data_control_device_v1_set_selection(*state.display, device, state.display->find_proxy(source));
  if (!state.display->roundtrip() || state.cancelled) return false;
  // Tells the parent the selection is ours, then lets stdout go.
  if (write(STDOUT_FILENO, "1", 1) != 1) return false;
  const int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
  if (null >= 0) dup2(null, STDOUT_FILENO);
  while (!state.cancelled)
    if (!state.display->dispatch() || !state.display->flush()) break;
  return true;
}

}  // namespace

bool offer_clipboard(const std::string& executable, const std::string& bytes, const std::vector<std::string>& mime_types) {
  std::vector<std::string> arguments{executable, "--serve-clipboard"};
  arguments.insert(arguments.end(), mime_types.begin(), mime_types.end());
  std::vector<char*> argv;
  for (std::string& argument : arguments) argv.push_back(argument.data());
  argv.push_back(nullptr);
  int pipe_fds[2];
  int ready_fds[2];
  if (pipe2(pipe_fds, O_CLOEXEC) != 0) return false;
  if (pipe2(ready_fds, O_CLOEXEC) != 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    return false;
  }
  const pid_t child = fork();
  if (child < 0) {
    for (int fd : {pipe_fds[0], pipe_fds[1], ready_fds[0], ready_fds[1]}) close(fd);
    return false;
  }
  if (child == 0) {
    // Window capture leaves signals blocked and fds open; start the server clean.
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    std::signal(SIGPIPE, SIG_DFL);
    setsid();
    dup2(pipe_fds[0], STDIN_FILENO);
    dup2(ready_fds[1], STDOUT_FILENO);
    const int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null >= 0) dup2(null, STDERR_FILENO);
    syscall(SYS_close_range, 3U, ~0U, 0U);
    execv(argv[0], argv.data());
    _exit(127);
  }
  close(pipe_fds[0]);
  close(ready_fds[1]);
  std::signal(SIGPIPE, SIG_IGN);
  bool written = true;
  for (std::size_t done = 0; written && done < bytes.size();) {
    const ssize_t count = write(pipe_fds[1], bytes.data() + done, bytes.size() - done);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) written = false;
    else done += static_cast<std::size_t>(count);
  }
  close(pipe_fds[1]);
  char confirmed = 0;
  pollfd ready{ready_fds[0], POLLIN, 0};
  if (written && poll(&ready, 1, 3000) > 0 && read(ready_fds[0], &confirmed, 1) != 1) confirmed = 0;
  close(ready_fds[0]);
  return written && confirmed == '1';
}

int serve_clipboard(const std::vector<std::string>& mime_types) {
  State state;
  char buffer[65536];
  for (ssize_t count = 0; (count = read(STDIN_FILENO, buffer, sizeof(buffer))) != 0;) {
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) return EXIT_FAILURE;
    state.bytes.append(buffer, static_cast<std::size_t>(count));
  }
  std::signal(SIGHUP, SIG_IGN);
  std::signal(SIGPIPE, SIG_IGN);
  state.mime_types = mime_types;
  state.display = zwayland::client::Display::connect();
  if (state.display == nullptr) return EXIT_FAILURE;
  zwayland::client::core::observe_registry(*state.display, Registry{&state});
  if (zwayland::client::core::get_registry(*state.display) == nullptr || !state.display->roundtrip() ||
      state.seat == nullptr || state.manager == nullptr)
    return EXIT_FAILURE;
  return serve(state) ? EXIT_SUCCESS : EXIT_FAILURE;
}
