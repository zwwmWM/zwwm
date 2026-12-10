#include "settings_portal.hpp"

#include <zwwm-ui/theme.hpp>

#include <cstdlib>
#include <string_view>

namespace {

constexpr std::string_view kAppearance = "org.freedesktop.appearance";
constexpr std::string_view kColorScheme = "color-scheme";
constexpr std::string_view kAccentColor = "accent-color";

// 1 asks applications for their dark style, 2 for their light one.
std::uint32_t color_scheme() { return zwui::theme().dark ? 1U : 2U; }

// An empty list or entry matches everything; "org.freedesktop.*" matches by prefix.
bool wants_appearance(char** namespaces) {
  if (namespaces == nullptr || namespaces[0] == nullptr) return true;
  for (char** entry = namespaces; *entry != nullptr; ++entry) {
    const std::string_view filter = *entry;
    if (filter.empty() || filter == kAppearance) return true;
    if (filter.ends_with(".*") && kAppearance.starts_with(filter.substr(0, filter.size() - 1))) return true;
  }
  return false;
}

// accent-color is only offered while blxshell's scheme supplies one.
int append_accent(sd_bus_message* message) {
  const vw::Color& accent = zwui::theme().accent;
  return sd_bus_message_append(message, "v", "(ddd)", static_cast<double>(accent[0]), static_cast<double>(accent[1]),
                               static_cast<double>(accent[2]));
}

int version_two(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 2U);
}

const sd_bus_vtable settings_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("ReadAll", "as", "a{sa{sv}}", SettingsPortal::read_all_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Read", "ss", "v", SettingsPortal::read_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ReadOne", "ss", "v", SettingsPortal::read_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("SettingChanged", "ssv", 0),
    SD_BUS_PROPERTY("version", "u", version_two, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

}  // namespace

bool SettingsPortal::export_object() {
  sd_bus_slot* slot = nullptr;
  if (sd_bus_add_object_vtable(bus_.get(), &slot, dbus::object_path, "org.freedesktop.impl.portal.Settings",
                               settings_vtable, this) < 0)
    return false;
  object_ = dbus::Slot(slot);
  return true;
}

void SettingsPortal::theme_changed() {
  (void)sd_bus_emit_signal(bus_.get(), dbus::object_path, "org.freedesktop.impl.portal.Settings", "SettingChanged",
                           "ssv", kAppearance.data(), kColorScheme.data(), "u", color_scheme());
  if (zwui::theme().generated) {
    sd_bus_message* signal = nullptr;
    int r = sd_bus_message_new_signal(bus_.get(), &signal, dbus::object_path, "org.freedesktop.impl.portal.Settings",
                                      "SettingChanged");
    if (r >= 0) r = sd_bus_message_append(signal, "ss", kAppearance.data(), kAccentColor.data());
    if (r >= 0) r = append_accent(signal);
    if (r >= 0) (void)sd_bus_send(bus_.get(), signal, nullptr);
    if (signal != nullptr) sd_bus_message_unref(signal);
  }
  bus_.flush();
}

int SettingsPortal::read_all_method(sd_bus_message* message, void*, sd_bus_error*) {
  char** namespaces = nullptr;
  int r = sd_bus_message_read_strv(message, &namespaces);
  if (r < 0) return r;
  const bool appearance = wants_appearance(namespaces);
  for (char** entry = namespaces; entry != nullptr && *entry != nullptr; ++entry) free(*entry);
  free(namespaces);
  sd_bus_message* reply = nullptr;
  r = sd_bus_message_new_method_return(message, &reply);
  if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "{sa{sv}}");
  if (r >= 0 && appearance) {
    r = sd_bus_message_open_container(reply, 'e', "sa{sv}");
    if (r >= 0) r = sd_bus_message_append(reply, "s", kAppearance.data());
    if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_append(reply, "{sv}", kColorScheme.data(), "u", color_scheme());
    if (r >= 0 && zwui::theme().generated) {
      r = sd_bus_message_open_container(reply, 'e', "sv");
      if (r >= 0) r = sd_bus_message_append(reply, "s", kAccentColor.data());
      if (r >= 0) r = append_accent(reply);
      if (r >= 0) r = sd_bus_message_close_container(reply);
    }
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_message_close_container(reply);
  }
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
  if (reply != nullptr) sd_bus_message_unref(reply);
  return r < 0 ? r : 1;
}

int SettingsPortal::read_method(sd_bus_message* message, void*, sd_bus_error* error) {
  const char* name_space = nullptr;
  const char* key = nullptr;
  if (const int r = sd_bus_message_read(message, "ss", &name_space, &key); r < 0) return r;
  if (name_space != nullptr && key != nullptr && kAppearance == name_space) {
    if (kColorScheme == key) return sd_bus_reply_method_return(message, "v", "u", color_scheme());
    if (kAccentColor == key && zwui::theme().generated) {
      sd_bus_message* reply = nullptr;
      int r = sd_bus_message_new_method_return(message, &reply);
      if (r >= 0) r = append_accent(reply);
      if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
      if (reply != nullptr) sd_bus_message_unref(reply);
      return r < 0 ? r : 1;
    }
  }
  return sd_bus_error_set(error, "org.freedesktop.portal.Error.NotFound", "Requested setting not found");
}
