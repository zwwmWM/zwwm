#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ranges>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

namespace fs = std::filesystem;

constexpr const char* kTarget = "zwwm-session.target";
// xdg-desktop-portal.service requires graphical-session.target; without it screencast never starts.
constexpr std::string_view kTargetUnit = R"([Unit]
Description=zwwm compositor session
BindsTo=graphical-session.target
Wants=graphical-session-pre.target
After=graphical-session-pre.target
)";

std::string environment(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
}

bool executable(const fs::path& path) {
  std::error_code error;
  return fs::is_regular_file(path, error) && access(path.c_str(), X_OK) == 0;
}

std::optional<fs::path> find_program(std::string_view name) {
  for (const auto part : std::views::split(environment("PATH"), ':')) {
    const std::string_view directory(part);
    const fs::path candidate = fs::path(directory.empty() ? "." : directory) / name;
    if (executable(candidate)) return candidate;
  }
  return std::nullopt;
}

fs::path own_directory(std::string_view argv0) {
  std::error_code error;
  // FreeBSD has no /proc by default, so argv[0] stands in.
  fs::path self = fs::read_symlink("/proc/self/exe", error);
  if (error) self = argv0.contains('/') ? fs::path(argv0) : find_program(argv0).value_or(fs::path(argv0));
  const fs::path resolved = fs::canonical(self, error);
  return (error ? fs::absolute(self, error) : resolved).parent_path();
}

std::optional<fs::path> find_companion(const fs::path& directory, std::string_view name) {
  const fs::path bundled = directory / name;
  return executable(bundled) ? std::optional(bundled) : find_program(name);
}

void prepend_path(const char* name, const std::string& directory, const std::string& fallback) {
  std::string value = environment(name);
  if (value.empty()) value = fallback;
  if ((":" + value + ":").contains(":" + directory + ":")) return;
  setenv(name, (value.empty() ? directory : directory + ":" + value).c_str(), 1);
}

void export_environment(const fs::path& bin) {
  unsetenv("WAYLAND_DEBUG");
  setenv("XDG_CURRENT_DESKTOP", "zwwm", 1);
  setenv("XDG_SESSION_DESKTOP", "zwwm", 1);
  setenv("XDG_SESSION_TYPE", "wayland", 1);
  const fs::path data = bin.parent_path() / "share";
  const fs::path portals = data / "xdg-desktop-portal/portals";
  std::error_code error;
  if (!fs::is_directory(portals, error)) return;
  prepend_path("XDG_DATA_DIRS", data.string(), "/usr/local/share:/usr/share");
  if (bin.string().starts_with("/nix/store/")) prepend_path("NIX_XDG_DESKTOP_PORTAL_DIR", portals.string(), {});
}

std::vector<char*> argument_pointers(std::vector<std::string>& arguments) {
  std::vector<char*> pointers;
  for (std::string& argument : arguments) pointers.push_back(argument.data());
  pointers.push_back(nullptr);
  return pointers;
}

bool systemctl(std::vector<std::string> arguments, bool quiet = false) {
  arguments.insert(arguments.begin(), {"systemctl", "--user"});
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (quiet) {
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  }
  pid_t child = -1;
  const int failure = posix_spawnp(&child, "systemctl", &actions, nullptr, argument_pointers(arguments).data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (failure != 0) return false;
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) return false;
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool start_session_target() {
  if (!systemctl({"show-environment"}, true)) return false;
  std::string runtime = environment("XDG_RUNTIME_DIR");
  if (runtime.empty()) runtime = "/run/user/" + std::to_string(getuid());
  const fs::path units = fs::path(runtime) / "systemd/user";
  std::error_code error;
  fs::create_directories(units, error);
  std::ofstream(units / kTarget) << kTargetUnit;
  systemctl({"daemon-reload"});
  systemctl({"reset-failed", "xdg-desktop-portal.service"}, true);
  return systemctl({"start", kTarget});
}

bool has_session_bus() {
  if (!environment("DBUS_SESSION_BUS_ADDRESS").empty()) return true;
  std::error_code error;
  return fs::is_socket(fs::path(environment("XDG_RUNTIME_DIR")) / "bus", error);
}

int replace_process(std::vector<std::string> command) {
  execvp(command.front().c_str(), argument_pointers(command).data());
  std::fprintf(stderr, "zwwm-session: could not run %s: %s\n", command.front().c_str(), std::strerror(errno));
  return 127;
}

// Outlives a termination request, so the session target is always stopped after the compositor.
int supervise(std::vector<std::string> command) {
  sigset_t handled;
  sigset_t original;
  sigemptyset(&handled);
  for (const int number : {SIGCHLD, SIGHUP, SIGINT, SIGTERM}) sigaddset(&handled, number);
  std::signal(SIGCHLD, SIG_DFL);
  sigprocmask(SIG_BLOCK, &handled, &original);

  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
  posix_spawnattr_setsigmask(&attributes, &original);
  pid_t child = -1;
  const int failure = posix_spawn(&child, command.front().c_str(), nullptr, &attributes,
                                  argument_pointers(command).data(), environ);
  posix_spawnattr_destroy(&attributes);
  if (failure != 0) {
    std::fprintf(stderr, "zwwm-session: could not run %s: %s\n", command.front().c_str(), std::strerror(failure));
    return 127;
  }

  int status = 0;
  while (waitpid(child, &status, WNOHANG) != child) {
    int number = 0;
    if (sigwait(&handled, &number) != 0) continue;
    // The terminal already sends SIGINT to the compositor itself.
    if (number == SIGTERM || number == SIGHUP) kill(child, number);
  }
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  std::fprintf(stderr, "zwwm-session: zwwm was killed by signal %d\n", WTERMSIG(status));
  return 128 + WTERMSIG(status);
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path bin = own_directory(argc > 0 ? argv[0] : "zwwm-session");
  export_environment(bin);

  const auto compositor = find_companion(bin, "zwwm");
  if (!compositor) {
    std::fputs("zwwm-session: zwwm was not found\n", stderr);
    return 127;
  }
  std::vector<std::string> command{compositor->string()};
  if (const auto portal = find_companion(bin, "xdg-desktop-portal-zwwm"))
    command.insert(command.end(), {"--portal-helper", portal->string()});
  else
    command.emplace_back("--no-portal");
  for (int index = 1; index < argc; ++index) command.emplace_back(argv[index]);

  if (!has_session_bus() && find_program("dbus-run-session")) {
    command.insert(command.begin(), {"dbus-run-session", "--"});
    return replace_process(std::move(command));
  }
  if (!start_session_target()) return replace_process(std::move(command));
  const int status = supervise(std::move(command));
  systemctl({"stop", kTarget});
  return status;
}
