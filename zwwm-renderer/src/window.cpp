#include "zwwm/renderer/window.hpp"

#include <zwwm-vlk/device.hpp>
#include <zwwm-vlk/image.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace zwwm::renderer {
namespace {

// ZWWM_STATE_* in zwwm.glsl.
constexpr std::uint32_t kFocused = 1U;
constexpr std::uint32_t kFullscreen = 2U;
constexpr std::uint32_t kPopup = 4U;

constexpr std::array<float, 4> kWhite{1.0F, 1.0F, 1.0F, 1.0F};
constexpr std::array<float, 4> kBlack{0.0F, 0.0F, 0.0F, 1.0F};

bool in_texture(const ZwwmSurface& surface) {
  return !surface.popup && surface.texture != nullptr && surface.size.width > 0 && surface.size.height > 0;
}

std::array<float, 4> crop(const ZwwmSurface& surface, const Rect& part) {
  const auto& uv = surface.source_uv;
  const float width = uv[2] - uv[0], height = uv[3] - uv[1];
  const int part_width = static_cast<int>(part.size.width), part_height = static_cast<int>(part.size.height);
  const int surface_width = static_cast<int>(surface.size.width), surface_height = static_cast<int>(surface.size.height);
  return {uv[0] + width * part.origin.x / surface_width, uv[1] + height * part.origin.y / surface_height,
          uv[0] + width * (part.origin.x + part_width) / surface_width,
          uv[1] + height * (part.origin.y + part_height) / surface_height};
}

void convert_color(DrawCall& draw, const ZwwmSurface& surface, const ZwwmOutput& output) {
  if (surface.color)
    draw.color_transform = working_space_transform(*surface.color, output.hdr, output.sdr_white, output.maximum_luminance);
}

void apply_blur(DrawCall& draw, const ZwwmBlur& blur) {
  draw.background_blur_radius = blur.radius;
  draw.background_blur_passes = blur.passes;
  draw.background_blur_brightness = blur.brightness;
  draw.background_blur_contrast = blur.contrast;
  draw.background_blur_saturation = blur.saturation;
  draw.background_blur_noise = blur.noise;
}

// Remaps a draw laid out on whole pixels onto the unrounded animation bounds.
// `grid` pins content to that output's pixels, so text never resamples mid-motion.
void subpixel_geometry(DrawCall& draw, const Rect& from, const FloatRect& to, const ZwwmOutput* grid = nullptr) {
  if (draw.geometry || from.size.width == 0 || from.size.height == 0) return;
  if (to.origin.x == from.origin.x && to.origin.y == from.origin.y &&
      to.size.width == from.size.width && to.size.height == from.size.height) return;
  const double sx = to.size.width / from.size.width, sy = to.size.height / from.size.height;
  const auto map = [&](const Rect& r) -> FloatRect {
    return {{to.origin.x + (r.origin.x - from.origin.x) * sx, to.origin.y + (r.origin.y - from.origin.y) * sy},
            {r.size.width * sx, r.size.height * sy}};
  };
  DrawGeometry geometry;
  geometry.bounds = map(draw.bounds);
  geometry.toplevel = draw.toplevel_bounds.size.width == 0 ? FloatRect(draw.toplevel_bounds) : map(draw.toplevel_bounds);
  if (draw.clip_bounds) geometry.clip = map(*draw.clip_bounds);
  if (draw.texture_bounds) geometry.texture = map(*draw.texture_bounds);
  if (grid != nullptr) {
    const double scale = grid->scale > 0.0 ? grid->scale : 1.0;
    const auto snap = [&](double value, std::int32_t origin) {
      return origin + std::round((value - origin) * scale) / scale;
    };
    // Content keeps its buffer size; only the frame around it scales fractionally.
    auto& content = geometry.texture ? *geometry.texture : geometry.bounds;
    const auto& source = draw.texture_bounds ? *draw.texture_bounds : draw.bounds;
    content = {{snap(content.origin.x, grid->origin.x), snap(content.origin.y, grid->origin.y)},
               {static_cast<double>(source.size.width), static_cast<double>(source.size.height)}};
  }
  draw.geometry = geometry;
}

void camera_geometry(DrawCall& draw, const ZwwmPlacement& placement, const ZwwmSurface& surface, const Rect& visible,
                     bool base) {
  if (!placement.camera) return;
  const auto& camera = *placement.camera;
  const Rect& tile = placement.frame;
  const Rect sampled = placement.bounds();
  const double scale = camera.scale;
  const float rounded_scale = placement.scale();
  if (rounded_scale > 0.0F) {
    const float correction = static_cast<float>(scale) / rounded_scale;
    draw.corner_radius *= correction;
    draw.texture_corner_radius *= correction;
    draw.border_width *= correction;
    draw.clip_radius *= correction;
  }
  const auto project = [&](const Rect& rect) -> FloatRect {
    const double x = rect.origin.x, y = rect.origin.y;
    return {{camera.offset_x + (camera.world_x + (x - tile.origin.x)) * scale,
             camera.offset_y + (camera.world_y + (y - tile.origin.y)) * scale},
            {rect.size.width * scale, rect.size.height * scale}};
  };
  DrawGeometry precise;
  precise.toplevel = project(tile);
  const auto content = project(placement.content);
  precise.bounds = precise.toplevel;
  if (draw.shader_role == ShaderRole::shadow) {
    const double correction = rounded_scale > 0.0F ? scale / rounded_scale : 1.0;
    const double left = (sampled.origin.x - draw.bounds.origin.x) * correction;
    const double top = (sampled.origin.y - draw.bounds.origin.y) * correction;
    precise.bounds = {{precise.toplevel.origin.x - left, precise.toplevel.origin.y - top},
                      {precise.toplevel.size.width + (static_cast<double>(draw.bounds.size.width) - sampled.size.width) * correction,
                       precise.toplevel.size.height + (static_cast<double>(draw.bounds.size.height) - sampled.size.height) * correction}};
  } else if (draw.shader_role == ShaderRole::border) {
    precise.texture = content;
  } else {
    const double sx = content.size.width / std::max(1, static_cast<int>(placement.content.size.width));
    const double sy = content.size.height / std::max(1, static_cast<int>(placement.content.size.height));
    if (base) {
      precise.texture = FloatRect{content.origin, {visible.size.width * sx, visible.size.height * sy}};
    } else {
      precise.bounds = {{content.origin.x + (surface.position.x - visible.origin.x) * sx,
                         content.origin.y + (surface.position.y - visible.origin.y) * sy},
                        {surface.size.width * sx, surface.size.height * sy}};
    }
    if (!surface.popup) precise.clip = content;
  }
  draw.geometry = precise;
}

// Reaches under the ring so its antialiased edge never shows the backdrop.
void extend_under_border(DrawCall& draw) {
  if (draw.clip_bounds) {
    auto& clip = *draw.clip_bounds;
    clip = {{clip.origin.x - 1, clip.origin.y - 1}, {clip.size.width + 2U, clip.size.height + 2U}};
  }
  if (draw.geometry && draw.geometry->clip) {
    auto& clip = *draw.geometry->clip;
    clip = {{clip.origin.x - 1.0, clip.origin.y - 1.0}, {clip.size.width + 2.0, clip.size.height + 2.0}};
  }
  if (draw.clip_radius > 0.0F) draw.clip_radius += 1.0F;
}

}  // namespace

Rect visible_part(const Rect& geometry, Size size) {
  const auto width = static_cast<std::int32_t>(size.width), height = static_cast<std::int32_t>(size.height);
  const auto left = std::clamp(geometry.origin.x, 0, width), top = std::clamp(geometry.origin.y, 0, height);
  const auto right = std::clamp<std::int64_t>(std::int64_t{geometry.origin.x} + geometry.size.width, left, width);
  const auto bottom = std::clamp<std::int64_t>(std::int64_t{geometry.origin.y} + geometry.size.height, top, height);
  if (right == left || bottom == top) return {{0, 0}, size};
  return {{left, top}, {static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top)}};
}

bool touches(const DrawCall& draw, const Rect& area) {
  const FloatRect bounds = draw.geometry ? draw.geometry->bounds : FloatRect(draw.bounds);
  return bounds.origin.x + bounds.size.width > area.origin.x && bounds.origin.y + bounds.size.height > area.origin.y &&
         bounds.origin.x < area.origin.x + static_cast<double>(area.size.width) &&
         bounds.origin.y < area.origin.y + static_cast<double>(area.size.height);
}

Rect ZwwmPlacement::bounds() const {
  if (!shown) return frame;
  const auto within = [](double value, double least) {
    return std::clamp(std::round(value), least, static_cast<double>(std::numeric_limits<std::int32_t>::max()));
  };
  constexpr double lowest = std::numeric_limits<std::int32_t>::min();
  return {{static_cast<std::int32_t>(within(shown->origin.x, lowest)),
           static_cast<std::int32_t>(within(shown->origin.y, lowest))},
          {static_cast<std::uint32_t>(within(shown->size.width, 1.0)),
           static_cast<std::uint32_t>(within(shown->size.height, 1.0))}};
}

Rect ZwwmPlacement::shown_content() const {
  const Rect tile = bounds();
  if (frame.empty()) return tile;
  const auto project_x = [&](std::int64_t x) {
    return tile.origin.x + static_cast<std::int32_t>(std::lround(
        static_cast<double>(x - frame.origin.x) * tile.size.width / frame.size.width));
  };
  const auto project_y = [&](std::int64_t y) {
    return tile.origin.y + static_cast<std::int32_t>(std::lround(
        static_cast<double>(y - frame.origin.y) * tile.size.height / frame.size.height));
  };
  const auto left = project_x(content.origin.x), top = project_y(content.origin.y);
  const auto right = project_x(std::int64_t{content.origin.x} + content.size.width);
  const auto bottom = project_y(std::int64_t{content.origin.y} + content.size.height);
  return {{left, top}, {static_cast<std::uint32_t>(std::max(0, right - left)),
                        static_cast<std::uint32_t>(std::max(0, bottom - top))}};
}

float ZwwmPlacement::scale() const {
  if (frame.empty()) return 1.0F;
  const Rect tile = bounds();
  return std::max(0.0F, std::min(static_cast<float>(tile.size.width) / frame.size.width,
                                 static_cast<float>(tile.size.height) / frame.size.height));
}

const ZwwmSurface* ZwwmSurfaceTree::root() const {
  const auto found = std::ranges::find(surfaces_, root_, &ZwwmSurface::id);
  if (found == surfaces_.end() || found->size.width == 0 || found->size.height == 0) return nullptr;
  return &*found;
}

void ZwwmSurfaceTree::set_surfaces(std::vector<ZwwmSurface> surfaces) {
  if (surfaces == surfaces_) return;
  surfaces_ = std::move(surfaces);
  stale_ = true;
}

FramePlan ZwwmSurfaceTree::contents(double scale) const {
  FramePlan frame;
  for (const auto& surface : surfaces_) {
    if (!in_texture(surface)) continue;
    auto& draw = frame.draws.emplace_back();
    draw.node_id = surface.id;
    draw.bounds = rounded(FloatRect({surface.position.x * scale, surface.position.y * scale},
                                    {surface.size.width * scale, surface.size.height * scale}));
    draw.texture = surface.texture;
    draw.source_uv = surface.source_uv;
    draw.opaque = surface.opaque;
  }
  return frame;
}

std::optional<ZwwmSurface> ZwwmSurfaceTree::texture(VulkanRenderer& renderer, const ZwwmOutput& output) {
  const auto* base = root();
  const auto count = std::ranges::count_if(surfaces_, in_texture);
  if (base == nullptr || count == 0) return std::nullopt;
  const bool base_drawn = in_texture(*base);
  ZwwmSurface whole = *base;
  whole.position = {};
  if (count == 1 && base_drawn) return whole;

  const auto& last = composed_for_;
  const bool same_output = last.scale == output.scale && last.ten_bit == output.ten_bit && last.hdr == output.hdr &&
                           last.sdr_white == output.sdr_white && last.maximum_luminance == output.maximum_luminance;
  whole.opaque = base_drawn && base->opaque;
  if ((stale_ || composed_ == nullptr || !same_output) && !compose(renderer, output, *base, whole.opaque))
    return std::nullopt;
  whole.texture = composed_;
  whole.source_uv = {0.0F, 0.0F, 1.0F, 1.0F};
  whole.color.reset();
  return whole;
}

bool ZwwmSurfaceTree::compose(VulkanRenderer& renderer, const ZwwmOutput& output, const ZwwmSurface& base, bool opaque) {
  if (!renderer.ready()) return false;
  const double limit = renderer.device()->limits().maxImageDimension2D;
  const double scale =
      std::min({output.scale > 0.0 ? output.scale : 1.0, limit / base.size.width, limit / base.size.height});
  const auto pixels = [scale](std::uint32_t length) {
    return static_cast<std::uint32_t>(std::max(1L, std::lround(length * scale)));
  };
  const Size size{pixels(base.size.width), pixels(base.size.height)};
  const bool hdr_content = output.hdr && std::ranges::any_of(surfaces_, [](const ZwwmSurface& surface) {
    return surface.color.has_value();
  });
  // The 10-bit format has only two bits of alpha, too few for a see-through window.
  const bool extended = hdr_content || (output.ten_bit && !opaque);
  const TargetFormat format = extended         ? TargetFormat::extended
                              : output.ten_bit ? TargetFormat::ten_bit
                                               : TargetFormat::standard;
  if (composed_ == nullptr || composed_->width() != size.width || composed_->height() != size.height ||
      VulkanRenderer::format_of(composed_) != format)
    composed_ = renderer.create_target(size, format);
  if (composed_ == nullptr) return false;

  auto frame = contents(scale);
  auto draw = frame.draws.begin();
  for (const auto& surface : surfaces_)
    if (in_texture(surface)) convert_color(*draw++, surface, output);
  if (!renderer.render(frame, composed_, std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F})) {
    composed_.reset();
    return false;
  }
  composed_for_ = output;
  stale_ = false;
  return true;
}

void ZwwmWindow::draw(const ZwwmOutput& output, const ZwwmPlacement& placement, FramePlan& frame) const {
  const auto* base = root();
  if (base == nullptr) return;
  const Rect visible = visible_part(geometry, base->size);
  for (const auto& surface : surfaces())
    if (surface.texture != nullptr) draw_surface(surface, visible, output, placement, frame);
}

void ZwwmWindow::draw_surface(const ZwwmSurface& surface, const Rect& visible, const ZwwmOutput& output,
                              const ZwwmPlacement& placement, FramePlan& frame) const {
  const Rect bounds = placement.bounds(), content = placement.shown_content();
  const int content_width = static_cast<int>(content.size.width), content_height = static_cast<int>(content.size.height);
  if (content_width <= 0 || content_height <= 0) return;
  const FloatRect precise = placement.shown.value_or(FloatRect(placement.frame));
  const bool base = surface.id == id(), decorated = base && !fullscreen;
  const float scale = placement.scale();
  const float border_width = style.border_width * scale;
  const float inner_radius = style.corner_radius * scale;
  const float outer_radius = inner_radius + border_width;
  const float content_opacity = placement.opacity * opacity;
  const auto describe = [&](DrawCall& draw, ShaderRole role, const std::string& shader) {
    draw.shader_role = role;
    draw.shader_name = shader;
    draw.shader_time = frame.shader_time;
    draw.toplevel_id = id();
    draw.toplevel_bounds = bounds;
    draw.toplevel_state = focused ? kFocused : 0U;
  };

  const float shadow_size = style.shadow_size * scale;
  const auto extent = static_cast<std::int32_t>(std::ceil(shadow_size));
  if (decorated && extent > 0 && content_opacity > 0.0F) {
    const auto offset_x = static_cast<std::int32_t>(std::lround(style.shadow_offset.x * scale));
    const auto offset_y = static_cast<std::int32_t>(std::lround(style.shadow_offset.y * scale));
    // Shadow shaders read their size from the border width.
    DrawCall shadow(surface.id,
                    Rect{{bounds.origin.x - extent + offset_x, bounds.origin.y - extent + offset_y},
                         {bounds.size.width + 2U * static_cast<std::uint32_t>(extent),
                          bounds.size.height + 2U * static_cast<std::uint32_t>(extent)}},
                    content_opacity, kBlack, nullptr, outer_radius, shadow_size);
    describe(shadow, ShaderRole::shadow, style.shadow_shader);
    camera_geometry(shadow, placement, surface, visible, base);
    subpixel_geometry(shadow, bounds, precise);
    if (placement.tiled) {
      if (!frame.tiled_shadows_end) frame.tiled_shadows_end = frame.draws.size();
      frame.draws.insert(frame.draws.begin() + static_cast<std::ptrdiff_t>(*frame.tiled_shadows_end), std::move(shadow));
      ++*frame.tiled_shadows_end;
    } else {
      frame.draws.push_back(std::move(shadow));
    }
  }

  const int goal_width = static_cast<int>(placement.content.size.width > 0 ? placement.content.size.width : visible.size.width);
  const int goal_height = static_cast<int>(placement.content.size.height > 0 ? placement.content.size.height : visible.size.height);
  Rect area = bounds;
  if (!base) {
    const int x = surface.position.x - visible.origin.x, y = surface.position.y - visible.origin.y;
    const int width = static_cast<int>(surface.size.width), height = static_cast<int>(surface.size.height);
    area = {{content.origin.x + x * content_width / goal_width, content.origin.y + y * content_height / goal_height},
            {static_cast<std::uint32_t>(std::max(1, width * content_width / goal_width)),
             static_cast<std::uint32_t>(std::max(1, height * content_height / goal_height))}};
  }
  DrawCall draw(surface.id, area, content_opacity, kWhite, surface.texture, decorated ? outer_radius : 0.0F, 0.0F,
                base ? crop(surface, visible) : surface.source_uv,
                surface.popup ? std::nullopt : std::optional<Rect>{content},
                surface.popup || fullscreen ? 0.0F : inner_radius);
  draw.opaque = surface.opaque;
  convert_color(draw, surface, output);
  describe(draw, ShaderRole::window, style.window_shader);
  draw.toplevel_state |= (fullscreen ? kFullscreen : 0U) | (surface.popup ? kPopup : 0U);
  draw.shared_backdrop = decorated && placement.tiled;
  if (base) {
    draw.texture_bounds = Rect{content.origin,
        {static_cast<std::uint32_t>(std::max<std::int64_t>(1, std::int64_t{visible.size.width} * content_width / goal_width)),
         static_cast<std::uint32_t>(std::max<std::int64_t>(1, std::int64_t{visible.size.height} * content_height / goal_height))}};
    draw.texture_corner_radius = fullscreen ? 0.0F : inner_radius;
  }
  apply_blur(draw, style.blur);
  camera_geometry(draw, placement, surface, visible, base);
  subpixel_geometry(draw, bounds, precise, &output);
  const auto ring = static_cast<std::int32_t>(std::lround(border_width));
  if (decorated && ring > 0) extend_under_border(draw);
  if (!placement.area || touches(draw, *placement.area)) frame.draws.push_back(std::move(draw));

  if (!decorated || ring <= 0) return;
  // A whole-pixel ring around the client area, which travels in texture_bounds.
  const auto grow = 2U * static_cast<std::uint32_t>(ring);
  DrawCall border(surface.id,
                  Rect{{content.origin.x - ring, content.origin.y - ring},
                       {content.size.width + grow, content.size.height + grow}},
                  placement.opacity, kWhite, nullptr, inner_radius + static_cast<float>(ring), static_cast<float>(ring));
  describe(border, ShaderRole::border, style.border_shader);
  border.texture_bounds = content;
  border.texture_corner_radius = inner_radius;
  camera_geometry(border, placement, surface, visible, base);
  subpixel_geometry(border, bounds, precise);
  frame.draws.push_back(std::move(border));
}

void ZwwmLayer::draw(const ZwwmOutput& output, FramePlan& frame) const {
  for (const auto& surface : surfaces())
    if (surface.texture != nullptr) draw_surface(surface, output, frame);
}

void ZwwmLayer::draw_surface(const ZwwmSurface& surface, const ZwwmOutput& output, FramePlan& frame) const {
  DrawCall draw(surface.id, Rect{{position.x + surface.position.x, position.y + surface.position.y}, surface.size},
                opacity, kWhite, surface.texture, 0.0F, 0.0F, surface.source_uv);
  draw.opaque = surface.opaque && opacity == 1.0F;
  convert_color(draw, surface, output);
  apply_blur(draw, blur);
  draw.background_mask_texture = mask_blur;
  draw.background_mask_alpha_threshold = blur_alpha_threshold;
  frame.draws.push_back(std::move(draw));
}

}  // namespace zwwm::renderer
