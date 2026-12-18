#include "zwwm-ui/selection.hpp"

#include "zwwm-ui/controls.hpp"
#include "zwwm-ui/theme.hpp"

#include <vw/host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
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
  pointer_output_.clear();
  loupe_ = {};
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

vw::Bitmap Selection::frozen(const std::string& output, Rect area, bool hdr) const {
  const ScreenFrame* shot = frame(output);
  const std::optional<vw::Output> info = vw::output(output);
  if (shot == nullptr || !info || info->width == 0 || info->height == 0) return {};
  const double sx = shot->image.width / static_cast<double>(info->width);
  const double sy = shot->image.height / static_cast<double>(info->height);
  return crop(hdr ? shot->hdr : shot->image, {static_cast<int>(std::floor(area.x * sx)), static_cast<int>(std::floor(area.y * sy)),
                            static_cast<int>(std::ceil(area.width * sx)), static_cast<int>(std::ceil(area.height * sy))});
}

void Selection::finish_region(const vw::Output& output) {
  const auto width = static_cast<float>(output.width), height = static_cast<float>(output.height);
  const Rect area = normalized(start_x_, start_y_, end_x_, end_y_, width, height);
  if (area.width < 2 || area.height < 2 || frame(output.name) == nullptr || width <= 0 || height <= 0) return;
  finish(SelectionResult{.mode = SelectMode::region, .output = output.name, .area = area,
                         .pixels = frozen(output.name, area), .hdr_pixels = frozen(output.name, area, true)});
}

void Selection::finish_output(const vw::Output& output) {
  const ScreenFrame* shot = frame(output.name);
  if (shot == nullptr) return;
  finish(SelectionResult{.mode = SelectMode::output, .output = output.name,
                         .area = {0, 0, static_cast<int>(output.width), static_cast<int>(output.height)},
                         .pixels = shot->image, .hdr_pixels = shot->hdr});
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
  // vw capped the radius to the 1 px it was made with.
  background.radius = 26.0F;
  ui.move(content, 16.0F, 16.0F);
  const vw::Widget toolbar{.begin = panel.begin, .end = content.end, .width = content.width + 32.0F,
                           .height = content.height + 32.0F};
  ui.move(toolbar, std::round((width - toolbar.width) / 2.0F), 24.0F);
}

void Selection::build_loupe(vw::Ui& ui, const vw::Output& output, float width, float height) {
  const ScreenFrame* shot = frame(output.name);
  if (pointer_output_ != output.name || shot == nullptr || shot->image.empty() || width <= 0 || height <= 0) return;
  // An odd count keeps the picked pixel in the middle cell.
  constexpr long cells = 15;
  constexpr float diameter = 140.0F;
  const vw::Bitmap& image = shot->image;
  const long image_width = static_cast<long>(image.width);
  const long image_height = static_cast<long>(image.height);
  // The same mapping the click uses, so the loupe shows the pixel that is picked.
  const long ix = std::clamp(static_cast<long>(pointer_x_ / width * static_cast<double>(image_width)), 0L, image_width - 1);
  const long iy = std::clamp(static_cast<long>(pointer_y_ / height * static_cast<double>(image_height)), 0L, image_height - 1);
  // One loupe pixel per output pixel, so nearest-neighbour cells stay sharp.
  const auto size = static_cast<std::uint32_t>(std::max(1.0, std::round(diameter * output.scale)));
  if (loupe_.output != output.name || loupe_.x != ix || loupe_.y != iy || loupe_.size != size) {
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(size) * size, 0xff000000U);
    for (std::uint32_t v = 0; v < size; ++v) {
      const long sy = iy - cells / 2 + static_cast<long>(v) * cells / static_cast<long>(size);
      if (sy < 0 || sy >= image_height) continue;
      for (std::uint32_t u = 0; u < size; ++u) {
        const long sx = ix - cells / 2 + static_cast<long>(u) * cells / static_cast<long>(size);
        if (sx < 0 || sx >= image_width) continue;
        pixels[static_cast<std::size_t>(v) * size + u] =
            rgba8_at(image, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy));
      }
    }
    loupe_ = {output.name, ix, iy, size, make_bitmap(size, size, std::move(pixels))};
  }

  const auto cx = static_cast<float>(pointer_x_), cy = static_cast<float>(pointer_y_);
  const float r = diameter / 2.0F;
  const auto colour = color_at(image, static_cast<std::uint32_t>(ix), static_cast<std::uint32_t>(iy));
  const vw::Color picked{static_cast<float>(colour[0]), static_cast<float>(colour[1]), static_cast<float>(colour[2]), 1.0F};
  const vw::Color inverted{1.0F - picked[0], 1.0F - picked[1], 1.0F - picked[2], 1.0F};

  ui.move(ui.rectangle({.width = diameter + 10.0F, .height = diameter + 10.0F, .radius = r + 5.0F,
                        .color = with_alpha(theme().window, 0.9F)}),
          cx - r - 5.0F, cy - r - 5.0F);
  ui.move(ui.image({.bitmap = loupe_.image, .width = diameter, .height = diameter, .fit = vw::ImageFit::stretch,
                    .radius = r}),
          cx - r, cy - r);
  const float cell = diameter / static_cast<float>(cells);
  ui.move(ui.rectangle({.width = cell, .height = cell, .radius = 2.0F, .color = vw::rgba(0x00000000),
                        .border_width = 1.5F, .border_color = inverted}),
          cx - cell / 2.0F, cy - cell / 2.0F);

  char hex[8];
  std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", static_cast<int>(std::lround(picked[0] * 255.0F)),
                static_cast<int>(std::lround(picked[1] * 255.0F)), static_cast<int>(std::lround(picked[2] * 255.0F)));
  const float pill_width = text_width(hex, 14.0F, vw::weight::semibold) + 28.0F;
  const vw::Widget pill = ui.rectangle({.width = pill_width, .height = 30.0F, .radius = 15.0F, .color = picked});
  const vw::Widget text = ui.text({.text = hex, .font = theme().font, .size = 14.0F, .weight = vw::weight::semibold,
                                   .color = inverted});
  const vw::Widget label = ui.stack({pill, text}, {.clip = false});
  // Below the loupe, or above it near the bottom edge.
  float top = cy + r + 12.0F;
  if (top + label.height > height) top = cy - r - 12.0F - label.height;
  ui.move(label, cx - label.width / 2.0F, top);
}

void Selection::build(vw::Ui& ui, const vw::Output& output) {
  if (!active_) return;
  const vw::Size configured = vw::surface_size();
  const float width = configured.width != 0 ? static_cast<float>(configured.width) : static_cast<float>(output.width);
  const float height = configured.height != 0 ? static_cast<float>(configured.height) : static_cast<float>(output.height);
  const std::string name = output.name;

  if (frame(name) == nullptr && options_.capture) {
    if (std::optional<vw::Bitmap> image = options_.capture(output); image && !image->empty())
      frames_.push_back({name, std::move(*image), {}});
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
        finish(SelectionResult{.mode = SelectMode::window, .output = name, .area = window->rect, .window = window->id,
                               .pixels = frozen(name, window->rect), .hdr_pixels = frozen(name, window->rect, true)});
    };
  } else if (mode_ == SelectMode::output) {
    input.on_click = [this, output](const vw::ClickEvent& event) { if (event.left()) finish_output(output); };
  } else if (mode_ == SelectMode::color) {
    input.on_motion = [this, name](const vw::MotionEvent& event) {
      pointer_output_ = name;
      pointer_x_ = event.x;
      pointer_y_ = event.y;
    };
    input.on_hover = [this, name](bool inside) {
      if (!inside && pointer_output_ == name) pointer_output_.clear();
    };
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
                                               .window = window.id, .pixels = frozen(name, window.rect),
                                               .hdr_pixels = frozen(name, window.rect, true)});
                    },
                    .on_hover = [this, id = window.id, name](bool inside) {
                      if (inside) { hovered_ = id; hovered_output_ = name; }
                      else if (hovered_ == id) hovered_ = 0;
                    }}});
      ui.move(area, static_cast<float>(window.rect.x), static_cast<float>(window.rect.y));
    }
  }

  if (mode_ == SelectMode::color) build_loupe(ui, output, width, height);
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
