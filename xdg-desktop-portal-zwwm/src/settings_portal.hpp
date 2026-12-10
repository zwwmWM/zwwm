#pragma once

#include "bus.hpp"

// org.freedesktop.impl.portal.Settings: org.freedesktop.appearance color-scheme and,
// with blxshell's scheme, accent-color; both follow zwui::theme().
class SettingsPortal {
 public:
  explicit SettingsPortal(dbus::Bus& bus) : bus_(bus) {}
  bool export_object();
  // Announces the current colour scheme and accent after the theme reloaded.
  void theme_changed();

  static int read_all_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int read_method(sd_bus_message* message, void* data, sd_bus_error* error);

 private:
  dbus::Bus& bus_;
  dbus::Slot object_;
};
