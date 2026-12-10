#pragma once

#include <vw/ui.hpp>

namespace zwui::theme {

inline constexpr vw::Color window = vw::rgb(0x1b1d23);
inline constexpr vw::Color panel = vw::rgb(0x22252d);
inline constexpr vw::Color raised = vw::rgb(0x2b2f38);
inline constexpr vw::Color hover = vw::rgb(0x343945);
inline constexpr vw::Color border = vw::rgb(0x3a3f4b);
inline constexpr vw::Color text = vw::rgb(0xe6e8ee);
inline constexpr vw::Color muted = vw::rgb(0x9aa0ad);
inline constexpr vw::Color accent = vw::rgb(0x7aa2f7);
inline constexpr vw::Color accent_hover = vw::rgb(0x93b4fa);
inline constexpr vw::Color on_accent = vw::rgb(0x10131a);
inline constexpr vw::Color selection = vw::rgba(0x7aa2f740);
inline constexpr vw::Color danger = vw::rgb(0xf7768e);
inline constexpr vw::Color scrim = vw::rgba(0x0000008c);

inline constexpr const char* font = "sans-serif";
inline constexpr float radius = 10.0F;

}  // namespace zwui::theme
