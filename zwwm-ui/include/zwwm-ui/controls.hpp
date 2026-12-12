#pragma once

#include <vw/ui.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zwui {

float text_width(std::string_view text, float size, int weight = vw::weight::regular);

struct LabelProps {
  std::string text;
  float size = 14.0F;
  int weight = vw::weight::regular;
  vw::Color color{};
  float max_width = 0.0F;
  int max_lines = 1;
};
vw::Widget label(vw::Ui& ui, const LabelProps& props);

// An invisible box that only takes space.
vw::Widget spacer(vw::Ui& ui, float width, float height);

struct ButtonProps {
  std::string text;
  bool primary = false;
  bool enabled = true;
  float min_width = 88.0F;
  float height = 34.0F;
  std::function<void()> on_click;
};
vw::Widget button(vw::Ui& ui, const ButtonProps& props);

struct CheckProps {
  std::string text;
  bool checked = false;
  bool enabled = true;
  std::function<void(bool)> on_toggle;
};
vw::Widget checkbox(vw::Ui& ui, const CheckProps& props);

// Themed icon by name; a letter avatar from `fallback` (or the name) when the theme lacks it.
vw::Widget icon(vw::Ui& ui, std::string_view name, float size, std::string_view fallback = {});

// Icons drawn from shapes in theme colours, independent of the icon theme.
vw::Widget folder_glyph(vw::Ui& ui, float size);
// A page with the file's extension on it.
vw::Widget file_glyph(vw::Ui& ui, float size, std::string_view extension);
vw::Widget monitor_glyph(vw::Ui& ui, float size);
// A rounded tile with the first letter of `text`.
vw::Widget letter_glyph(vw::Ui& ui, float size, std::string_view text);

// A portal "choices" entry: a checkbox without options, else a selector
// that cycles through them on click.
struct Choice {
  std::string id;
  std::string label;
  std::vector<std::pair<std::string, std::string>> options;
  std::string selected;
};
vw::Widget choice(vw::Ui& ui, Choice& choice);

// A dialog window's content: title, wrapped body, `content` and `buttons` on the bottom
// right. They are built inside it, after its background, so they draw on top.
struct DialogFrame {
  float width = 460.0F;
  std::string title;
  std::string body;
};
using WidgetsBuilder = std::function<std::vector<vw::Widget>(vw::Ui&)>;
vw::Widget dialog(vw::Ui& ui, const DialogFrame& frame, const WidgetsBuilder& content,
                  const WidgetsBuilder& buttons);

void fixed_toplevel(vw::Ui& ui, vw::ToplevelProps props, float width, float height);
void fixed_toplevel(vw::Ui& ui, vw::ToplevelProps props, const vw::Widget& content);

}  // namespace zwui
