#include "access_portal.hpp"

#include "dialogs.hpp"
#include "loop.hpp"

#include <zwwm-ui/theme.hpp>

#include <utility>

namespace {

int version_one(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 1U);
}

const sd_bus_vtable access_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("AccessDialog", "osssssa{sv}", "ua{sv}", AccessPortal::access_dialog_method,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", version_one, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

}  // namespace

AccessPortal::AccessPortal(dbus::Bus& bus, Dialogs& dialogs) : bus_(bus), dialogs_(dialogs) {}

bool AccessPortal::export_object() {
  sd_bus_slot* slot = nullptr;
  if (sd_bus_add_object_vtable(bus_.get(), &slot, dbus::object_path, "org.freedesktop.impl.portal.Access",
                               access_vtable, this) < 0)
    return false;
  object_ = dbus::Slot(slot);
  return true;
}

int AccessPortal::access_dialog_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<AccessPortal*>(data);
  dbus::Call call(message);
  if (!self->bus_.authorized(call)) {
    self->bus_.reply_error(call, SD_BUS_ERROR_ACCESS_DENIED, "caller is not xdg-desktop-portal");
    return 1;
  }
  const char *handle = nullptr, *app = nullptr, *parent = nullptr, *title = nullptr, *subtitle = nullptr,
             *body = nullptr;
  int r = sd_bus_message_read(message, "osssss", &handle, &app, &parent, &title, &subtitle, &body);
  if (r < 0) return r;
  auto pending = std::make_unique<Pending>();
  pending->call = call;
  pending->app_id = app == nullptr ? "" : app;
  pending->title = title == nullptr ? "" : title;
  pending->subtitle = subtitle == nullptr ? "" : subtitle;
  pending->body = body == nullptr ? "" : body;
  pending->deny_label = "Deny";
  pending->grant_label = "Allow";
  r = dbus::read_options(message, [&](std::string_view key, std::string_view contents) {
    if (key == "deny_label") return dbus::read_string(message, contents, pending->deny_label) ? 1 : 0;
    if (key == "grant_label") return dbus::read_string(message, contents, pending->grant_label) ? 1 : 0;
    if (key == "icon") return dbus::read_string(message, contents, pending->icon) ? 1 : 0;
    if (key == "choices") return dbus::read_choices(message, contents, pending->choices) ? 1 : 0;
    return 0;
  });
  if (r < 0) return r;
  self->show(std::move(pending), handle);
  return 1;
}

void AccessPortal::show(std::unique_ptr<Pending> pending, const std::string& handle) {
  if (!dbus::valid_handle(handle)) return bus_.reply(pending->call, 2);
  const std::uint64_t id = next_++;
  pending->request = std::make_unique<dbus::Request>(bus_, handle, pending->call.sender(),
                                                     [this, id] { complete(id, 1); }, [this, id] { complete(id, 2); });
  if (!pending->request->valid()) return bus_.reply(pending->call, 2);
  Pending& shown = *pending;
  pending_.emplace(id, std::move(pending));
  shown.dialog = dialogs_.show([this, id](vw::Ui& ui) {
    const auto found = pending_.find(id);
    if (found == pending_.end()) return;
    Pending& current = *found->second;
    std::string heading = current.subtitle;
    if (heading.empty()) heading = current.app_id.empty() ? current.title : current.app_id + " requests access";
    const vw::Widget card = zwui::dialog(
        ui, {.width = 440.0F, .title = heading, .body = current.body},
        [&current](vw::Ui& ui) {
          std::vector<vw::Widget> content;
          for (zwui::Choice& choice : current.choices) content.push_back(zwui::choice(ui, choice));
          return content;
        },
        [this, id, &current](vw::Ui& ui) {
          return std::vector<vw::Widget>{
              zwui::button(ui, {.text = current.deny_label, .on_click = [this, id] { complete(id, 1); }}),
              zwui::button(ui, {.text = current.grant_label, .primary = true, .on_click = [this, id] { complete(id, 0); }})};
        });
    ui.keyboard([this, id](const vw::KeyEvent& key) {
      if (key.name == "Escape") { complete(id, 1); return true; }
      return false;
    });
    zwui::fixed_toplevel(ui, {.refresh_interval = 30.0, .title = current.title.empty() ? "Permission request" : current.title,
                              .app_id = "xdg-desktop-portal-zwwm", .on_close = [this, id] { complete(id, 1); }}, card);
  });
}

void AccessPortal::complete(std::uint64_t id, std::uint32_t response) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  std::unique_ptr<Pending> pending = std::move(found->second);
  pending_.erase(found);
  if (pending->dialog != 0) dialogs_.close(pending->dialog);
  dbus::Results results;
  if (!pending->choices.empty()) results.emplace_back("choices", dbus::choices_value(pending->choices));
  bus_.reply(pending->call, response, results);
  bus_.loop().post([request = std::shared_ptr<dbus::Request>(std::move(pending->request))] {});
}
