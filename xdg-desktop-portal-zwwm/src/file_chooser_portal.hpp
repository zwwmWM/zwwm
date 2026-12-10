#pragma once

#include "bus.hpp"

#include <zwwm-ui/file_browser.hpp>

#include <cstdint>
#include <memory>
#include <unordered_map>

class Dialogs;

// org.freedesktop.impl.portal.FileChooser, drawn with zwui::FileBrowser.
class FileChooserPortal {
 public:
  FileChooserPortal(dbus::Bus& bus, Dialogs& dialogs);
  bool export_object();

  static int open_file_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int save_file_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int save_files_method(sd_bus_message* message, void* data, sd_bus_error* error);

 private:
  struct Pending {
    dbus::Call call;
    std::unique_ptr<dbus::Request> request;
    std::uint64_t dialog = 0;
    std::shared_ptr<zwui::FileBrowser> browser;
    std::vector<zwui::FileFilter> filters;
  };

  int handle(sd_bus_message* message, zwui::FileRequest::Mode mode);
  void complete(std::uint64_t id, std::uint32_t response, std::optional<zwui::FileResult> result = std::nullopt);

  dbus::Bus& bus_;
  Dialogs& dialogs_;
  dbus::Slot object_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::uint64_t next_ = 1;
};
