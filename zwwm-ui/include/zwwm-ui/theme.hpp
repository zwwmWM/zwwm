#pragma once

#include <vw/ui.hpp>

#include <string>

// Colours and font for zwwm's own windows. When blxshell has generated a
// Matugen scheme (~/.local/state/blxshell/matugen-colours.json) they follow
// it, in the mode and utility font set in ~/.config/blxshell/config.json.
namespace zwui {

struct Theme {
  vw::Color window = vw::rgb(0x1b1d23);
  vw::Color panel = vw::rgb(0x22252d);
  vw::Color raised = vw::rgb(0x2b2f38);
  vw::Color hover = vw::rgb(0x343945);
  vw::Color border = vw::rgb(0x3a3f4b);
  vw::Color text = vw::rgb(0xe6e8ee);
  vw::Color muted = vw::rgb(0x9aa0ad);
  vw::Color accent = vw::rgb(0x7aa2f7);
  vw::Color accent_hover = vw::rgb(0x93b4fa);
  vw::Color on_accent = vw::rgb(0x10131a);
  vw::Color selection = vw::rgba(0x7aa2f740);
  vw::Color danger = vw::rgb(0xf7768e);
  vw::Color scrim = vw::rgba(0x0000008c);
  std::string font = "sans-serif";
  float radius = 10.0F;
  bool dark = true;
  // Colours come from blxshell's generated scheme.
  bool generated = false;
};

// Loaded on first use.
const Theme& theme();
// Reads the scheme again; true when the theme changed.
bool reload_theme();
// Readable when blxshell's scheme or config changes, for vw::App::on_event; -1 without them.
int theme_event_fd();
bool drain_theme_events();

}  // namespace zwui
