#pragma once

#include "bus.hpp"

#include <zwwm-ui/file_browser.hpp>
#include <zwwm-ui/selection.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

class Captures;
class Dialogs;

// org.freedesktop.impl.portal.Screenshot: Screenshot and PickColor.
class ScreenshotPortal {
 public:
  ScreenshotPortal(dbus::Bus& bus, Captures& captures, Dialogs& dialogs, zwui::Selection& selection);
  bool export_object();

  static int screenshot_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int pick_color_method(sd_bus_message* message, void* data, sd_bus_error* error);

 private:
  struct Pending {
    dbus::Call call;
    std::string app_id;
    bool interactive = false;
    bool color = false;
    std::unique_ptr<dbus::Request> request;
    std::uint64_t capture = 0;
    std::uint64_t dialog = 0;
    bool selecting = false;
    vw::Bitmap image;
    // image as captured from an HDR output, PQ BT.2020; PNGs keep it.
    vw::Bitmap hdr_image;
  };

  int handle(sd_bus_message* message, bool color);
  void begin(dbus::Call call, const std::string& handle, std::string app_id, bool interactive, bool color);
  void selected(std::uint64_t id, std::optional<zwui::SelectionResult> result);
  void confirm(std::uint64_t id);
  void save_as(std::uint64_t id);
  void share(std::uint64_t id);
  static std::string encoded(const Pending& pending, std::string_view extension);
  void complete(std::uint64_t id, std::uint32_t response, const dbus::Results& results = {});
  Pending* find(std::uint64_t id);

  dbus::Bus& bus_;
  Captures& captures_;
  Dialogs& dialogs_;
  zwui::Selection& selection_;
  dbus::Slot object_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Pending>> pending_;
  std::uint64_t next_ = 1;
};
