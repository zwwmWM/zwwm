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

// Themed icon by name; an empty spacer when the theme lacks it.
vw::Widget icon(vw::Ui& ui, std::string_view name, float size);

// A portal "choices" entry: a checkbox without options, else a selector
// that cycles through them on click.
struct Choice {
  std::string id;
  std::string label;
  std::vector<std::pair<std::string, std::string>> options;
  std::string selected;
};
vw::Widget choice(vw::Ui& ui, Choice& choice);

// A card with a title, wrapped body and buttons on its bottom right.
struct DialogFrame {
  float width = 460.0F;
  std::string title;
  std::string body;
};
vw::Widget dialog(vw::Ui& ui, const DialogFrame& frame, std::vector<vw::Widget> content,
                  std::vector<vw::Widget> buttons);

}  // namespace zwui
