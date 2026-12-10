#pragma once

#include "bus.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class Dialogs;

// org.freedesktop.impl.portal.Access: a grant or deny dialog.
class AccessPortal {
 public:
  AccessPortal(dbus::Bus& bus, Dialogs& dialogs);
  bool export_object();

  static int access_dialog_method(sd_bus_message* message, void* data, sd_bus_error* error);

 private:
  struct Pending {
    dbus::Call call;
    std::unique_ptr<dbus::Request> request;
    std::uint64_t dialog = 0;
    std::string app_id, title, subtitle, body, deny_label, grant_label, icon;
    std::vector<zwui::Choice> choices;
  };

  void show(std::unique_ptr<Pending> pending, const std::string& handle);
  void complete(std::uint64_t id, std::uint32_t response);

  dbus::Bus& bus_;
  Dialogs& dialogs_;
  dbus::Slot object_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::uint64_t next_ = 1;
};
