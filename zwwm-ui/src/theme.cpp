#include "zwwm-ui/theme.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <sys/inotify.h>
#include <unistd.h>
#include <utility>

namespace zwui {
namespace {

namespace fs = std::filesystem;

fs::path home() {
  const char* value = std::getenv("HOME");
  return value != nullptr && *value != '\0' ? fs::path(value) : fs::path(".");
}

// The same places blxshell reads and writes.
fs::path state_directory() { return home() / ".local/state/blxshell"; }
fs::path config_directory() { return home() / ".config/blxshell"; }

std::optional<nlohmann::json> read_json(const fs::path& path) {
  std::ifstream input(path);
  if (!input) return std::nullopt;
  // One value is read; matugen output sometimes carries trailing log lines.
  nlohmann::json value;
  try {
    input >> value;
  } catch (const std::exception&) {
    return std::nullopt;
  }
  return value;
}

std::optional<vw::Color> parse_hex(std::string_view text) {
  if (text.size() != 7 || text[0] != '#') return std::nullopt;
  std::uint32_t value = 0;
  for (const char c : text.substr(1)) {
    value <<= 4U;
    if (c >= '0' && c <= '9') value |= static_cast<std::uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f') value |= static_cast<std::uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') value |= static_cast<std::uint32_t>(c - 'A' + 10);
    else return std::nullopt;
  }
  return vw::rgb(value);
}

vw::Color mix(vw::Color from, vw::Color to, float t) {
  return {from[0] + (to[0] - from[0]) * t, from[1] + (to[1] - from[1]) * t, from[2] + (to[2] - from[2]) * t,
          from[3] + (to[3] - from[3]) * t};
}

vw::Color with_alpha(vw::Color color, float alpha) {
  color[3] = alpha;
  return color;
}

// Colours by blxshell's role names.
using Roles = std::map<std::string, vw::Color, std::less<>>;
using Pinned = std::initializer_list<std::pair<const char*, std::uint32_t>>;

struct Settings {
  bool dark = true;
  std::string font;
  std::string preset;
  Roles overrides;
};

const nlohmann::json* member(const nlohmann::json& object, const char* key) {
  if (!object.is_object()) return nullptr;
  const auto found = object.find(key);
  return found != object.end() ? &*found : nullptr;
}

std::string text_member(const nlohmann::json& object, const char* key) {
  const nlohmann::json* value = member(object, key);
  return value != nullptr && value->is_string() ? value->get<std::string>() : std::string{};
}

Settings load_settings() {
  Settings settings;
  const auto config = read_json(config_directory() / "config.json");
  if (!config) return settings;
  if (const auto* matugen = member(*config, "matugen")) settings.dark = text_member(*matugen, "mode") != "light";
  const auto* appearance = member(*config, "appearance");
  if (appearance == nullptr) return settings;
  settings.font = text_member(*appearance, "fontUtility");
  settings.preset = text_member(*appearance, "colourPreset");
  if (const auto* overrides = member(*appearance, "colourOverrides"); overrides != nullptr && overrides->is_object())
    for (const auto& [role, value] : overrides->items())
      if (const auto colour = value.is_string() ? parse_hex(value.get<std::string>()) : std::nullopt)
        settings.overrides[role] = *colour;
  return settings;
}

// Matugen nests colours as colors.primary.dark.color; blxshell's are flat: {"primary": "#..."}.
Roles load_scheme(bool dark) {
  constexpr std::array<std::pair<const char*, const char*>, 16> names{{
      {"primary", "primary"}, {"primaryText", "on_primary"}, {"primaryContainer", "primary_container"},
      {"secondaryContainer", "secondary_container"}, {"error", "error"}, {"surface", "surface"},
      {"surfaceContainer", "surface_container"}, {"surfaceContainerLow", "surface_container_low"},
      {"surfaceContainerHigh", "surface_container_high"}, {"surfaceContainerHighest", "surface_container_highest"},
      {"surfaceVariant", "surface_variant"}, {"text", "on_surface"}, {"textMuted", "on_surface_variant"},
      {"outline", "outline"}, {"outlineVariant", "outline_variant"}, {"scrim", "scrim"}}};
  Roles roles;
  const auto scheme = read_json(state_directory() / "matugen-colours.json");
  if (!scheme) return roles;
  const nlohmann::json* colors = member(*scheme, "colors");
  for (const auto& [flat, matugen] : names) {
    std::string hex;
    if (colors == nullptr) {
      hex = text_member(*scheme, flat);
    } else if (const auto* role = member(*colors, matugen)) {
      if (const auto* variant = member(*role, dark ? "dark" : "light")) hex = text_member(*variant, "color");
    }
    if (const auto colour = parse_hex(hex)) roles[flat] = *colour;
  }
  // Without the basic roles this is not a scheme worth following.
  if (!roles.contains("primary") || !roles.contains("surface") || !roles.contains("text")) return {};
  const auto fall_back = [&roles](const char* role, const char* source) {
    if (const auto found = roles.find(source); found != roles.end()) roles.try_emplace(role, found->second);
  };
  fall_back("secondaryContainer", "primaryContainer");
  fall_back("outlineVariant", "outline");
  fall_back("surfaceContainerLow", "surface");
  fall_back("surfaceContainerHighest", "surfaceVariant");
  return roles;
}

void pin(Roles& roles, Pinned colours) {
  for (const auto& [role, value] : colours) roles[role] = vw::rgb(value);
}

// The scheme file lacks blxshell's presets; these values are from its style.cpp.
void apply_preset(Roles& roles, const std::string& preset, bool dark) {
  if (preset != "neutral" && preset != "amoled" && preset != "mono") return;
  if (dark)
    pin(roles, {{"surface", 0x131314}, {"surfaceContainerLow", 0x1b1b1c}, {"surfaceContainer", 0x1f1f20},
                {"surfaceContainerHigh", 0x2a2a2b}, {"surfaceContainerHighest", 0x353536},
                {"surfaceVariant", 0x444748}, {"text", 0xe5e2e1}, {"textMuted", 0xc4c7c7},
                {"outline", 0x8e9192}, {"outlineVariant", 0x444748}});
  else
    pin(roles, {{"surface", 0xfdf8f8}, {"surfaceContainerLow", 0xf7f2f2}, {"surfaceContainer", 0xf1edec},
                {"surfaceContainerHigh", 0xebe7e6}, {"surfaceContainerHighest", 0xe5e2e1},
                {"surfaceVariant", 0xe0e3e3}, {"text", 0x1c1b1b}, {"textMuted", 0x444748},
                {"outline", 0x747878}, {"outlineVariant", 0xc4c7c7}});
  if (preset == "amoled" && dark) {
    pin(roles, {{"surface", 0x000000}, {"surfaceContainerLow", 0x050505}, {"surfaceContainer", 0x0b0b0b},
                {"surfaceContainerHigh", 0x131313}, {"surfaceContainerHighest", 0x1b1b1b},
                {"surfaceVariant", 0x222222}, {"outlineVariant", 0x2c2c2c}});
    for (const char* role : {"primaryContainer", "secondaryContainer"})
      if (const auto found = roles.find(role); found != roles.end())
        found->second = mix(vw::rgb(0x000000), found->second, 0.55F);
  } else if (preset == "amoled") {
    pin(roles, {{"surface", 0xffffff}, {"surfaceContainerLow", 0xfafafa}, {"surfaceContainer", 0xf4f4f4},
                {"surfaceContainerHigh", 0xeeeeee}, {"surfaceContainerHighest", 0xe8e8e8},
                {"surfaceVariant", 0xe2e2e2}});
  } else if (preset == "mono" && dark) {
    pin(roles, {{"primary", 0xc6c6c6}, {"primaryText", 0x303030}, {"primaryContainer", 0x474747},
                {"secondaryContainer", 0x474646}});
  } else if (preset == "mono") {
    pin(roles, {{"primary", 0x5e5e5e}, {"primaryText", 0xffffff}, {"primaryContainer", 0xe2e2e2},
                {"secondaryContainer", 0xe4e2e1}});
  }
}

Theme load() {
  Theme theme;
  const Settings settings = load_settings();
  theme.dark = settings.dark;
  if (!settings.font.empty()) theme.font = settings.font;

  Roles roles = load_scheme(settings.dark);
  apply_preset(roles, settings.preset, settings.dark);
  for (const auto& [role, colour] : settings.overrides) roles[role] = colour;
  if (roles.empty()) return theme;

  const auto role = [&roles](const char* name, vw::Color fallback) {
    const auto found = roles.find(name);
    return found != roles.end() ? found->second : fallback;
  };
  theme.generated = roles.contains("primary");
  theme.window = role("surface", theme.window);
  theme.text = role("text", theme.text);
  theme.accent = role("primary", theme.accent);
  // The roles blxshell's own Settings window gives its cards and controls.
  theme.panel = role("surfaceContainer", mix(theme.window, theme.text, 0.06F));
  theme.raised = role("surfaceContainerHighest", mix(theme.window, theme.text, 0.12F));
  theme.hover = mix(theme.raised, theme.text, 0.12F);
  theme.muted = role("textMuted", mix(theme.text, theme.window, 0.35F));
  theme.border = role("outlineVariant", mix(theme.window, theme.text, 0.22F));
  theme.on_accent = role("primaryText", theme.window);
  // Material's hover state layer: the content colour over the container at 8%.
  theme.accent_hover = mix(theme.accent, theme.on_accent, 0.08F);
  theme.selection = role("secondaryContainer", with_alpha(theme.accent, 0.25F));
  theme.danger = role("error", theme.danger);
  theme.scrim = with_alpha(role("scrim", vw::rgb(0x000000)), 0.55F);
  return theme;
}

Theme& current() {
  static Theme theme = load();
  return theme;
}

bool same(const Theme& a, const Theme& b) {
  const std::array<std::pair<const vw::Color*, const vw::Color*>, 13> colours{{
      {&a.window, &b.window}, {&a.panel, &b.panel}, {&a.raised, &b.raised}, {&a.hover, &b.hover},
      {&a.border, &b.border}, {&a.text, &b.text}, {&a.muted, &b.muted}, {&a.accent, &b.accent},
      {&a.accent_hover, &b.accent_hover}, {&a.on_accent, &b.on_accent}, {&a.selection, &b.selection},
      {&a.danger, &b.danger}, {&a.scrim, &b.scrim}}};
  for (const auto& [left, right] : colours)
    if (*left != *right) return false;
  return a.font == b.font && a.radius == b.radius && a.dark == b.dark && a.generated == b.generated;
}

int watch_fd() {
  static const int fd = [] {
    const int handle = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (handle < 0) return -1;
    constexpr std::uint32_t events = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE;
    const bool state = inotify_add_watch(handle, state_directory().c_str(), events) >= 0;
    const bool config = inotify_add_watch(handle, config_directory().c_str(), events) >= 0;
    if (!state && !config) {
      close(handle);
      return -1;
    }
    return handle;
  }();
  return fd;
}

}  // namespace

const Theme& theme() { return current(); }

bool reload_theme() {
  Theme next = load();
  if (same(next, current())) return false;
  current() = std::move(next);
  return true;
}

int theme_event_fd() { return watch_fd(); }

bool drain_theme_events() {
  const int fd = watch_fd();
  if (fd < 0) return false;
  alignas(inotify_event) char buffer[4096];
  bool relevant = false;
  for (ssize_t count = 0; (count = read(fd, buffer, sizeof(buffer))) > 0;) {
    for (ssize_t offset = 0; offset < count;) {
      const auto* event = reinterpret_cast<const inotify_event*>(buffer + offset);
      const std::string_view name = event->len > 0 ? std::string_view(event->name) : std::string_view{};
      if (name == "matugen-colours.json" || name == "config.json") relevant = true;
      offset += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
    }
  }
  return relevant && reload_theme();
}

}  // namespace zwui
