#include "access_portal.hpp"
#include "bus.hpp"
#include "capture_client.hpp"
#include "captures.hpp"
#include "dialogs.hpp"
#include "file_chooser_portal.hpp"
#include "loop.hpp"
#include "screencast_portal.hpp"
#include "screenshot_portal.hpp"
#include "settings_portal.hpp"

#include <zwwm-ui/selection.hpp>
#include <zwwm-ui/theme.hpp>

#include <vw/app.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::array<const char*, 7> kActivationVariables{
    "WAYLAND_DISPLAY", "DISPLAY", "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP",
    "XDG_SESSION_TYPE", "XDG_DATA_DIRS", "NIX_XDG_DESKTOP_PORTAL_DIR"};

bool publish_activation_environment(sd_bus* bus) {
  std::vector<std::pair<std::string, std::string>> environment;
  for (const char* name : kActivationVariables) {
    const char* value = std::getenv(name);
    if (value != nullptr && *value != '\0') environment.emplace_back(name, value);
  }

  sd_bus_message* message = nullptr;
  int r = sd_bus_message_new_method_call(bus, &message, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                         "org.freedesktop.DBus", "UpdateActivationEnvironment");
  if (r >= 0) r = sd_bus_message_open_container(message, 'a', "{ss}");
  for (const auto& [key, value] : environment)
    if (r >= 0) r = sd_bus_message_append(message, "{ss}", key.c_str(), value.c_str());
  if (r >= 0) r = sd_bus_message_close_container(message);
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (r >= 0) r = sd_bus_call(bus, message, 0, &error, nullptr);
  sd_bus_error_free(&error);
  if (message != nullptr) sd_bus_message_unref(message);
  if (r < 0) return false;

  message = nullptr;
  r = sd_bus_message_new_method_call(bus, &message, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                     "org.freedesktop.systemd1.Manager", "SetEnvironment");
  if (r >= 0) r = sd_bus_message_open_container(message, 'a', "s");
  for (const auto& [key, value] : environment)
    if (r >= 0) r = sd_bus_message_append(message, "s", (key + "=" + value).c_str());
  if (r >= 0) r = sd_bus_message_close_container(message);
  if (r >= 0) r = sd_bus_call(bus, message, 0, &error, nullptr);
  sd_bus_error_free(&error);
  if (message != nullptr) sd_bus_message_unref(message);
  if (r >= 0) {
    (void)sd_bus_call_method(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                             "org.freedesktop.systemd1.Manager", "ResetFailedUnit", &error, nullptr, "s",
                             "xdg-desktop-portal-gtk.service");
    sd_bus_error_free(&error);
  }
  return true;
}

// Restart the frontend so it picks zwwm over an earlier backend with the same source mask.
void refresh_public_portal(sd_bus* bus) {
  (void)sd_bus_call_method_async(bus, nullptr, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                 "org.freedesktop.systemd1.Manager", "RestartUnit", nullptr, nullptr, "ss",
                                 "xdg-desktop-portal.service", "replace");
}

}  // namespace

int main(int argc, char** argv) {
  int capability = -1;
  for (int index = 1; index + 1 < argc; index += 2) {
    if (std::string_view(argv[index]) == "--capability-fd") capability = std::atoi(argv[index + 1]);
    else return EXIT_FAILURE;
  }
  if (capability < 0) return EXIT_FAILURE;

  try {
    Loop loop;
    dbus::Bus bus(loop);
    if (!publish_activation_environment(bus.get())) {
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: could not publish the desktop activation environment\n");
      return EXIT_FAILURE;
    }

    CaptureClient capture(capability, loop);
    if (!capture.start()) {
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: %s\n", capture.error().c_str());
      return EXIT_FAILURE;
    }
    Captures captures(capture);
    Dialogs dialogs(loop);
    zwui::Selection selection;

    ScreenshotPortal screenshot(bus, captures, dialogs, selection);
    ScreenCastPortal screencast(bus, captures, dialogs);
    AccessPortal access(bus, dialogs);
    FileChooserPortal file_chooser(bus, dialogs);
    SettingsPortal settings(bus);
    if (!screenshot.export_object() || !screencast.export_object() || !access.export_object() ||
        !file_chooser.export_object() || !settings.export_object()) {
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: could not export the portal objects\n");
      return EXIT_FAILURE;
    }
    if (const int r = sd_bus_request_name(bus.get(), dbus::service, 0); r < 0) {
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: could not own %s\n", dbus::service);
      return EXIT_FAILURE;
    }

    capture.on_presented = [&screencast](std::uint64_t, std::uint32_t) { screencast.presented(); };
    capture.on_toplevels_changed = [&selection, &captures] {
      if (selection.active()) selection.set_windows(captures.windows());
    };
    // The compositor is gone: end the session's portal too.
    capture.on_disconnected = [&screencast, &selection] {
      screencast.disconnected();
      selection.cancel();
      std::raise(SIGTERM);
    };

    vw::App app;
    app.on_event(loop.fd(), [&loop] { return loop.drain(); });
    app.on_event(loop.timer_fd(), [&loop] { return loop.drain(); });
    app.on_event(bus.fd(), [&bus] { return bus.drain(); });
    app.on_event(capture.fd(), [&capture] { return capture.drain(); });
    app.on_event(capture.capability_fd(), [&capture] { return capture.drain_capability(); });
    // blxshell regenerated its scheme or changed mode: redraw and tell applications.
    app.on_event(zwui::theme_event_fd(), [&settings] {
      const bool changed = zwui::drain_theme_events();
      if (changed) settings.theme_changed();
      return changed;
    });
    dialogs.install(app);
    app.per_output([&selection](vw::Ui& ui, const vw::Output& output) { selection.build(ui, output); });

    // sd-bus timeouts need a turn even when its socket stays quiet.
    std::function<void()> tick;
    tick = [&] {
      bus.drain();
      loop.after(std::chrono::seconds(1), tick);
    };
    loop.post(tick);
    loop.post([&bus] { refresh_public_portal(bus.get()); bus.flush(); });
    return app.run();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "xdg-desktop-portal-zwwm: %s\n", error.what());
    return EXIT_FAILURE;
  }
}
