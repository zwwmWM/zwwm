#pragma once

#include "zwwm/animation.hpp"
#include "zwwm/compositor_server.hpp"
#include "zwwm/overview.hpp"
#include "zwwm/renderer/window.hpp"
#include "zwwm/runtime_config.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace zwwm::backend_scene {

// A client surface as the server last described it, with its content on one GPU.
struct Surface : ShmBufferView {
  renderer::TextureRef texture;
  // False for the client's own DMA-BUF.
  bool owns_texture = false;
  // The nested backend's shm texture, which outlives a switch to DMA-BUFs.
  renderer::TextureRef upload_texture;
  std::uint64_t generation = 0;
  std::vector<std::uint32_t> copy;
  std::optional<renderer::DmabufAttributes> scanout;
  bool damaged = true;
  bool removed = false;
  bool tag_outgoing = false;

  // New position and state; `keep_content` also keeps the size that belongs to the content.
  void place(const ShmBufferView& next, bool keep_content);
  // Everything about new content except its pixels.
  void describe(const ShmBufferView& next);
  // Copies shm pixels and returns the rows and columns that changed.
  renderer::Rect copy_pixels(const ShmBufferView& buffer, bool whole);
  // Keeps a surface from a hidden tag, which only toplevel captures read.
  void store_hidden(const ShmBufferView& buffer, renderer::VulkanRenderer* renderer);
};

// What one output shows.
struct Scene {
  explicit Scene(AnimationConfig config) : animations(std::move(config)) {}

  [[nodiscard]] Surface* find(renderer::NodeId id);
  [[nodiscard]] const Surface* find(renderer::NodeId id) const;
  // An update is only half published, so drawing has to wait.
  [[nodiscard]] bool preparing() const { return tag_transition_preparing || camera_frame_preparing; }

  void set_overview(const ShmBufferView& buffer);
  void begin_tag_transition();
  void finish_tag_transition(int direction, std::uint64_t now);
  void reset(renderer::NodeId root);
  void sort();
  void damage_all();

  // Moves animations to `now`. `copies` animates by CPU copies instead of textures.
  void animate(renderer::Rect area, const std::optional<TagTransitionSample>& tag, std::uint64_t now, bool copies);
  // The same for a GPU frame, where surfaces that finished closing are also dropped.
  std::optional<TagTransitionSample> advance(renderer::Rect area, std::uint64_t now,
                                             const std::function<void(renderer::NodeId)>& dropped = {});
  [[nodiscard]] renderer::FramePlan frame(const RuntimeConfig& config, const renderer::ZwwmOutput& output,
                                          renderer::Rect area, const std::optional<TagTransitionSample>& tag,
                                          std::uint64_t now) const;

  [[nodiscard]] renderer::Rect overview_card(renderer::Rect area, int tag, const RuntimeConfig& config) const;
  [[nodiscard]] OverviewTransform overview_view(renderer::Rect area, int tag, const RuntimeConfig& config) const;
  void draw_overview_cards(renderer::FramePlan& frame, renderer::Rect area, const RuntimeConfig& config) const;

  // Bottom to top.
  std::vector<Surface> surfaces;
  AnimationSystem animations;
  bool tag_transition_preparing = false, camera_frame_preparing = false;
  bool overview = false;
  std::uint32_t overview_active_tag = 1;
  double overview_progress = 0, overview_scroll = 0;

 private:
  [[nodiscard]] renderer::DrawCall overview_layer(renderer::DrawCall draw, renderer::Rect area, int tag,
                                                  const RuntimeConfig& config) const;
};

// A window whose tile appears at `shown`, without any animation or camera.
[[nodiscard]] renderer::ZwwmPlacement placement_at(const Surface& root, const renderer::FloatRect& shown);
// The window that toplevel captures of `id` read, if it is in this list.
[[nodiscard]] const Surface* captured_root(const std::vector<Surface>& surfaces, renderer::NodeId id);
[[nodiscard]] renderer::FramePlan captured_contents(const std::vector<Surface>& surfaces, const Surface& root);

// From logical to the output's physical, rotated pixels.
void transform_frame(renderer::FramePlan& frame, const OutputConfig& output, renderer::Size physical,
                     renderer::Point origin = {}, bool clip_to_output = false);

}  // namespace zwwm::backend_scene
