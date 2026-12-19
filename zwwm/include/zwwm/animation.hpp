#pragma once

#include "zwwm/renderer/frame.hpp"
#include "zwwm/renderer/scene.hpp"

#include <cstdint>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace zwwm {

enum class TagTransitionAxis : std::uint8_t { horizontal, vertical };
enum class CloseReflow : std::uint8_t { slide, scale };
enum class AnimationCurveKind : std::uint8_t { bezier, back, elastic, bounce, spring, path };
enum class AnimationKind : std::uint8_t { open, close, move, fade, tag, overview };
inline constexpr std::size_t kAnimationKinds = 6;

struct AnimationPathPoint {
  bool operator==(const AnimationPathPoint&) const = default;
  std::int32_t x_per_mille = 1000;
  std::int32_t y_per_mille = 1000;
  bool cubic = false;
  std::int32_t x1_per_mille = 0;
  std::int32_t y1_per_mille = 0;
  std::int32_t x2_per_mille = 0;
  std::int32_t y2_per_mille = 0;
};

struct AnimationCurve {
  bool operator==(const AnimationCurve&) const = default;
  AnimationCurveKind kind = AnimationCurveKind::bezier;
  std::int32_t x1_per_mille = 220;
  std::int32_t y1_per_mille = 0;
  std::int32_t x2_per_mille = 300;
  std::int32_t y2_per_mille = 1000;
  std::uint32_t overshoot_per_mille = 100;
  std::uint32_t oscillations = 3;
  std::uint32_t damping = 6;
  std::uint32_t stiffness = 200;
  std::uint32_t mass_per_mille = 1000;
  std::vector<AnimationPathPoint> path;
};

struct NamedAnimationCurve {
  bool operator==(const NamedAnimationCurve&) const = default;
  std::string name;
  AnimationCurve curve;
};

[[nodiscard]] double evaluate_curve(const AnimationCurve& curve, double t);

struct AnimationConfig {
  bool operator==(const AnimationConfig&) const = default;
  bool enabled = false;
  std::uint32_t duration_ms = 320;
  std::uint32_t open_duration_ms = 0;
  std::uint32_t close_duration_ms = 0;
  std::uint32_t move_duration_ms = 0;
  std::uint32_t fade_duration_ms = 0;
  std::uint32_t tag_duration_ms = 360;
  std::uint32_t overview_duration_ms = 280;
  std::uint32_t spring_stiffness = 200;
  std::uint32_t spring_damping = 18;
  std::uint32_t spring_mass_per_mille = 1000;
  std::uint32_t bezier_x1_per_mille = 220;
  std::uint32_t bezier_y1_per_mille = 0;
  std::uint32_t bezier_x2_per_mille = 300;
  std::uint32_t bezier_y2_per_mille = 1000;
  bool open_window = true;
  bool resize = true;
  bool close = true;
  std::uint32_t open_scale_per_mille = 900;
  std::uint32_t close_scale_per_mille = 800;
  std::uint32_t open_offset_px = 0;
  std::uint32_t close_offset_px = 0;
  std::uint32_t tag_scale_per_mille = 1000;
  std::uint32_t tag_parallax_per_mille = 1000;
  std::uint32_t tag_fade_per_mille = 0;
  TagTransitionAxis tag_transition_axis = TagTransitionAxis::horizontal;
  CloseReflow close_reflow = CloseReflow::slide;
  std::string curve;
  std::array<std::string, kAnimationKinds> kind_curves{};
  std::vector<NamedAnimationCurve> curves;

  [[nodiscard]] std::optional<AnimationCurve> find_curve(std::string_view name) const;
  [[nodiscard]] AnimationCurve curve_for(AnimationKind kind) const;
};

struct AnimationTarget {
  std::uint64_t id = 0;
  renderer::Rect bounds;
  // False snaps bounds changes.
  bool animate = true;
  // False skips presence transitions.
  bool animate_presence = true;
  // Track continuously moving geometry.
  bool track = false;
  // Camera-driven geometry follows one shared viewport, never per-window easing.
  bool camera_motion = false;
  bool scale_reflow = true;
};

struct AnimationSample {
  renderer::Rect bounds;
  // Unrounded bounds, for subpixel motion.
  renderer::FloatRect precise;
  float opacity = 1.0F;
  bool closing = false;
};
struct TagTransitionSample {
  int direction = 0;
  float progress = 1.0F;
  std::uint32_t scale_per_mille = 1000;
  std::uint32_t parallax_per_mille = 1000;
  std::uint32_t fade_per_mille = 0;
  TagTransitionAxis axis = TagTransitionAxis::horizontal;
};

struct TagRootSample {
  renderer::Rect bounds;
  renderer::FloatRect precise;
  float opacity = 1.0F;
};

// Applies output-wide tag motion to one toplevel root.
[[nodiscard]] TagRootSample transform_tag_root(renderer::Rect bounds, std::uint32_t output_width,
                                                std::uint32_t output_height,
                                                const TagTransitionSample& transition, bool outgoing);
[[nodiscard]] TagRootSample transform_tag_root(renderer::FloatRect bounds, std::uint32_t output_width,
                                                std::uint32_t output_height,
                                                const TagTransitionSample& transition, bool outgoing);

// Times are steady-clock microseconds; durations in the config stay in milliseconds.
class AnimationSystem {
 public:
  explicit AnimationSystem(AnimationConfig config = {});

  void set_config(AnimationConfig config, std::uint64_t now_us);
  void update(std::span<const AnimationTarget> targets, std::uint64_t now_us);
  [[nodiscard]] std::optional<AnimationSample> sample(std::uint64_t id, std::uint64_t now_us) const;
  [[nodiscard]] bool active(std::uint64_t now_us) const;
  [[nodiscard]] bool retains(std::uint64_t id) const;
  [[nodiscard]] std::vector<std::uint64_t> retained_ids() const;
  void start_tag_transition(int direction, std::uint64_t now_us);
  [[nodiscard]] std::optional<TagTransitionSample> tag_transition(std::uint64_t now_us) const;
  void remove(std::uint64_t id);

 private:
  enum class Transition : std::uint8_t { idle, resizing, tracking, scaling };
  enum class Presence : std::uint8_t { steady, opening, closing };
  struct State {
    std::array<double, 4> from;
    renderer::Rect target;
    State(renderer::Rect initial, renderer::Rect goal)
        : from{static_cast<double>(initial.origin.x), static_cast<double>(initial.origin.y),
               static_cast<double>(initial.size.width), static_cast<double>(initial.size.height)},
          target(goal) {}
    float from_opacity = 1.0F;
    float target_opacity = 1.0F;
    std::uint64_t started_us = 0;
    Transition transition = Transition::idle;
    Presence presence = Presence::steady;
    std::uint64_t presence_started_us = 0;
    double from_scale = 1.0, target_scale = 1.0;
    double from_offset = 0.0, target_offset = 0.0;
    std::uint32_t reflow_duration_ms = 0;
    bool present = true;
  };

  [[nodiscard]] float progress(const State& state, std::uint64_t now_us) const;
  [[nodiscard]] float progress(std::uint64_t started_us, std::uint32_t duration_ms,
                               std::uint64_t now_us, AnimationKind kind) const;
  [[nodiscard]] std::uint32_t move_duration() const;
  [[nodiscard]] std::uint32_t transition_duration(const State& state) const;
  [[nodiscard]] AnimationSample sample_state(const State& state, std::uint64_t now_us) const;
  [[nodiscard]] float presence_progress(const State& state, std::uint64_t now_us, bool fade = false) const;
  [[nodiscard]] std::uint32_t presence_duration(const State& state, bool fade = false) const;
  void prune(std::uint64_t now_us);

  AnimationConfig config_;
  std::array<AnimationCurve, kAnimationKinds> curves_{};
  std::optional<std::uint64_t> reflow_started_us_;
  std::unordered_map<std::uint64_t, State> states_;
  std::optional<std::pair<int, std::uint64_t>> tag_transition_;
};

}  // namespace zwwm
