#include "screenshot_portal.hpp"

#include <cctype>

#include "captures.hpp"
#include "dialogs.hpp"
#include "loop.hpp"

#include <zwwm-ui/controls.hpp>
#include <zwwm-ui/pixels.hpp>
#include <zwwm-ui/theme.hpp>

#include <utility>

namespace {

int version_two(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 2U);
}

const sd_bus_vtable screenshot_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Screenshot", "ossa{sv}", "ua{sv}", ScreenshotPortal::screenshot_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PickColor", "ossa{sv}", "ua{sv}", ScreenshotPortal::pick_color_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", version_two, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

std::vector<zwui::FileFilter> image_filters() {
  return {{"PNG image", {"*.png"}, {}}, {"PPM image", {"*.ppm"}, {}}, {"Bitmap image", {"*.bmp"}, {}}};
}

}  // namespace

ScreenshotPortal::ScreenshotPortal(dbus::Bus& bus, Captures& captures, Dialogs& dialogs, zwui::Selection& selection)
    : bus_(bus), captures_(captures), dialogs_(dialogs), selection_(selection) {}

bool ScreenshotPortal::export_object() {
  sd_bus_slot* slot = nullptr;
  if (sd_bus_add_object_vtable(bus_.get(), &slot, dbus::object_path, "org.freedesktop.impl.portal.Screenshot",
                               screenshot_vtable, this) < 0)
    return false;
  object_ = dbus::Slot(slot);
  return true;
}

int ScreenshotPortal::screenshot_method(sd_bus_message* message, void* data, sd_bus_error*) {
  return static_cast<ScreenshotPortal*>(data)->handle(message, false);
}

int ScreenshotPortal::pick_color_method(sd_bus_message* message, void* data, sd_bus_error*) {
  return static_cast<ScreenshotPortal*>(data)->handle(message, true);
}

int ScreenshotPortal::handle(sd_bus_message* message, bool color) {
  dbus::Call call(message);
  if (!bus_.authorized(call)) {
    bus_.reply_error(call, SD_BUS_ERROR_ACCESS_DENIED, "caller is not xdg-desktop-portal");
    return 1;
  }
  const char* handle = nullptr;
  const char* app_id = nullptr;
  const char* parent = nullptr;
  int r = sd_bus_message_read(message, "oss", &handle, &app_id, &parent);
  if (r < 0) return r;
  bool interactive = false;
  r = dbus::read_options(message, [&](std::string_view key, std::string_view contents) {
    if (key == "interactive") return dbus::read_bool(message, contents, interactive) ? 1 : 0;
    return 0;
  });
  if (r < 0) return r;
  begin(std::move(call), handle, app_id == nullptr ? "" : app_id, interactive, color);
  return 1;
}

ScreenshotPortal::Pending* ScreenshotPortal::find(std::uint64_t id) {
  const auto found = pending_.find(id);
  return found == pending_.end() ? nullptr : found->second.get();
}

void ScreenshotPortal::begin(dbus::Call call, const std::string& handle, std::string app_id, bool interactive,
                             bool color) {
  if (!dbus::valid_handle(handle)) {
    bus_.reply(call, 2);
    return;
  }
  const std::uint64_t id = next_++;
  auto pending = std::make_unique<Pending>();
  pending->call = call;
  pending->app_id = std::move(app_id);
  pending->interactive = interactive;
  pending->color = color;
  pending->request = std::make_unique<dbus::Request>(bus_, handle, call.sender(), [this, id] { complete(id, 1); },
                                                     [this, id] { complete(id, 2); });
  if (!pending->request->valid()) {
    bus_.reply(call, 2);
    return;
  }
  Pending& request = *pending;
  pending_.emplace(id, std::move(pending));

  if (!interactive && !color) {
    request.capture = captures_.output(0, false, [this, id](std::optional<CaptureFrame> frame) {
      Pending* current = find(id);
      if (current == nullptr) return;
      current->capture = 0;
      if (!frame) return complete(id, 2);
      const MonitorSource* monitor = captures_.client().monitor(0);
      const int transform = monitor == nullptr ? 0 : monitor->transform;
      current->image = zwui::upright(to_bitmap(*frame), transform);
      current->hdr_image = zwui::upright(to_hdr_bitmap(*frame), transform);
      share(id);
    });
    if (request.capture == 0) complete(id, 2);
    return;
  }

  if (selection_.active()) return complete(id, 2);
  captures_.freeze([this, id](std::optional<std::vector<zwui::ScreenFrame>> frames) {
    Pending* current = find(id);
    if (current == nullptr) return;
    if (!frames || selection_.active()) return complete(id, 2);
    const std::string who = current->app_id.empty() ? "An application" : current->app_id;
    zwui::Selection::Options options;
    if (current->color) {
      options.prompt = who + " wants to pick a colour. Click anywhere on the screen.";
      options.modes = {zwui::SelectMode::color};
      options.initial = zwui::SelectMode::color;
    } else {
      options.prompt = who + " wants to take a screenshot.";
    }
    current->selecting = true;
    selection_.begin(std::move(*frames), captures_.windows(), std::move(options),
                     [this, id](std::optional<zwui::SelectionResult> result) { selected(id, std::move(result)); });
  });
}

void ScreenshotPortal::selected(std::uint64_t id, std::optional<zwui::SelectionResult> result) {
  Pending* current = find(id);
  if (current == nullptr) return;
  current->selecting = false;
  if (!result) return complete(id, 1);
  switch (result->mode) {
    case zwui::SelectMode::color: {
      const auto color = result->color;
      return complete(id, 0, {{"color", [color](sd_bus_message* m) {
                                 return sd_bus_message_append(m, "v", "(ddd)", color[0], color[1], color[2]);
                               }}});
    }
    case zwui::SelectMode::window:
      // The frozen screen stands in if the window cannot be captured.
      current->image = std::move(result->pixels);
      current->hdr_image = std::move(result->hdr_pixels);
      current->capture = captures_.toplevel(result->window, false, [this, id](std::optional<CaptureFrame> frame) {
        Pending* waiting = find(id);
        if (waiting == nullptr) return;
        waiting->capture = 0;
        if (frame) {
          waiting->image = to_bitmap(*frame);
          waiting->hdr_image = to_hdr_bitmap(*frame);
        }
        if (waiting->image.empty()) return complete(id, 2);
        confirm(id);
      });
      if (current->capture == 0) {
        if (current->image.empty()) return complete(id, 2);
        confirm(id);
      }
      return;
    case zwui::SelectMode::region:
    case zwui::SelectMode::output:
      if (result->pixels.empty()) return complete(id, 2);
      current->image = std::move(result->pixels);
      current->hdr_image = std::move(result->hdr_pixels);
      return confirm(id);
  }
}

void ScreenshotPortal::confirm(std::uint64_t id) {
  Pending* current = find(id);
  if (current == nullptr) return;
  current->dialog = dialogs_.show([this, id](vw::Ui& ui) {
    Pending* shown = find(id);
    if (shown == nullptr) return;
    const std::string who = shown->app_id.empty() ? "An application" : shown->app_id;
    const vw::Widget card = zwui::dialog(
        ui, {.width = 560.0F, .title = "Share screenshot?", .body = who + " will receive this image."},
        [shown](vw::Ui& ui) {
          return std::vector<vw::Widget>{ui.image({.bitmap = shown->image, .width = 512.0F, .height = 300.0F,
                                                   .fit = vw::ImageFit::contain, .radius = 18.0F})};
        },
        [this, id](vw::Ui& ui) {
          return std::vector<vw::Widget>{
              zwui::button(ui, {.text = "Cancel", .on_click = [this, id] { complete(id, 1); }}),
              zwui::button(ui, {.text = "Save As\u2026", .on_click = [this, id] { save_as(id); }}),
              zwui::button(ui, {.text = "Share", .primary = true, .on_click = [this, id] { share(id); }})};
        });
    ui.keyboard([this, id](const vw::KeyEvent& key) {
      if (key.name == "Escape") { complete(id, 1); return true; }
      if (key.name == "Return") { share(id); return true; }
      return false;
    });
    zwui::fixed_toplevel(ui, {.refresh_interval = 30.0, .title = "Screenshot", .app_id = "xdg-desktop-portal-zwwm",
                              .on_close = [this, id] { complete(id, 1); }}, card);
  });
}

// PNG keeps an HDR capture as PQ BT.2020; other formats get the SDR image.
std::string ScreenshotPortal::encoded(const Pending& pending, std::string_view extension) {
  const bool png = extension.size() == 3 && std::tolower(static_cast<unsigned char>(extension[0])) == 'p' &&
                   std::tolower(static_cast<unsigned char>(extension[1])) == 'n' &&
                   std::tolower(static_cast<unsigned char>(extension[2])) == 'g';
  if (!pending.hdr_image.empty() && png) return zwui::encode_png(pending.hdr_image, true);
  return zwui::encode(pending.image, extension);
}

void ScreenshotPortal::share(std::uint64_t id) {
  Pending* current = find(id);
  if (current == nullptr) return;
  const std::filesystem::path path = write_temporary(encoded(*current, "png"), "png");
  if (path.empty()) return complete(id, 2);
  complete(id, 0, {{"uri", dbus::string_value(file_uri(path))}});
}

void ScreenshotPortal::save_as(std::uint64_t id) {
  Pending* current = find(id);
  if (current == nullptr) return;
  if (current->dialog != 0) dialogs_.close(current->dialog);
  zwui::FileRequest request{.mode = zwui::FileRequest::Mode::save, .title = "Save Screenshot",
                            .folder = zwui::pictures_directory(), .name = zwui::timestamped_name("png"),
                            .filters = image_filters()};
  const auto post = [&loop = bus_.loop()](Loop::Task task) { loop.post(std::move(task)); };
  auto browser = std::make_shared<zwui::FileBrowser>(std::move(request), post, [this, id](std::optional<zwui::FileResult> result) {
    Pending* saving = find(id);
    if (saving == nullptr) return;
    if (!result || result->paths.size() != 1) return complete(id, 1);
    std::filesystem::path path = result->paths.front();
    std::string extension = path.extension().string();
    if (!extension.empty()) extension.erase(0, 1);
    if (!zwui::supported_extension(extension)) {
      const auto filters = image_filters();
      extension = filters[result->filter.value_or(0) % filters.size()].globs.front().substr(2);
      path += "." + extension;
    }
    if (!zwui::write_private(path, encoded(*saving, extension))) return complete(id, 2);
    complete(id, 0, {{"uri", dbus::string_value(file_uri(path))}});
  });
  current->dialog = dialogs_.show([browser](vw::Ui& ui) { browser->build(ui); });
}

void ScreenshotPortal::complete(std::uint64_t id, std::uint32_t response, const dbus::Results& results) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  std::unique_ptr<Pending> pending = std::move(found->second);
  pending_.erase(found);
  if (pending->capture != 0) captures_.cancel(pending->capture);
  if (pending->dialog != 0) dialogs_.close(pending->dialog);
  if (pending->selecting) selection_.cancel();
  bus_.reply(pending->call, response, results);
  // The Request may be the caller (its Close or a vanished name); drop it later.
  bus_.loop().post([request = std::shared_ptr<dbus::Request>(std::move(pending->request))] {});
}
