#version 450
#include "zwwm.glsl"

// Liquid glass over the compositor's dual-Kawase backdrop (blur_radius / blur_passes).
layout(set = 1, binding = 0, std140) uniform Config {
  int radius;
  int rounding_power;
  float rim_width;
  float refraction;
  int chromatic_centi_px;
  int tint_per_mille;
  int client_opacity;
} config;

float power_length(vec2 value, float power) {
  return pow(pow(value.x, power) + pow(value.y, power), 1.0 / power);
}

// Negative inside the window's rounded rectangle, centered on the origin.
float shape(vec2 point, vec2 half_size, float radius, float power) {
  float r = clamp(radius, 0.0, min(half_size.x, half_size.y));
  vec2 d = abs(point) - half_size + vec2(r);
  return power_length(max(d, vec2(0.0)), power) + min(max(d.x, d.y), 0.0) - r;
}

// Inward depth blurred over a wide kernel; its slope turns smoothly through corners.
float soft_depth(vec2 point, vec2 half_size, float radius, float power, float spread, float limit) {
  const float weights[5] = float[5](0.0625, 0.25, 0.375, 0.25, 0.0625);
  float sum = 0.0;
  for (int y = 0; y < 5; ++y)
    for (int x = 0; x < 5; ++x)
      sum += weights[x] * weights[y] *
          clamp(-shape(point + vec2(float(x - 2), float(y - 2)) * spread, half_size, radius, power), -limit, limit);
  return sum;
}

vec3 backdrop(vec2 position) {
  vec2 uv = clamp(position / max(zwwm.output_size, vec2(1.0)), vec2(0.0), vec2(1.0));
  return zwwm_blurred_backdrop(uv).rgb;
}

void main() {
  bool fullscreen = (zwwm.state & ZWWM_STATE_FULLSCREEN) != 0u;
  float scale = !fullscreen && config.radius > 0 ? zwwm.clip_radius / float(config.radius) : 1.0;
  vec4 client = vec4(zwwm.color.rgb * zwwm.color.a, zwwm.color.a);
  if ((zwwm.flags & ZWWM_HAS_TEXTURE) != 0u) client *= zwwm_window(zwwm_texture_rect_uv());
  if ((zwwm.state & ZWWM_STATE_POPUP) != 0u) {
    zwwm_out = client * zwwm.opacity;
    return;
  }
  // Subsurfaces (only the root has a texture rect) skip the glass but keep the window's rounded clip.
  if ((zwwm.flags & ZWWM_HAS_TEXTURE_RECT) == 0u) {
    float clip_edge = shape(zwwm_position - zwwm.clip_rect.xy - zwwm.clip_rect.zw * 0.5, max(zwwm.clip_rect.zw, vec2(1.0)) * 0.5,
                         zwwm.clip_radius, clamp(float(config.rounding_power), 1.0, 16.0));
    zwwm_out = client * zwwm.opacity * clamp(0.5 - clip_edge, 0.0, 1.0);
    return;
  }

  vec2 half_size = max(zwwm.clip_rect.zw, vec2(1.0)) * 0.5;
  vec2 point = zwwm_position - zwwm.clip_rect.xy - half_size;
  float corner = fullscreen ? 0.0 : zwwm.clip_radius;
  float power = clamp(float(config.rounding_power), 1.0, 16.0);
  float edge = shape(point, half_size, corner, power);
  float depth = max(-edge, 0.0);

  float rim = clamp(config.rim_width * scale, 1.0, max(min(half_size.x, half_size.y), 1.0));
  vec3 color = backdrop(zwwm_position);
  if (depth < rim) {
    // Quarter-circle lens: flat inside the rim, steepest at the edge.
    float x = 1.0 - depth / rim;
    float lens = 1.0 - sqrt(max(1.0 - x * x, 0.0));
    float spread = rim * 0.2;
    float limit = rim * 1.5;
    vec2 gradient = vec2(soft_depth(point + vec2(1.5, 0.0), half_size, corner, power, spread, limit) -
                             soft_depth(point - vec2(1.5, 0.0), half_size, corner, power, spread, limit),
                         soft_depth(point + vec2(0.0, 1.5), half_size, corner, power, spread, limit) -
                             soft_depth(point - vec2(0.0, 1.5), half_size, corner, power, spread, limit)) / 3.0;
    float strength = length(gradient);
    vec2 inward = gradient / max(strength, 0.0001);
    float coherence = smoothstep(0.15, 0.85, strength);
    vec2 bend = inward * lens * coherence * min(config.refraction * scale, rim);
    vec2 fringe = inward * lens * coherence * float(config.chromatic_centi_px) / 100.0 * scale;
    color = vec3(backdrop(zwwm_position + bend + fringe).r,
                 backdrop(zwwm_position + bend).g,
                 backdrop(zwwm_position + bend - fringe).b);
  }
  color *= float(config.tint_per_mille) / 1000.0;

  // client_opacity mirrors the window rule so animation fades stay separate.
  float rule_opacity = clamp(float(config.client_opacity) / 100.0, 0.0, 1.0);
  float animation_opacity = rule_opacity > 0.0 ? clamp(zwwm.opacity / rule_opacity, 0.0, 1.0) : 0.0;
  vec4 result = client * rule_opacity + vec4(color, 1.0) * (1.0 - client.a * rule_opacity);
  zwwm_out = result * clamp(0.5 - edge, 0.0, 1.0) * animation_opacity;
}
