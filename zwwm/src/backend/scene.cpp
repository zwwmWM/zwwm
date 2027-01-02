#include "scene.hpp"

#include <wayland-zwayland-server.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string_view>
#include <tuple>

namespace zwwm::backend_scene {
namespace {

namespace protocol = zwayland::generated;

renderer::Size extent(std::int32_t width, std::int32_t height) {
  return {static_cast<std::uint32_t>(std::max(0, width)), static_cast<std::uint32_t>(std::max(0, height))};
}

// A window's tile as the camera shows it.
renderer::Rect assigned_tile(const Surface& surface) {
  const auto size = extent(surface.assigned_tile_width, surface.assigned_tile_height);
  const double scale = surface.camera_scale;
  const double x = surface.canvas_camera ? static_cast<double>(surface.camera_world_x)
                                         : surface.assigned_tile_x - surface.camera_center_x;
  const double y = surface.canvas_camera ? static_cast<double>(surface.camera_world_y)
                                         : surface.assigned_tile_y - surface.camera_center_y;
  const double origin_x = surface.canvas_camera ? surface.camera_offset_x
                                                : surface.camera_offset_x + surface.camera_center_x;
  const double origin_y = surface.canvas_camera ? surface.camera_offset_y
                                                : surface.camera_offset_y + surface.camera_center_y;
  const auto left = static_cast<std::int32_t>(std::lround(origin_x + x * scale));
  const auto top = static_cast<std::int32_t>(std::lround(origin_y + y * scale));
  const auto right = static_cast<std::int32_t>(std::lround(origin_x + (x + size.width) * scale));
  const auto bottom = static_cast<std::int32_t>(std::lround(origin_y + (y + size.height) * scale));
  return {{left, top},
          {static_cast<std::uint32_t>(std::max<std::int64_t>(1, static_cast<std::int64_t>(right) - left)),
           static_cast<std::uint32_t>(std::max<std::int64_t>(1, static_cast<std::int64_t>(bottom) - top))}};
}

renderer::ZwwmSurface client_surface(const Surface& surface, renderer::Point position = {}) {
  renderer::ZwwmSurface result;
  result.id = surface.surface_id;
  result.texture = surface.texture;
  result.position = position;
  result.size = extent(surface.logical_width, surface.logical_height);
  result.source_uv = {surface.source_left, surface.source_top, surface.source_right, surface.source_bottom};
  result.opaque = surface.opaque;
  result.popup = surface.popup;
  result.color = surface.image_description;
  return result;
}

renderer::ZwwmBlur blur_settings(const RuntimeConfig& config, std::uint32_t radius, std::string_view shader = {}) {
  const auto percent = [&](std::string_view name, std::int32_t fallback, std::int32_t limit) {
    return std::clamp(config.shader_integer(shader, name, fallback), 0, limit) / 100.0F;
  };
  renderer::ZwwmBlur blur;
  blur.radius = static_cast<float>(radius);
  blur.passes = static_cast<std::uint32_t>(std::clamp(config.shader_integer(shader, "blur_passes", 3), 1, 8));
  blur.brightness = percent("blur_brightness", 100, 200);
  blur.contrast = percent("blur_contrast", 100, 200);
  blur.saturation = percent("blur_saturation", 100, 200);
  blur.noise = percent("blur_noise", 0, 100);
  return blur;
}

// Look and state are per surface: each keeps what the server last sent for it.
renderer::ZwwmWindow window_for(const RuntimeConfig& config, const Surface& root, const Surface& surface, bool shadow) {
  renderer::ZwwmWindow window(root.surface_id);
  window.focused = surface.focused;
  window.fullscreen = root.fullscreen;
  window.opacity = surface.compositor_opacity;
  auto& style = window.style;
  style.window_shader = surface.window_shader;
  style.border_shader = surface.border_shader;
  style.corner_radius = static_cast<float>(config.radius());
  style.border_width = static_cast<float>(config.border_width());
  style.blur = blur_settings(config, surface.background_blur_radius, surface.window_shader);
  if (!shadow || config.shadow_shader.empty()) return window;
  const auto setting = [&](std::string_view name, std::int32_t fallback) {
    return config.shader_integer(config.shadow_shader, name, fallback);
  };
  style.shadow_shader = config.shadow_shader;
  style.shadow_size = static_cast<float>(std::max(0, setting("size", 24)));
  style.shadow_offset = {setting("offset_x", 0), setting("offset_y", 0)};
  return window;
}

void transform_geometry(renderer::DrawGeometry& geometry, const OutputConfig& output, renderer::Size physical,
                        renderer::Point origin) {
  const auto transform = [&](renderer::FloatRect& r) {
    const double scale = output.scale_per_mille / 1000.0;
    const double x = (r.origin.x - origin.x) * scale;
    const double y = (r.origin.y - origin.y) * scale;
    const double w = r.size.width * scale, h = r.size.height * scale;
    switch (output.transform) {
      case OutputTransform::rotate_90: r = {{physical.width - y - h, x}, {h, w}}; break;
      case OutputTransform::rotate_180: r = {{physical.width - x - w, physical.height - y - h}, {w, h}}; break;
      case OutputTransform::rotate_270: r = {{y, physical.height - x - w}, {h, w}}; break;
      default: r = {{x, y}, {w, h}}; break;
    }
  };
  transform(geometry.bounds);
  transform(geometry.toplevel);
  if (geometry.clip) transform(*geometry.clip);
  if (geometry.texture) transform(*geometry.texture);
}

}  // namespace

void Surface::place(const ShmBufferView& next, bool keep_content) {
  const ShmBufferView last = std::exchange(static_cast<ShmBufferView&>(*this), next);
  pixels = nullptr;
  dmabuf = nullptr;
  width = last.width;
  height = last.height;
  format = last.format;
  buffer_id = last.buffer_id;
  source_left = last.source_left;
  source_top = last.source_top;
  source_right = last.source_right;
  source_bottom = last.source_bottom;
  opaque = last.opaque;
  image_description = last.image_description;
  tearing = last.tearing;
  scene_rank = last.scene_rank;
  layer_priority = last.layer_priority;
  root_order = last.root_order;
  tree_order = last.tree_order;
  layer_surface = last.layer_surface;
  background_blur_ignore_alpha = last.background_blur_ignore_alpha;
  logical_width = keep_content ? last.logical_width : assigned_content_width;
  logical_height = keep_content ? last.logical_height : assigned_content_height;
  if (keep_content) {
    window_geometry_x = last.window_geometry_x;
    window_geometry_y = last.window_geometry_y;
    window_geometry_width = last.window_geometry_width;
    window_geometry_height = last.window_geometry_height;
    content_ready = last.content_ready;
  }
  removed = tag_outgoing = false;
}

void Surface::describe(const ShmBufferView& next) {
  static_cast<ShmBufferView&>(*this) = next;
  // Only valid while the server is publishing.
  pixels = nullptr;
  dmabuf = nullptr;
  removed = tag_outgoing = false;
}

renderer::Rect Surface::copy_pixels(const ShmBufferView& buffer, bool whole) {
  copy.resize(static_cast<std::size_t>(buffer.width) * buffer.height);
  const int left = std::clamp(whole ? 0 : buffer.damage_x, 0, buffer.width);
  const int top = std::clamp(whole ? 0 : buffer.damage_y, 0, buffer.height);
  const int right = std::clamp(whole ? buffer.width : buffer.damage_x + buffer.damage_width, left, buffer.width);
  const int bottom = std::clamp(whole ? buffer.height : buffer.damage_y + buffer.damage_height, top, buffer.height);
  for (int y = top; buffer.pixels != nullptr && y < bottom; ++y) {
    auto* row = copy.data() + static_cast<std::size_t>(y) * buffer.width;
    std::memcpy(row + left, buffer.pixels + static_cast<std::size_t>(y) * buffer.stride + left * sizeof(std::uint32_t),
                static_cast<std::size_t>(right - left) * sizeof(std::uint32_t));
    if (buffer.format == protocol::WL_SHM_FORMAT_XRGB8888)
      for (int x = left; x < right; ++x) row[x] |= 0xff000000U;
  }
  return {{left, top}, extent(right - left, bottom - top)};
}

void Surface::store_hidden(const ShmBufferView& buffer, renderer::VulkanRenderer* renderer) {
  describe(buffer);
  content_ready = true;
  if (buffer.dmabuf != nullptr) {
    if (renderer != nullptr && (texture == nullptr || owns_texture || generation != buffer.buffer_generation)) {
      texture = renderer->import_dmabuf(*buffer.dmabuf);
      owns_texture = false;
    }
    copy.clear();
  } else {
    copy_pixels(buffer, true);
    const auto size = extent(buffer.width, buffer.height);
    if (renderer != nullptr)
      texture = renderer->upload(owns_texture ? texture : nullptr, copy.data(), size.width, size.height, size.width);
    owns_texture = texture != nullptr;
  }
  generation = buffer.buffer_generation;
}

Surface* Scene::find(renderer::NodeId id) {
  const auto found = std::ranges::find(surfaces, id, &Surface::surface_id);
  return found == surfaces.end() ? nullptr : &*found;
}

const Surface* Scene::find(renderer::NodeId id) const {
  const auto found = std::ranges::find(surfaces, id, &Surface::surface_id);
  return found == surfaces.end() ? nullptr : &*found;
}

void Scene::set_overview(const ShmBufferView& buffer) {
  overview = buffer.overview;
  overview_active_tag = buffer.overview_active_tag;
  overview_progress = buffer.overview_progress;
  overview_scroll = buffer.overview_scroll;
}

void Scene::begin_tag_transition() {
  for (auto& surface : surfaces) {
    const auto* root = find(surface.root_surface_id);
    if (root != nullptr && root->toplevel) surface.tag_outgoing = true;
  }
  tag_transition_preparing = true;
}

void Scene::finish_tag_transition(int direction, std::uint64_t now) {
  tag_transition_preparing = false;
  animations.start_tag_transition(direction, now);
}

void Scene::reset(renderer::NodeId root) {
  animations.remove(root);
  for (auto& surface : surfaces)
    if (surface.root_surface_id == root || surface.surface_id == root) surface.removed = surface.damaged = true;
}

void Scene::sort() {
  std::stable_sort(surfaces.begin(), surfaces.end(), [](const Surface& left, const Surface& right) {
    return std::tie(left.scene_rank, left.layer_priority, left.root_order, left.tree_order) <
           std::tie(right.scene_rank, right.layer_priority, right.root_order, right.tree_order);
  });
}

void Scene::damage_all() {
  for (auto& surface : surfaces) surface.damaged = true;
}

void Scene::animate(renderer::Rect area, const std::optional<TagTransitionSample>& tag, std::uint64_t now, bool copies) {
  std::vector<AnimationTarget> targets;
  targets.reserve(surfaces.size());
  for (const auto& surface : surfaces) {
    if (!surface.toplevel) continue;
    const auto bounds = assigned_tile(surface);
    if (tag && !bounds.intersects(area)) {
      animations.remove(surface.surface_id);
      continue;
    }
    const bool content = copies ? !surface.copy.empty() : surface.texture != nullptr;
    if (!surface.removed && surface.content_ready && content)
      targets.push_back({surface.surface_id, bounds, !surface.suppress_geometry_animation,
                         !surface.restore_scene && (!tag || surface.tag_outgoing), surface.track_geometry_animation,
                         surface.camera_motion || surface.restore_scene, surface.scale_close_reflow});
  }
  animations.update(targets, now);
  for (auto& surface : surfaces)
    surface.track_geometry_animation = surface.camera_motion = surface.restore_scene = false;
}

std::optional<TagTransitionSample> Scene::advance(renderer::Rect area, std::uint64_t now,
                                                  const std::function<void(renderer::NodeId)>& dropped) {
  const auto tag = overview ? std::nullopt : animations.tag_transition(now);
  if (!tag) {
    for (auto& surface : surfaces) {
      if (!surface.tag_outgoing) continue;
      animations.remove(surface.root_surface_id);
      surface.removed = true;
    }
  }
  animate(area, tag, now, false);
  std::erase_if(surfaces, [&](const Surface& surface) {
    if (!surface.removed || animations.retains(surface.root_surface_id)) return false;
    if (dropped) dropped(surface.surface_id);
    return true;
  });
  return tag;
}

renderer::FramePlan Scene::frame(const RuntimeConfig& config, const renderer::ZwwmOutput& output, renderer::Rect area,
                                 const std::optional<TagTransitionSample>& tag, std::uint64_t now) const {
  renderer::FramePlan frame;
  frame.draw_background = true;
  frame.shader_time = static_cast<float>(now % 1000000000U) / 1000000.0F;
  frame.overview_backdrop = overview;
  frame.overview_backdrop_opacity = static_cast<float>(overview_progress);
  frame.overview_backdrop_blur_radius = config.overview_backdrop_blur_radius;
  frame.overview_backdrop_blur_passes = config.overview_backdrop_blur_passes;
  if (overview) draw_overview_cards(frame, area, config);

  for (const auto& surface : surfaces) {
    const auto* root = find(surface.root_surface_id);
    if (root == nullptr || !root->content_ready || surface.texture == nullptr || root->logical_width <= 0 ||
        root->logical_height <= 0) continue;
    if (!root->toplevel) {
      renderer::ZwwmLayer layer(surface.surface_id);
      layer.position = {surface.x, surface.y};
      layer.opacity = surface.compositor_opacity;
      layer.blur = blur_settings(config, surface.background_blur_radius);
      layer.mask_blur = surface.layer_surface;
      layer.blur_alpha_threshold = surface.background_blur_ignore_alpha;
      layer.draw_surface(client_surface(surface), output, frame);
      if (!overview || !root->layer_surface) continue;
      const auto draw = std::move(frame.draws.back());
      frame.draws.pop_back();
      for (int card = 1; card <= 9; ++card) {
        auto projected = overview_layer(draw, area, card, config);
        if (touches(projected, area)) frame.draws.push_back(std::move(projected));
      }
      continue;
    }

    const auto sample = animations.sample(root->surface_id, now);
    if (!sample) continue;
    const auto moved = tag ? transform_tag_root(sample->precise, area.size.width, area.size.height, *tag, root->tag_outgoing)
                           : TagRootSample{sample->bounds, sample->precise, 1.0F};
    auto placement = placement_at(*root, moved.precise);
    placement.opacity = sample->opacity * moved.opacity;
    // Canvas windows overlap, so they need their own backdrops and shadows in stacking order.
    placement.tiled = root->layer_priority == 0 && !root->canvas_camera;
    if (overview) placement.area = area;
    if (root->canvas_camera && !root->fullscreen && moved.bounds == assigned_tile(*root))
      placement.camera = renderer::ZwwmCamera{.scale = root->camera_scale, .offset_x = root->camera_offset_x,
                                              .offset_y = root->camera_offset_y, .world_x = root->camera_world_x,
                                              .world_y = root->camera_world_y};
    const auto visible = renderer::visible_part({{root->window_geometry_x, root->window_geometry_y},
                                                 extent(root->window_geometry_width, root->window_geometry_height)},
                                                extent(root->logical_width, root->logical_height));
    window_for(config, *root, surface, surface.toplevel && !overview)
        .draw_surface(client_surface(surface, {surface.x - root->x, surface.y - root->y}), visible, output, placement,
                      frame);
  }
  return frame;
}

renderer::Rect Scene::overview_card(renderer::Rect area, int tag, const RuntimeConfig& config) const {
  return overview_tag_rect(area, overview_scroll, tag, overview_progress, static_cast<int>(overview_active_tag), {},
                           config.overview_stack_master, config.overview_master_ratio / 100.0);
}

OverviewTransform Scene::overview_view(renderer::Rect area, int tag, const RuntimeConfig& config) const {
  return overview_scene_transform(area, area, overview_scroll, tag, overview_progress,
                                  static_cast<int>(overview_active_tag), config.overview_stack_master,
                                  config.overview_master_ratio / 100.0);
}

void Scene::draw_overview_cards(renderer::FramePlan& frame, renderer::Rect area, const RuntimeConfig& config) const {
  const float radius = config.overview_scene_radius;
  for (int tag = 1; tag <= 9; ++tag) {
    const auto card = overview_card(area, tag, config);
    if (card.origin.y + static_cast<int>(card.size.height) <= area.origin.y ||
        card.origin.y >= area.origin.y + static_cast<int>(area.size.height)) continue;
    const float amount = std::clamp(overview_progress, 0.0, 1.0);
    // A neutral, scene-only shadow. No sampled background or colored glow.
    for (int step = 4; step >= 1; --step) {
      const int spread = static_cast<int>(std::lround(step * 2 * amount));
      const int offset = static_cast<int>(std::lround(3 * amount));
      auto& shadow = frame.draws.emplace_back(0,
          renderer::Rect{{card.origin.x - spread, card.origin.y - spread + offset},
                         {card.size.width + 2 * spread, card.size.height + 2 * spread}},
          amount * 0.035F, std::array<float, 4>{0, 0, 0, 1}, nullptr);
      shadow.corner_radius = radius * amount + spread;
    }
    auto& background = frame.draws.emplace_back(0, card, 1.0F, std::array<float, 4>{0.125F, 0.141F, 0.169F, 1.0F}, nullptr);
    background.shader_role = renderer::ShaderRole::background;
    background.shader_name = config.background_shader;
    background.shader_time = frame.shader_time;
    background.corner_radius = radius * std::clamp(overview_progress, 0.0, 1.0);
    background.clip_bounds = card;
    background.clip_radius = background.corner_radius;
    background.strict_clip = true;
  }
}

renderer::DrawCall Scene::overview_layer(renderer::DrawCall draw, renderer::Rect area, int tag,
                                         const RuntimeConfig& config) const {
  const auto view = overview_view(area, tag, config);
  const auto source = draw.bounds;
  draw.bounds = overview_project(source, view);
  draw.toplevel_bounds = draw.bounds;
  draw.corner_radius *= view.scale;
  draw.background_blur_radius *= view.scale;
  const auto card = overview_card(area, tag, config);
  renderer::DrawGeometry geometry;
  geometry.bounds = {{source.origin.x * view.scale + view.x, source.origin.y * view.scale + view.y},
                     {source.size.width * view.scale, source.size.height * view.scale}};
  geometry.toplevel = geometry.bounds;
  geometry.clip = renderer::FloatRect(card);
  draw.geometry = geometry;
  draw.clip_bounds = card;
  draw.clip_radius = static_cast<float>(config.overview_scene_radius) * std::clamp(overview_progress, 0.0, 1.0);
  draw.strict_clip = true;
  return draw;
}

renderer::ZwwmPlacement placement_at(const Surface& root, const renderer::FloatRect& shown) {
  renderer::ZwwmPlacement result;
  result.frame = {{root.assigned_tile_x, root.assigned_tile_y}, extent(root.assigned_tile_width, root.assigned_tile_height)};
  result.content = {{root.assigned_content_x, root.assigned_content_y},
                    extent(root.assigned_content_width, root.assigned_content_height)};
  result.shown = shown;
  return result;
}

const Surface* captured_root(const std::vector<Surface>& surfaces, renderer::NodeId id) {
  const auto found = std::ranges::find_if(surfaces, [id](const Surface& surface) {
    return surface.surface_id == id && surface.root_surface_id == id && surface.toplevel && !surface.removed &&
           surface.content_ready && surface.logical_width > 0 && surface.logical_height > 0;
  });
  return found == surfaces.end() ? nullptr : &*found;
}

renderer::FramePlan captured_contents(const std::vector<Surface>& surfaces, const Surface& root) {
  std::vector<renderer::ZwwmSurface> tree;
  for (const auto& surface : surfaces)
    if (surface.root_surface_id == root.surface_id && !surface.removed)
      tree.push_back(client_surface(surface, {surface.x - root.x, surface.y - root.y}));
  renderer::ZwwmSurfaceTree window(root.surface_id);
  window.set_surfaces(std::move(tree));
  return window.contents();
}

void transform_frame(renderer::FramePlan& frame, const OutputConfig& output, renderer::Size physical,
                     renderer::Point origin, bool clip_to_output) {
  const auto scale = output.scale_per_mille / 1000.0F;
  const auto transform = [&](renderer::Rect& rect) {
    rect.origin.x -= origin.x;
    rect.origin.y -= origin.y;
    rect = output.physical_bounds(rect, physical);
  };
  for (auto& draw : frame.draws) {
    if (draw.geometry) transform_geometry(*draw.geometry, output, physical, origin);
    transform(draw.bounds);
    if (!draw.toplevel_bounds.empty()) transform(draw.toplevel_bounds);
    if (draw.clip_bounds) transform(*draw.clip_bounds);
    else if (clip_to_output) draw.clip_bounds = output.physical_bounds({{0, 0}, output.logical_size(physical)}, physical);
    if (draw.texture_bounds) transform(*draw.texture_bounds);
    draw.corner_radius *= scale;
    draw.texture_corner_radius *= scale;
    draw.border_width *= scale;
    draw.clip_radius *= scale;
    draw.background_blur_radius *= scale;
    draw.glass_refraction *= scale;
    draw.glass_dispersion *= scale;
    draw.texture_transform = static_cast<std::uint32_t>(output.transform);
  }
}

}  // namespace zwwm::backend_scene
