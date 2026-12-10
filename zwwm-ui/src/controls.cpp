#include "zwwm-ui/controls.hpp"

#include "zwwm-ui/theme.hpp"

#include <vw/icon.hpp>
#include <vw/text.hpp>

#include <algorithm>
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
  const vw::Widget box = ui.rectangle({.width = width, .height = props.height, .radius = 8.0F, .color = fill,
                                       .border_width = props.primary ? 0.0F : 1.0F,
                                       .border_color = theme().border, .input = std::move(input)});
  const vw::Widget text = ui.text({.text = props.text, .font = theme().font, .size = 14.0F,
                                   .weight = vw::weight::medium, .color = ink});
  return ui.stack({box, text}, {.clip = false});
}

vw::Widget checkbox(vw::Ui& ui, const CheckProps& props) {
  const auto toggle = [props](const vw::ClickEvent& event) {
    if (event.left() && props.enabled && props.on_toggle) props.on_toggle(!props.checked);
  };
  const vw::Widget box = ui.rectangle({.width = 18.0F, .height = 18.0F, .radius = 5.0F,
                                       .color = props.checked ? theme().accent : theme().raised,
                                       .border_width = props.checked ? 0.0F : 1.0F,
                                       .border_color = theme().border});
  std::vector<vw::Widget> mark{box};
  if (props.checked)
    mark.push_back(ui.rectangle({.width = 8.0F, .height = 8.0F, .radius = 2.0F, .color = theme().on_accent}));
  const vw::Widget tick = ui.stack(mark, {.clip = false});
  const vw::Widget text = label(ui, {.text = props.text, .color = props.enabled ? theme().text : theme().muted});
  return ui.row({tick, text}, {.gap = 10.0F, .input = {.on_click = toggle}});
}

vw::Widget icon(vw::Ui& ui, std::string_view name, float size) {
  const std::filesystem::path path = vw::resolve_icon(name, static_cast<int>(size));
  if (path.empty()) return spacer(ui, size, size);
  return ui.image({.path = path.string(), .width = size, .height = size, .fit = vw::ImageFit::contain});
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

vw::Widget dialog(vw::Ui& ui, const DialogFrame& frame, std::vector<vw::Widget> content,
                  std::vector<vw::Widget> buttons) {
  const float inner = frame.width - 48.0F;
  const vw::Widget card = ui.rectangle({.width = frame.width, .height = 1.0F, .radius = 14.0F,
                                        .color = theme().window, .border_width = 1.0F,
                                        .border_color = theme().border});
  std::vector<vw::Widget> rows;
  if (!frame.title.empty())
    rows.push_back(label(ui, {.text = frame.title, .size = 17.0F, .weight = vw::weight::semibold,
                              .max_width = inner, .max_lines = 2}));
  if (!frame.body.empty())
    rows.push_back(label(ui, {.text = frame.body, .color = theme().muted, .max_width = inner, .max_lines = 0}));
  for (const vw::Widget& widget : content) rows.push_back(widget);
  if (!buttons.empty())
    rows.push_back(ui.row(buttons, {.gap = 10.0F, .width = inner, .justify = vw::Justify::end}));
  if (rows.empty()) rows.push_back(spacer(ui, inner, 1.0F));
  const vw::Widget body = ui.column(rows, {.gap = 16.0F, .width = inner, .align = vw::Align::start});
  // The card was drawn first so it sits under the content; stretch it to fit.
  auto& rectangle = ui.scene().rectangles[card.begin];
  rectangle.height = body.height + 48.0F;
  ui.move(body, 24.0F, 24.0F);
  return vw::Widget{.begin = card.begin, .end = body.end, .width = frame.width, .height = body.height + 48.0F};
}

}  // namespace zwui
