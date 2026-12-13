#pragma once

#include "zwwm/renderer/color.hpp"

namespace zwwm::renderer {

void set_view(ColorTransform& transform, const Primaries& source, View view, double peak_luminance,
              const Primaries& limiting);

}  // namespace zwwm::renderer
