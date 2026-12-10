#include "zwwm-ui/theme.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <sys/inotify.h>
#include <unistd.h>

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

Theme load() {
  Theme theme;
  std::string mode = "dark";
  if (const auto config = read_json(config_directory() / "config.json"); config && config->is_object()) {
    if (const auto matugen = config->find("matugen"); matugen != config->end() && matugen->is_object())
      mode = matugen->value("mode", mode);
    if (const auto appearance = config->find("appearance"); appearance != config->end() && appearance->is_object()) {
      const std::string font = appearance->value("fontUtility", std::string{});
      if (!font.empty()) theme.font = font;
    }
  }
  theme.dark = mode != "light";
  const auto scheme = read_json(state_directory() / "matugen-colours.json");
  if (!scheme || !scheme->is_object()) return theme;

  // Matugen's {"colors": {"primary": {"dark": {"color": ...}}}} or blxshell's flat {"primary": "#..."}.
  const bool matugen = scheme->contains("colors");
  const char* palette = mode == "light" ? "light" : "dark";
  const auto role = [&](const char* matugen_name, const char* flat_name) -> std::optional<vw::Color> {
    try {
      if (matugen) {
        const auto& colors = (*scheme)["colors"];
        if (!colors.contains(matugen_name)) return std::nullopt;
        return parse_hex(colors[matugen_name][palette].value("color", ""));
      }
      return parse_hex(scheme->value(flat_name, ""));
    } catch (const std::exception&) {
      return std::nullopt;
    }
  };
  const auto primary = role("primary", "primary");
  const auto surface = role("surface", "surface");
  const auto text = role("on_surface", "text");
  // Without the basic roles this is not a scheme worth following.
  if (!primary || !surface || !text) return theme;

  theme.generated = true;
  theme.window = *surface;
  theme.text = *text;
  theme.accent = *primary;
  theme.panel = role("surface_container_low", "surfaceContainerLow").value_or(mix(*surface, *text, 0.04F));
  theme.raised = role("surface_container_high", "surfaceContainerHigh").value_or(mix(*surface, *text, 0.10F));
  theme.hover = role("surface_container_highest", "surfaceContainerHighest").value_or(mix(*surface, *text, 0.16F));
  theme.muted = role("on_surface_variant", "textMuted").value_or(mix(*text, *surface, 0.35F));
  theme.border = role("outline_variant", "outlineVariant").value_or(mix(*surface, *text, 0.22F));
  theme.on_accent = role("on_primary", "primaryText").value_or(*surface);
  // Material's hover state layer: the content colour over the container at 8%.
  theme.accent_hover = mix(theme.accent, theme.on_accent, 0.08F);
  theme.selection = role("secondary_container", "secondaryContainer").value_or(with_alpha(*primary, 0.25F));
  theme.danger = role("error", "error").value_or(theme.danger);
  theme.scrim = with_alpha(role("scrim", "scrim").value_or(vw::rgb(0x000000)), 0.55F);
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
