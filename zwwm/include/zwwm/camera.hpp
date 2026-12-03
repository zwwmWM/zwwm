#pragma once

#include "zwwm/layout/canvas.hpp"

#include <cstdint>

namespace zwwm {

struct CameraConfig {
  double min_zoom = 0.25;
  double max_zoom = 1.35;
  double zoom_step = 1.1;
};

class Camera {
public:
  explicit Camera(const CameraConfig& config = {});

  void set_config(const CameraConfig& config);
  bool zoom_by_steps(layout::CanvasViewport& viewport, std::int32_t width,
                     std::int32_t height, int steps, std::uint64_t now_us);
  bool pan_by(layout::CanvasViewport& viewport, std::int32_t width,
              std::int32_t height, double dx, double dy, std::uint64_t now_us);
  // Glides the view center to a world point, e.g. a newly focused window.
  bool pan_to(layout::CanvasViewport& viewport, std::int32_t width,
              std::int32_t height, double center_x, double center_y, std::uint64_t now_us);
  bool finish_pan(layout::CanvasViewport& viewport, std::int32_t width,
                  std::int32_t height);
  bool tick(layout::CanvasViewport& viewport, std::int32_t width,
            std::int32_t height, std::uint64_t now_us);
  void stop();

  [[nodiscard]] bool is_animating() const;

private:
  [[nodiscard]] bool settles_to_one(double scale) const;

  CameraConfig config_;
  double zoom_velocity_ = 0.0;
  double pan_velocity_x_ = 0.0, pan_velocity_y_ = 0.0;
  double target_center_x_ = 0.0, target_center_y_ = 0.0;
  std::uint64_t last_update_us_ = 0;
  bool pan_coasting_ = false;
  bool animating_ = false;
};

}  // namespace zwwm
