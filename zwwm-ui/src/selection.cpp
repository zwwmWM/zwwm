#include "zwwm-ui/selection.hpp"

#include "zwwm-ui/controls.hpp"
#include "zwwm-ui/theme.hpp"

#include <vw/host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace zwui {
namespace {

const char* mode_name(SelectMode mode) {
  switch (mode) {
    case SelectMode::region: return "Region";
    case SelectMode::window: return "Window";
    case SelectMode::output: return "Screen";
    case SelectMode::color: return "Color";
  }
  return "";
}

#ifndef ZWWM_UI_SHADER_DIRS
#define ZWWM_UI_SHADER_DIRS ""
#endif

// The compiled selection.comp from the first directory that has it; empty when none does.
const std::string& selection_shader() {
  static const std::string path = [] {
    std::string_view directories = ZWWM_UI_SHADER_DIRS;
    while (!directories.empty()) {
      const std::size_t colon = directories.find(':');
      const std::filesystem::path candidate =
          std::filesystem::path(directories.substr(0, colon)) / "selection.vws";
      std::error_code error;
      if (std::filesystem::is_regular_file(candidate, error)) return candidate.string();
      directories = colon == std::string_view::npos ? std::string_view{} : directories.substr(colon + 1);
    }
    return std::string{};
  }();
  return path;
}

vw::Color with_alpha(vw::Color color, float alpha) {
  color[3] = alpha;
  return color;
}

// Dims everything but a rounded `hole` and frames it with translucent accent,
// drawn by the selection shader; plain rectangles stand in without it.
void veil(vw::Ui& ui, float width, float height, std::optional<Rect> hole, vw::Color dim, float radius = 16.0F) {
  const vw::Color frame = with_alpha(theme().accent, 0.7F);
  if (const std::string& shader = selection_shader(); !shader.empty()) {
    std::array<float, 4> params{};
    if (hole && !hole->empty() && width > 0 && height > 0)
      params = {static_cast<float>(hole->x) / width, static_cast<float>(hole->y) / height,
                static_cast<float>(hole->width) / width, static_cast<float>(hole->height) / height};
    ui.rectangle({.width = width, .height = height, .radius = radius, .color = dim,
                  .color2 = with_alpha(theme().accent, 0.08F), .border_width = 2.0F, .border_color = frame,
                  .shader = shader, .shader_params = params});
    return;
  }
  if (!hole || hole->empty()) {
    ui.rectangle({.width = width, .height = height, .color = dim});
    return;
  }
  const auto x = static_cast<float>(hole->x), y = static_cast<float>(hole->y);
  const auto w = static_cast<float>(hole->width), h = static_cast<float>(hole->height);
  const auto band = [&](float bx, float by, float bw, float bh) {
    if (bw <= 0 || bh <= 0) return;
    ui.move(ui.rectangle({.width = bw, .height = bh, .color = dim}), bx, by);
  };
  band(0, 0, width, y);
  band(0, y + h, width, height - y - h);
  band(0, y, x, h);
  band(x + w, y, width - x - w, h);
  ui.move(ui.rectangle({.width = w, .height = h, .radius = radius, .color = with_alpha(theme().accent, 0.08F),
                        .border_width = 2.0F, .border_color = frame}), x, y);
}

Rect normalized(double ax, double ay, double bx, double by, float width, float height) {
  const double left = std::clamp(std::min(ax, bx), 0.0, static_cast<double>(width));
  const double top = std::clamp(std::min(ay, by), 0.0, static_cast<double>(height));
  const double right = std::clamp(std::max(ax, bx), 0.0, static_cast<double>(width));
  const double bottom = std::clamp(std::max(ay, by), 0.0, static_cast<double>(height));
  const int x = static_cast<int>(std::floor(left));
  const int y = static_cast<int>(std::floor(top));
  return {x, y, static_cast<int>(std::ceil(right)) - x, static_cast<int>(std::ceil(bottom)) - y};
}

}  // namespace

void Selection::begin(std::vector<ScreenFrame> frames, std::vector<WindowBox> windows, Options options, Done done) {
  if (active_) finish(std::nullopt);
  frames_ = std::move(frames);
  windows_ = std::move(windows);
  options_ = std::move(options);
  if (options_.modes.empty()) options_.modes.push_back(SelectMode::region);
  mode_ = std::ranges::find(options_.modes, options_.initial) != options_.modes.end() ? options_.initial : options_.modes.front();
  done_ = std::move(done);
  dragging_ = false;
  drag_output_.clear();
  hovered_ = 0;
  active_ = true;
}

const ScreenFrame* Selection::frame(const std::string& output) const {
  const auto found = std::ranges::find(frames_, output, &ScreenFrame::output);
  return found == frames_.end() ? nullptr : &*found;
}

void Selection::finish(std::optional<SelectionResult> result) {
  if (!active_) return;
  active_ = false;
  frames_.clear();
  windows_.clear();
  dragging_ = false;
  Done done = std::move(done_);
  done_ = {};
  if (done) done(std::move(result));
}

void Selection::finish_region(const vw::Output& output) {
  const auto width = static_cast<float>(output.width), height = static_cast<float>(output.height);
  const Rect area = normalized(start_x_, start_y_, end_x_, end_y_, width, height);
  const ScreenFrame* shot = frame(output.name);
  if (area.width < 2 || area.height < 2 || shot == nullptr || width <= 0 || height <= 0) return;
  const double sx = shot->image.width / static_cast<double>(width);
  const double sy = shot->image.height / static_cast<double>(height);
  const Rect pixels{static_cast<int>(std::floor(area.x * sx)), static_cast<int>(std::floor(area.y * sy)),
                    static_cast<int>(std::ceil(area.width * sx)), static_cast<int>(std::ceil(area.height * sy))};
  finish(SelectionResult{.mode = SelectMode::region, .output = output.name, .area = area,
                         .pixels = crop(shot->image, pixels)});
}

void Selection::finish_output(const vw::Output& output) {
  const ScreenFrame* shot = frame(output.name);
  if (shot == nullptr) return;
  finish(SelectionResult{.mode = SelectMode::output, .output = output.name,
                         .area = {0, 0, static_cast<int>(output.width), static_cast<int>(output.height)},
                         .pixels = shot->image});
}

void Selection::build_toolbar(vw::Ui& ui, float width) {
  const vw::Widget panel = ui.rectangle({.width = 1.0F, .height = 1.0F, .radius = 26.0F,
                                         .color = with_alpha(theme().window, 0.92F)});
  std::vector<vw::Widget> buttons;
  if (options_.modes.size() > 1)
    for (const SelectMode mode : options_.modes)
      buttons.push_back(button(ui, {.text = mode_name(mode), .primary = mode == mode_, .min_width = 76.0F,
                                    .on_click = [this, mode] { mode_ = mode; dragging_ = false; hovered_ = 0; }}));
  buttons.push_back(button(ui, {.text = "Cancel", .min_width = 76.0F, .on_click = [this] { cancel(); }}));
  std::vector<vw::Widget> rows;
  if (!options_.prompt.empty())
    rows.push_back(label(ui, {.text = options_.prompt, .color = theme().muted, .max_width = 520.0F}));
  rows.push_back(ui.row(buttons, {.gap = 8.0F}));
  const vw::Widget content = ui.column(rows, {.gap = 10.0F});
  auto& background = ui.scene().rectangles[panel.begin];
  background.width = content.width + 32.0F;
  background.height = content.height + 32.0F;
  ui.move(content, 16.0F, 16.0F);
  const vw::Widget toolbar{.begin = panel.begin, .end = content.end, .width = content.width + 32.0F,
                           .height = content.height + 32.0F};
  ui.move(toolbar, std::round((width - toolbar.width) / 2.0F), 24.0F);
}

void Selection::build(vw::Ui& ui, const vw::Output& output) {
  if (!active_) return;
  const vw::Size configured = vw::surface_size();
  const float width = configured.width != 0 ? static_cast<float>(configured.width) : static_cast<float>(output.width);
  const float height = configured.height != 0 ? static_cast<float>(configured.height) : static_cast<float>(output.height);
  const std::string name = output.name;

  if (frame(name) == nullptr && options_.capture) {
    if (std::optional<vw::Bitmap> image = options_.capture(output); image && !image->empty())
      frames_.push_back({name, std::move(*image)});
  }
  if (const ScreenFrame* shot = frame(name); shot != nullptr)
    ui.image({.bitmap = shot->image, .width = width, .height = height, .fit = vw::ImageFit::stretch});
  else
    ui.rectangle({.width = width, .height = height, .color = vw::rgb(0x000000)});

  std::vector<WindowBox> here;
  for (const WindowBox& window : windows_)
    if (window.output == name && !window.rect.empty()) here.push_back(window);
  const auto window_at = [here](double x, double y) -> std::optional<WindowBox> {
    for (const WindowBox& window : here)
      if (window.rect.contains(x, y)) return window;
    return std::nullopt;
  };

  switch (mode_) {
    case SelectMode::region:
      if (dragging_ && drag_output_ == name)
        veil(ui, width, height, normalized(start_x_, start_y_, end_x_, end_y_, width, height), theme().scrim);
      else
        veil(ui, width, height, std::nullopt, vw::rgba(0x00000050));
      break;
    case SelectMode::window: {
      std::optional<Rect> hole;
      if (hovered_output_ == name)
        for (const WindowBox& window : here)
          if (window.id == hovered_) hole = window.rect;
      veil(ui, width, height, hole, theme().scrim);
      break;
    }
    case SelectMode::output:
      veil(ui, width, height, Rect{6, 6, static_cast<int>(width) - 12, static_cast<int>(height) - 12},
           vw::rgba(0x00000000), 24.0F);
      break;
    case SelectMode::color: break;
  }

  if (mode_ == SelectMode::region && dragging_ && drag_output_ == name) {
    const Rect area = normalized(start_x_, start_y_, end_x_, end_y_, width, height);
    const vw::Widget size = label(ui, {.text = std::to_string(area.width) + " × " + std::to_string(area.height),
                                       .size = 12.0F, .color = theme().text});
    ui.move(size, static_cast<float>(area.x), std::max(0.0F, static_cast<float>(area.y) - size.height - 6.0F));
  }

  vw::Input input;
  if (mode_ == SelectMode::region) {
    input.on_drag_start = [this, name](const vw::DragEvent& event) {
      drag_output_ = name;
      start_x_ = event.start_x; start_y_ = event.start_y;
      end_x_ = event.x; end_y_ = event.y;
      dragging_ = true;
    };
    input.on_drag = [this, name](const vw::DragEvent& event) {
      if (drag_output_ != name) return;
      end_x_ = event.x; end_y_ = event.y;
    };
    input.on_drag_end = [this, output](const vw::DragEvent& event) {
      if (drag_output_ != output.name) return;
      end_x_ = event.x; end_y_ = event.y;
      dragging_ = false;
      if (!event.cancelled) finish_region(output);
    };
    // A plain click takes the window under the pointer.
    input.on_click = [this, name, window_at](const vw::ClickEvent& event) {
      if (!event.left()) return;
      if (const std::optional<WindowBox> window = window_at(event.x, event.y))
        finish(SelectionResult{.mode = SelectMode::window, .output = name, .area = window->rect, .window = window->id});
    };
  } else if (mode_ == SelectMode::output) {
    input.on_click = [this, output](const vw::ClickEvent& event) { if (event.left()) finish_output(output); };
  } else if (mode_ == SelectMode::color) {
    input.on_click = [this, name, width, height](const vw::ClickEvent& event) {
      const ScreenFrame* shot = frame(name);
      if (!event.left() || shot == nullptr || width <= 0 || height <= 0) return;
      const auto x = static_cast<std::uint32_t>(std::clamp(event.x / width, 0.0, 0.9999) * shot->image.width);
      const auto y = static_cast<std::uint32_t>(std::clamp(event.y / height, 0.0, 0.9999) * shot->image.height);
      finish(SelectionResult{.mode = SelectMode::color, .output = name, .color = color_at(shot->image, x, y)});
    };
  }
  ui.hit_area({.width = width, .height = height, .input = std::move(input)});

  if (mode_ == SelectMode::window) {
    // Later hit areas win, so the first (topmost) window goes last.
    for (auto it = here.rbegin(); it != here.rend(); ++it) {
      const WindowBox window = *it;
      const vw::Widget area = ui.hit_area({
          .width = static_cast<float>(window.rect.width), .height = static_cast<float>(window.rect.height),
          .input = {.on_click = [this, window, name](const vw::ClickEvent& event) {
                      if (event.left())
                        finish(SelectionResult{.mode = SelectMode::window, .output = name, .area = window.rect,
                                               .window = window.id});
                    },
                    .on_hover = [this, id = window.id, name](bool inside) {
                      if (inside) { hovered_ = id; hovered_output_ = name; }
                      else if (hovered_ == id) hovered_ = 0;
                    }}});
      ui.move(area, static_cast<float>(window.rect.x), static_cast<float>(window.rect.y));
    }
  }

  build_toolbar(ui, width);

  ui.keyboard([this](const vw::KeyEvent& key) {
    if (key.name == "Escape") { cancel(); return true; }
    const auto pick = [this](SelectMode mode) {
      if (std::ranges::find(options_.modes, mode) == options_.modes.end()) return false;
      mode_ = mode; dragging_ = false; hovered_ = 0;
      return true;
    };
    if (key.name == "r") return pick(SelectMode::region);
    if (key.name == "w") return pick(SelectMode::window);
    if (key.name == "s" || key.name == "o") return pick(SelectMode::output);
    if (key.name == "c") return pick(SelectMode::color);
    return false;
  }, vw::Keyboard::exclusive);
  ui.surface({.width = 0, .height = 0, .anchor = vw::anchor::fill, .layer = vw::Layer::overlay,
              .exclusive_zone = -1, .surface_namespace = "zwwm-selection", .output = name,
              .refresh_interval = 3600});
}

}  // namespace zwui
