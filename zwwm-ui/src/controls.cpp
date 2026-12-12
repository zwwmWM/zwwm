#include "zwwm-ui/controls.hpp"

#include "zwwm-ui/theme.hpp"

#include <vw/host.hpp>
#include <vw/icon.hpp>
#include <vw/text.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <memory>

namespace zwui {

float text_width(std::string_view text, float size, int weight) {
  if (text.empty()) return 0.0F;
  const std::vector<vw::CaretStop> stops = vw::caret_stops(text, theme().font, size, weight);
  return stops.empty() ? 0.0F : stops.back().x;
}

vw::Widget label(vw::Ui& ui, const LabelProps& props) {
  return ui.text({.text = props.text, .font = theme().font, .size = props.size, .weight = props.weight,
                  .color = props.color[3] == 0.0F ? theme().text : props.color,
                  .max_width = props.max_width, .max_lines = props.max_lines});
}

vw::Widget spacer(vw::Ui& ui, float width, float height) {
  return ui.hit_area({.width = std::max(1.0F, width), .height = std::max(1.0F, height)});
}

vw::Widget button(vw::Ui& ui, const ButtonProps& props) {
  const float width = std::max(props.min_width, text_width(props.text, 14.0F, vw::weight::medium) + 32.0F);
  vw::Color fill = props.primary ? theme().accent : theme().raised;
  vw::Color ink = props.primary ? theme().on_accent : theme().text;
  if (!props.enabled) {
    fill = theme().panel;
    ink = theme().muted;
  }
  vw::Input input;
  if (props.enabled && props.on_click) {
    input.on_click = [click = props.on_click](const vw::ClickEvent& event) { if (event.left()) click(); };
    input.hover = vw::Hover{.color = props.primary ? theme().accent_hover : theme().hover};
  }
  const vw::Widget box = ui.rectangle({.width = width, .height = props.height, .radius = props.height / 2.0F,
                                       .color = fill, .input = std::move(input)});
  const vw::Widget text = ui.text({.text = props.text, .font = theme().font, .size = 14.0F,
                                   .weight = vw::weight::medium, .color = ink});
  return ui.stack({box, text}, {.clip = false});
}

vw::Widget checkbox(vw::Ui& ui, const CheckProps& props) {
  const auto toggle = [props](const vw::ClickEvent& event) {
    if (event.left() && props.enabled && props.on_toggle) props.on_toggle(!props.checked);
  };
  const vw::Widget box = ui.rectangle({.width = 20.0F, .height = 20.0F, .radius = 7.0F,
                                       .color = props.checked ? theme().accent : theme().hover});
  std::vector<vw::Widget> mark{box};
  if (props.checked)
    mark.push_back(ui.rectangle({.width = 8.0F, .height = 8.0F, .radius = 4.0F, .color = theme().on_accent}));
  const vw::Widget tick = ui.stack(mark, {.clip = false});
  const vw::Widget text = label(ui, {.text = props.text, .color = props.enabled ? theme().text : theme().muted});
  return ui.row({tick, text}, {.gap = 10.0F, .input = {.on_click = toggle}});
}

vw::Widget icon(vw::Ui& ui, std::string_view name, float size, std::string_view fallback) {
  const std::filesystem::path path = name.empty() ? std::filesystem::path{} : vw::resolve_icon(name, static_cast<int>(size));
  if (path.empty()) return letter_glyph(ui, size, fallback.empty() ? name : fallback);
  return ui.image({.path = path.string(), .width = size, .height = size, .fit = vw::ImageFit::contain});
}

namespace {

// Places a built shape at (x, y) inside a size x size box (stack anchors are top-left).
vw::Widget at(vw::Widget widget, float x, float y) {
  widget.anchor = vw::anchor::top_left;
  widget.margin = {static_cast<std::int32_t>(std::lround(y)), 0, 0, static_cast<std::int32_t>(std::lround(x))};
  return widget;
}

vw::Color alpha(vw::Color color, float value) {
  color[3] = value;
  return color;
}

}  // namespace

vw::Widget folder_glyph(vw::Ui& ui, float size) {
  const vw::Widget tab = ui.rectangle({.width = size * 0.42F, .height = size * 0.3F, .radius = size * 0.09F,
                                       .color = alpha(theme().accent, 0.65F)});
  const vw::Widget body = ui.rectangle({.width = size, .height = size * 0.66F, .radius = size * 0.14F,
                                        .color = theme().accent});
  return ui.stack({at(tab, size * 0.04F, size * 0.14F), at(body, 0.0F, size * 0.26F)},
                  {.width = size, .height = size, .clip = false});
}

vw::Widget file_glyph(vw::Ui& ui, float size, std::string_view extension) {
  const vw::Widget page = ui.rectangle({.width = size * 0.76F, .height = size, .radius = size * 0.16F,
                                        .color = theme().hover});
  std::vector<vw::Widget> parts{at(page, size * 0.12F, 0.0F)};
  std::string text(extension.substr(0, 4));
  for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (!text.empty() && size >= 16.0F) {
    const float font = std::max(6.0F, size * (text.size() > 3 ? 0.2F : 0.24F));
    const vw::Widget badge = ui.text({.text = text, .font = theme().font, .size = font,
                                      .weight = vw::weight::bold, .color = theme().accent});
    parts.push_back(at(badge, (size - badge.width) / 2.0F, size * 0.62F - badge.height / 2.0F));
  }
  return ui.stack(parts, {.width = size, .height = size, .clip = false});
}

vw::Widget monitor_glyph(vw::Ui& ui, float size) {
  const vw::Widget screen = ui.rectangle({.width = size, .height = size * 0.64F, .radius = size * 0.12F,
                                          .color = theme().accent});
  const vw::Widget glass = ui.rectangle({.width = size * 0.84F, .height = size * 0.48F, .radius = size * 0.07F,
                                         .color = alpha(theme().on_accent, 0.35F)});
  const vw::Widget stand = ui.rectangle({.width = size * 0.36F, .height = size * 0.1F, .radius = size * 0.05F,
                                         .color = alpha(theme().accent, 0.7F)});
  return ui.stack({at(screen, 0.0F, size * 0.08F), at(glass, size * 0.08F, size * 0.16F),
                   at(stand, size * 0.32F, size * 0.8F)},
                  {.width = size, .height = size, .clip = false});
}

vw::Widget letter_glyph(vw::Ui& ui, float size, std::string_view text) {
  // The last dotted part names an app id ("org.mozilla.firefox" shows F).
  std::string_view name = text;
  if (const std::size_t dot = name.rfind('.'); dot != std::string_view::npos && dot + 1 < name.size())
    name = name.substr(dot + 1);
  std::string letter = name.empty() ? "?" : std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(name.front()))));
  const vw::Widget tile = ui.rectangle({.width = size, .height = size, .radius = size * 0.3F, .color = theme().selection});
  const vw::Widget glyph = ui.text({.text = letter, .font = theme().font, .size = size * 0.48F,
                                    .weight = vw::weight::semibold, .color = theme().text});
  return ui.stack({tile, glyph}, {.width = size, .height = size, .clip = false});
}

vw::Widget choice(vw::Ui& ui, Choice& entry) {
  if (entry.options.empty()) {
    const bool checked = entry.selected == "true";
    return checkbox(ui, {.text = entry.label, .checked = checked,
                         .on_toggle = [&entry](bool on) { entry.selected = on ? "true" : "false"; }});
  }
  auto current = std::ranges::find_if(entry.options, [&](const auto& option) { return option.first == entry.selected; });
  if (current == entry.options.end()) {
    current = entry.options.begin();
    entry.selected = current->first;
  }
  const vw::Widget name = label(ui, {.text = entry.label, .color = theme().muted});
  const vw::Widget value = button(ui, {.text = current->second + "  ▾", .min_width = 140.0F, .height = 30.0F,
                                       .on_click = [&entry] {
    auto at = std::ranges::find_if(entry.options, [&](const auto& option) { return option.first == entry.selected; });
    if (at == entry.options.end() || ++at == entry.options.end()) at = entry.options.begin();
    entry.selected = at->first;
  }});
  return ui.row({name, value}, {.gap = 12.0F});
}

vw::Widget dialog(vw::Ui& ui, const DialogFrame& frame, const WidgetsBuilder& content,
                  const WidgetsBuilder& buttons) {
  constexpr float pad = 24.0F;
  const float inner = frame.width - 2 * pad;
  // The window's background; drawn first so everything below sits on it.
  const vw::Widget card = ui.rectangle({.width = frame.width, .height = 1.0F, .color = theme().window});
  std::vector<vw::Widget> rows;
  if (!frame.title.empty())
    rows.push_back(label(ui, {.text = frame.title, .size = 18.0F, .weight = vw::weight::semibold,
                              .max_width = inner, .max_lines = 2}));
  if (!frame.body.empty())
    rows.push_back(label(ui, {.text = frame.body, .color = theme().muted, .max_width = inner, .max_lines = 0}));
  if (content)
    for (const vw::Widget& widget : content(ui)) rows.push_back(widget);
  if (buttons) {
    const std::vector<vw::Widget> row = buttons(ui);
    if (!row.empty()) rows.push_back(ui.row(row, {.gap = 10.0F, .width = inner, .justify = vw::Justify::end}));
  }
  if (rows.empty()) rows.push_back(spacer(ui, inner, 1.0F));
  const vw::Widget body = ui.column(rows, {.gap = 18.0F, .width = inner, .align = vw::Align::start});
  ui.scene().rectangles[card.begin].height = body.height + 2 * pad;
  ui.move(body, pad, pad);
  return vw::Widget{.begin = card.begin, .end = body.end, .width = frame.width, .height = body.height + 2 * pad};
}

void fixed_toplevel(vw::Ui& ui, vw::ToplevelProps props, float width, float height) {
  const auto pixels = [](float value) {
    return static_cast<std::uint32_t>(std::clamp(std::ceil(value), 1.0F, 8192.0F));
  };
  const std::uint32_t fixed_width = pixels(width);
  const std::uint32_t fixed_height = pixels(height);
  vw::set_toplevel_size(fixed_width, fixed_height);
  props.width = static_cast<float>(fixed_width);
  props.height = static_cast<float>(fixed_height);
  ui.toplevel(props);
}

void fixed_toplevel(vw::Ui& ui, vw::ToplevelProps props, const vw::Widget& content) {
  fixed_toplevel(ui, std::move(props), content.width, content.height);
}

}  // namespace zwui
