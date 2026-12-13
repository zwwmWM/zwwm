// zwwm shader ABI; include it directly after `#version 450`.
// Pixels and gl_FragCoord have a top-left origin; screen textures are top-down.
#ifndef ZWWM_GLSL
#define ZWWM_GLSL

#extension GL_EXT_nonuniform_qualifier : require

// ZwwmDraw.flags
const uint ZWWM_HAS_TEXTURE = 1u;
const uint ZWWM_HAS_TEXTURE_RECT = 2u;
const uint ZWWM_BACKGROUND_ONLY = 4u;
const uint ZWWM_HAS_CLIP = 8u;
const uint ZWWM_STRICT_CLIP = 16u;
const uint ZWWM_COLOR_TRANSFORM = 32u;

// ZwwmDraw.state
const uint ZWWM_STATE_FOCUSED = 1u;
const uint ZWWM_STATE_FULLSCREEN = 2u;
const uint ZWWM_STATE_POPUP = 4u;

layout(set = 0, binding = 0, std140) uniform ZwwmDraw {
  vec4 draw_rect;      // this quad in output pixels: x, y, width, height
  vec4 toplevel_rect;  // root surface rectangle shared by a window's draws
  vec4 texture_rect;   // destination of the client buffer
  vec4 clip_rect;      // effective clip (draw_rect when unclipped)
  vec4 source_uv;      // client buffer source: left, top, right, bottom
  vec4 color;          // straight-alpha draw color
  vec4 input_to_clip_0;
  vec4 input_to_clip_1;
  vec4 glass_tint;
  vec2 output_size;    // render target size in pixels
  float opacity;
  float time;          // monotonic seconds, wrapping after 1000 seconds
  float corner_radius; // already scaled for animation and canvas zoom
  float border_width;
  float clip_radius;
  float texture_corner_radius;
  float mask_threshold;
  uint flags;
  int texture_transform;  // 0 normal, 1 90deg, 2 180deg, 3 270deg
  uint state;
  int window_texture;     // indices into zwwm_textures; 0 is opaque black
  int backdrop_texture;   // sharp scene below this draw
  int blurred_backdrop_texture;
  int background_texture; // configured wallpaper
  float glass_refraction;
  float glass_dispersion;
  float glass_frost;
  float glass_ior;
  float glass_thickness;
  float glass_roughness;
  vec2 texel_size;
  float sample_offset;
  float brightness;
  float contrast;
  float saturation;
  float noise;
  float reserved;
  vec4 target_rect;         // output pixels covered by pass targets
  ivec4 target_textures[2]; // pass target slots 0..7, as zwwm_textures indices
  vec4 color_matrix[3];
  vec4 color_input;
  vec4 color_output;
  vec4 color_view[16];
} zwwm;

layout(set = 0, binding = 1) uniform sampler2D zwwm_textures[];

vec4 zwwm_sample(int index, vec2 uv) { return textureLod(zwwm_textures[max(index, 0)], uv, 0.0); }

vec3 zwwm_srgb_decode(vec3 value) {
  vec3 magnitude = abs(value);
  return sign(value) * mix(pow((magnitude + 0.055) / 1.055, vec3(2.4)), magnitude / 12.92,
                           lessThanEqual(magnitude, vec3(0.04045)));
}
vec3 zwwm_srgb_encode(vec3 value) {
  vec3 magnitude = abs(value);
  return sign(value) * mix(1.055 * pow(magnitude, vec3(1.0 / 2.4)) - 0.055, magnitude * 12.92,
                           lessThanEqual(magnitude, vec3(0.0031308)));
}
vec3 zwwm_pq_decode(vec3 value) {
  vec3 power = pow(clamp(value, 0.0, 1.0), vec3(1.0 / 78.84375));
  return pow(max(power - 0.8359375, 0.0) / (18.8515625 - 18.6875 * power), vec3(1.0 / 0.1593017578125));
}
vec3 zwwm_pq_encode(vec3 value) {
  vec3 power = pow(clamp(value, 0.0, 1.0), vec3(0.1593017578125));
  return pow((0.8359375 + 18.8515625 * power) / (1.0 + 18.6875 * power), vec3(78.84375));
}
vec3 zwwm_hlg_decode(vec3 value) {
  vec3 signal = clamp(value, 0.0, 1.0);
  vec3 scene = mix((exp((signal - 0.55991073) / 0.17883277) + 0.28466892) / 12.0, signal * signal / 3.0,
                   lessThanEqual(signal, vec3(0.5)));
  float luminance = dot(scene, vec3(0.2627, 0.6780, 0.0593));
  return 0.1 * scene * pow(max(luminance, 1e-6), 0.2);
}
vec3 zwwm_acescc_decode(vec3 value) {
  vec3 linear = exp2(value * 17.52 - 9.72);
  linear = mix(linear, (linear - exp2(-16.0)) * 2.0, lessThan(value, vec3((9.72 - 15.0) / 17.52)));
  return mix(linear, vec3(65504.0), greaterThanEqual(value, vec3((log2(65504.0) + 9.72) / 17.52)));
}
vec3 zwwm_acescc_encode(vec3 value) {
  vec3 encoded = (log2(max(value, exp2(-15.0))) + 9.72) / 17.52;
  encoded = mix(encoded, (log2(exp2(-16.0) + max(value, 0.0) * 0.5) + 9.72) / 17.52, lessThan(value, vec3(exp2(-15.0))));
  return encoded;
}
vec3 zwwm_acescct_decode(vec3 value) {
  return mix(exp2(value * 17.52 - 9.72), (value - 0.0729055341958355) / 10.5402377416545,
             lessThanEqual(value, vec3(0.155251141552511)));
}
vec3 zwwm_acescct_encode(vec3 value) {
  return mix((log2(max(value, 0.0078125)) + 9.72) / 17.52, 10.5402377416545 * value + 0.0729055341958355,
             lessThanEqual(value, vec3(0.0078125)));
}
vec3 zwwm_color_decode(vec3 value, uint function, float exponent) {
  if (function == 1u) return zwwm_srgb_decode(value);
  if (function == 2u) return sign(value) * pow(abs(value), vec3(exponent));
  if (function == 3u) return zwwm_pq_decode(value);
  if (function == 4u) return zwwm_hlg_decode(value);
  if (function == 5u) return zwwm_acescc_decode(value);
  if (function == 6u) return zwwm_acescct_decode(value);
  return value;
}
vec3 zwwm_color_encode(vec3 value, uint function, float exponent) {
  if (function == 1u) return zwwm_srgb_encode(value);
  if (function == 2u) return sign(value) * pow(abs(value), vec3(1.0 / max(exponent, 1e-3)));
  if (function == 3u) return zwwm_pq_encode(value);
  if (function == 5u) return zwwm_acescc_encode(value);
  if (function == 6u) return zwwm_acescct_encode(value);
  return value;
}

float zwwm_view_constant(int index) { return zwwm.color_view[index / 4][index % 4]; }
vec3 zwwm_view_rows(int first, vec3 value) {
  return vec3(dot(zwwm.color_view[first].xyz, value), dot(zwwm.color_view[first + 1].xyz, value),
              dot(zwwm.color_view[first + 2].xyz, value));
}
float zwwm_view_table(int row, int column) {
  uvec4 bytes = uvec4(round(texelFetch(zwwm_textures[max(int(zwwm.color_view[0].y), 0)], ivec2(column, row), 0) * 255.0));
  return uintBitsToFloat(bytes.b | (bytes.g << 8u) | (bytes.r << 16u) | (bytes.a << 24u));
}
float zwwm_log10(float value) { return log2(value) * 0.30102999566398120; }

const float ZWWM_ACES_SCENE[12] = float[12](-4.0, -4.0, -3.1573765773, -0.4852499958, 1.8477324706, 1.8477324706,
                                            -0.7185482425, 2.0810307172, 3.6681241237, 4.0, 4.0, 4.0);
const float ZWWM_ACES_CINEMA[20] = float[20](-1.6989700043, -1.6989700043, -1.4779, -1.2291, -0.8648, -0.448, 0.00518,
                                             0.4511080334, 0.9113744414, 0.9113744414, 0.5154386965, 0.8470437783,
                                             1.1358, 1.3802, 1.5197, 1.5985, 1.6467, 1.6746091357, 1.6878733390,
                                             1.6878733390);
float zwwm_aces_scene_tonescale(float value) {
  float x = zwwm_log10(max(value, 5.96046448e-08));
  if (x <= -5.260177430) return 1e-4;
  if (x >= 4.673812427) return 10000.0;
  bool low = x < -0.744727495;
  float scaled = 3.0 * clamp(low ? (x + 5.260177430) / 4.515449935 : (x + 0.744727495) / 5.418539922, 0.0, 1.0);
  int segment = min(int(scaled), 2);
  float t = scaled - float(segment);
  int first = (low ? 0 : 6) + segment;
  float c0 = ZWWM_ACES_SCENE[first], c1 = ZWWM_ACES_SCENE[first + 1], c2 = ZWWM_ACES_SCENE[first + 2];
  return pow(10.0, t * t * (0.5 * c0 - c1 + 0.5 * c2) + t * (c1 - c0) + 0.5 * (c0 + c1));
}
float zwwm_aces_cinema_tonescale(float value) {
  float x = zwwm_log10(max(value, 5.96046448e-08));
  if (x <= -2.540623619) return 0.02;
  if (x >= 3.002476810) return pow(10.0, 0.04 * (x - 3.002476810) + 1.681241237);
  bool low = x < 0.681241237;
  float scaled = 7.0 * clamp(low ? (x + 2.540623619) / 3.221864856 : (x - 0.681241237) / 2.321235573, 0.0, 1.0);
  int segment = min(int(scaled), 6);
  float t = scaled - float(segment);
  int first = (low ? 0 : 10) + segment;
  float c0 = ZWWM_ACES_CINEMA[first], c1 = ZWWM_ACES_CINEMA[first + 1], c2 = ZWWM_ACES_CINEMA[first + 2];
  return pow(10.0, t * t * (0.5 * c0 - c1 + 0.5 * c2) + t * (c1 - c0) + 0.5 * (c0 + c1));
}
float zwwm_aces_hue_window(float hue) {
  float position = (hue + 67.5) * 4.0 / 135.0;
  if (position <= 0.0 || position >= 4.0) return 0.0;
  int segment = int(position);
  float t = position - float(segment);
  float t2 = t * t, t3 = t2 * t;
  if (segment == 0) return 1.5 * t3 / 6.0;
  if (segment == 1) return 1.5 * (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0;
  if (segment == 2) return 1.5 * (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0;
  return 1.5 * (-t3 + 3.0 * t2 - 3.0 * t + 1.0) / 6.0;
}
vec3 zwwm_aces_1_3(vec3 aces) {
  float maximum = max(max(aces.r, aces.g), aces.b);
  float minimum = min(min(aces.r, aces.g), aces.b);
  float saturation = (max(maximum, 1e-10) - max(minimum, 1e-10)) / max(maximum, 1e-2);
  float chroma = sqrt(max(aces.b * (aces.b - aces.g) + aces.g * (aces.g - aces.r) + aces.r * (aces.r - aces.b), 0.0));
  float yc = (aces.r + aces.g + aces.b + 1.75 * chroma) / 3.0;
  float x = (saturation - 0.4) / 0.2;
  float t = max(1.0 - abs(0.5 * x), 0.0);
  float gain = 0.05 * 0.5 * (1.0 + sign(x) * (1.0 - t * t));
  float glow = yc <= 0.08 * 2.0 / 3.0 ? gain : yc >= 0.16 ? 0.0 : gain * (0.08 / yc - 0.5);
  aces *= 1.0 + glow;
  float hue = 0.0;
  if (!(aces.r == aces.g && aces.g == aces.b))
    hue = degrees(atan(sqrt(3.0) * (aces.g - aces.b), 2.0 * aces.r - aces.g - aces.b));
  aces.r += zwwm_aces_hue_window(hue) * saturation * (0.03 - aces.r) * (1.0 - 0.82);
  vec3 rgb = clamp(zwwm_view_rows(4, max(aces, 0.0)), 0.0, 65504.0);
  vec3 weights = zwwm.color_view[8].xyz;
  rgb = mix(vec3(dot(weights, rgb)), rgb, 0.96);
  rgb = vec3(zwwm_aces_cinema_tonescale(zwwm_aces_scene_tonescale(rgb.r)),
             zwwm_aces_cinema_tonescale(zwwm_aces_scene_tonescale(rgb.g)),
             zwwm_aces_cinema_tonescale(zwwm_aces_scene_tonescale(rgb.b)));
  rgb = (rgb - 0.02) / (48.0 - 0.02);
  vec3 xyz = zwwm_view_rows(7, rgb);
  xyz = xyz.y > 0.0 ? xyz * pow(xyz.y, 0.9811 - 1.0) : vec3(0.0);
  rgb = zwwm_view_rows(10, xyz);
  rgb = mix(vec3(dot(weights, rgb)), rgb, 0.93);
  return clamp(zwwm_view_rows(13, rgb), 0.0, 1.0);
}

float zwwm_aces_compress(float value) {
  float response = pow(abs(value), 0.42);
  return sign(value) * response / (27.13 + response);
}
float zwwm_aces_expand(float value) {
  float limited = min(abs(value), 0.99);
  return sign(value) * pow(27.13 * limited / (1.0 - limited), 1.0 / 0.42);
}
float zwwm_aces_toe(float x, float limit, float k1_in, float k2_in) {
  if (x > limit) return x;
  float k2 = max(k2_in, 0.001);
  float k1 = sqrt(k1_in * k1_in + k2 * k2);
  float k3 = (limit + k1) / (limit + k2);
  float minus_b = k3 * x - k1;
  return 0.5 * (minus_b + sqrt(minus_b * minus_b + 4.0 * k2 * k3 * x));
}
float zwwm_aces_focus_gain(float j, float threshold, float limit_j, float distance) {
  float gain = limit_j * distance;
  if (j <= threshold) return gain;
  float adjustment = zwwm_log10((limit_j - threshold) / max(0.0001, limit_j - j));
  return gain * (adjustment * adjustment + 1.0);
}
float zwwm_aces_axis(float j, float m, float focus_j, float limit_j, float gain) {
  float scaled = m / gain;
  float a = scaled / focus_j;
  if (j < focus_j) {
    float b = 1.0 - scaled;
    return 2.0 * j / (b + sqrt(b * b + 4.0 * a * j));
  }
  float b = -(1.0 + scaled + limit_j * a);
  float c = limit_j * scaled + j;
  return -2.0 * c / (b - sqrt(b * b - 4.0 * a * c));
}
float zwwm_aces_slope(float intersect, float focus_j, float limit_j, float gain) {
  return (intersect < focus_j ? intersect : limit_j - intersect) * (intersect - focus_j) / (focus_j * gain);
}
float zwwm_aces_hull(float intersect, float slope, float gamma_inverse, float j_max, float m_max, float reference) {
  return reference * pow(max(intersect / reference, 0.0), gamma_inverse) * m_max / (j_max - slope * m_max);
}
vec3 zwwm_aces_2_0(vec3 rgb) {
  rgb = clamp(rgb, 0.0, zwwm_view_constant(39));
  vec3 cone = zwwm_view_rows(4, rgb);
  vec3 aab = zwwm_view_rows(7, vec3(zwwm_aces_compress(cone.r), zwwm_aces_compress(cone.g), zwwm_aces_compress(cone.b)));
  if (aab.x <= 0.0) return vec3(0.0);
  float cz = zwwm_view_constant(23);
  float luminance_factor = zwwm_view_constant(19);
  float white = zwwm_view_constant(27);
  float limit_j = zwwm_view_constant(59);
  float j = 100.0 * pow(aab.x, cz);
  float m = length(aab.yz);
  float hue = degrees(atan(aab.z, aab.y));
  if (hue < 0.0) hue += 360.0;
  if (hue >= 360.0) hue -= 360.0;
  int base = min(int(hue), 359);
  float reach = mix(zwwm_view_table(4, base + 1), zwwm_view_table(4, base + 2), hue - float(base));
  float c1 = cos(radians(hue)), s1 = sin(radians(hue));
  float norm = (11.34072 * c1 + 16.46899 * (2.0 * c1 * c1 - 1.0) + 7.88380 * (4.0 * c1 * c1 * c1 - 3.0 * c1) +
                14.66441 * s1 - 6.37224 * (2.0 * c1 * s1) + 9.19364 * (3.0 * s1 - 4.0 * s1 * s1 * s1) + 77.12896) *
               zwwm_view_constant(55);
  float luminance = zwwm_aces_expand(white * aab.x) / luminance_factor;
  float f = zwwm_view_constant(35) * pow(luminance / (luminance + zwwm_view_constant(31)), 1.15);
  float tone_luminance = max(0.0, f * f / (f + 0.04)) * 100.0;
  float tone_j = 100.0 * pow(zwwm_aces_compress(tone_luminance * luminance_factor) / white, cz);
  float gamma_inverse = 1.0 / cz;
  if (m != 0.0) {
    float nj = tone_j / limit_j;
    float snj = max(0.0, 1.0 - nj);
    float limit = pow(nj, gamma_inverse) * reach / norm;
    m = m * pow(tone_j / j, gamma_inverse) / norm;
    m = limit - zwwm_aces_toe(limit - m, limit - 0.001, snj * zwwm_view_constant(43),
                              sqrt(nj * nj + zwwm_view_constant(47)));
    m = zwwm_aces_toe(m, limit, nj * zwwm_view_constant(51), snj) * norm;
  }
  j = tone_j;
  if (j <= 0.0) {
    j = 0.0;
    m = 0.0;
  } else if (m <= 0.0 || j > limit_j) {
    m = 0.0;
  } else {
    int index = 1 + int(hue);
    int low = max(0, index + int(zwwm_view_constant(11)));
    int high = min(361, index + int(zwwm_view_constant(15)));
    for (int step = 0; step < 16 && low + 1 < high; ++step) {
      if (hue > zwwm_view_table(0, index)) low = index;
      else high = index;
      index = (low + high) / 2;
    }
    high = max(1, high);
    float lower_hue = zwwm_view_table(0, high - 1);
    float t = (hue - lower_hue) / (zwwm_view_table(0, high) - lower_hue);
    float cusp_j = mix(zwwm_view_table(1, high - 1), zwwm_view_table(1, high), t);
    float cusp_m = mix(zwwm_view_table(2, high - 1), zwwm_view_table(2, high), t);
    float upper_inverse = mix(zwwm_view_table(3, high - 1), zwwm_view_table(3, high), t);
    float focus_j = mix(cusp_j, zwwm_view_constant(63), min(1.0, 1.3 - cusp_j / limit_j));
    float threshold = mix(cusp_j, limit_j, 0.3);
    float gain = zwwm_aces_focus_gain(j, threshold, limit_j, zwwm_view_constant(3));
    float intersect = zwwm_aces_axis(j, m, focus_j, limit_j, gain);
    float slope = zwwm_aces_slope(intersect, focus_j, limit_j, gain);
    float cusp_intersect = zwwm_aces_axis(cusp_j, cusp_m, focus_j, limit_j, gain);
    float lower = zwwm_aces_hull(intersect, slope, zwwm_view_constant(7), cusp_j, cusp_m, cusp_intersect);
    float upper = zwwm_aces_hull(limit_j - intersect, -slope, upper_inverse, limit_j - cusp_j, cusp_m,
                                 limit_j - cusp_intersect);
    float width = 0.12 * cusp_m;
    float h = max(width - abs(lower - upper), 0.0) / width;
    float boundary = min(lower, upper) - h * h * h * width / 6.0;
    if (boundary <= 0.0) {
      m = 0.0;
    } else {
      float reach_boundary = zwwm_aces_hull(intersect, slope, gamma_inverse, limit_j, reach, limit_j);
      float proportion = max(boundary / reach_boundary, 0.75);
      float start = proportion * boundary;
      if (m > start && proportion < 1.0) {
        float reach_offset = reach_boundary - start;
        float scale = reach_offset / (reach_offset / (boundary - start) - 1.0);
        float normalized = (m - start) / scale;
        m = start + scale * normalized / (1.0 + normalized);
      }
      j = intersect + m * slope;
    }
  }
  aab = vec3(pow(j / 100.0, gamma_inverse), m * c1, m * s1);
  cone = zwwm_view_rows(10, aab);
  rgb = zwwm_view_rows(13, vec3(zwwm_aces_expand(cone.r), zwwm_aces_expand(cone.g), zwwm_aces_expand(cone.b)));
  return clamp(rgb, 0.0, zwwm_view_constant(2));
}
vec3 zwwm_color_view(vec3 value) {
  uint view = uint(zwwm.color_view[0].x);
  if (view == 0u) return value;
  vec3 converted = zwwm_view_rows(1, value);
  if (view == 1u) return zwwm_aces_1_3(converted);
  if (int(zwwm.color_view[0].y) <= 0) return value;
  return zwwm_aces_2_0(converted);
}
vec3 zwwm_tone_map(vec3 value, float peak) {
  float maximum = max(max(value.r, value.g), value.b);
  float knee = 0.75 * peak;
  if (peak <= 0.0 || maximum <= knee) return value;
  float range = peak - knee;
  return value * ((knee + range * (1.0 - exp(-(maximum - knee) / range))) / maximum);
}
vec4 zwwm_color_transform(vec4 color) {
  if ((zwwm.flags & ZWWM_COLOR_TRANSFORM) == 0u) return color;
  vec3 value = color.a > 0.0 ? color.rgb / color.a : vec3(0.0);
  value = zwwm_color_decode(value, uint(zwwm.color_input.x), zwwm.color_input.y);
  value = zwwm_color_view(value);
  value = vec3(dot(zwwm.color_matrix[0].xyz, value), dot(zwwm.color_matrix[1].xyz, value),
               dot(zwwm.color_matrix[2].xyz, value));
  value = zwwm_tone_map(value * zwwm.color_input.z, zwwm.color_input.w);
  value = zwwm_color_encode(value, uint(zwwm.color_output.x), zwwm.color_output.y);
  return vec4(value * color.a, color.a);
}

vec4 zwwm_window(vec2 uv) { return zwwm_color_transform(zwwm_sample(zwwm.window_texture, uv)); }
vec4 zwwm_backdrop(vec2 uv) { return zwwm_sample(zwwm.backdrop_texture, uv); }
vec4 zwwm_blurred_backdrop(vec2 uv) { return zwwm_sample(zwwm.blurred_backdrop_texture, uv); }
vec4 zwwm_background(vec2 uv) { return zwwm_sample(zwwm.background_texture, uv); }
ivec2 zwwm_background_size() { return textureSize(zwwm_textures[max(zwwm.background_texture, 0)], 0); }
int zwwm_target_index(int slot) { return zwwm.target_textures[clamp(slot, 0, 7) / 4][clamp(slot, 0, 7) % 4]; }
vec4 zwwm_target(int slot, vec2 uv) { return zwwm_sample(zwwm_target_index(slot), uv); }
ivec2 zwwm_target_size(int slot) { return textureSize(zwwm_textures[max(zwwm_target_index(slot), 0)], 0); }

vec2 zwwm_transform(vec2 position) {
  if (zwwm.texture_transform == 1) return vec2(position.y, 1.0 - position.x);
  if (zwwm.texture_transform == 2) return vec2(1.0) - position;
  if (zwwm.texture_transform == 3) return vec2(1.0 - position.y, position.x);
  return position;
}

float zwwm_rounded_rect_distance(vec2 point, vec2 size, float radius) {
  float r = clamp(radius, 0.0, 0.5 * min(size.x, size.y));
  vec2 half_size = size * 0.5;
  vec2 corner = abs(point - half_size) - half_size + vec2(r);
  return length(max(corner, vec2(0.0))) + min(max(corner.x, corner.y), 0.0) - r;
}

#ifdef ZWWM_COMPUTE_STAGE
// Compute passes (.comp) write their pass target directly, one invocation per pixel.
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 2, binding = 0, rgba16f) uniform writeonly image2D zwwm_output;

bool zwwm_pass_inside() { return all(lessThan(gl_GlobalInvocationID.xy, uvec2(imageSize(zwwm_output)))); }
// Pixel center in the target, the same as a fragment pass's zwwm_local and zwwm_position.
vec2 zwwm_pass_pixel() { return vec2(gl_GlobalInvocationID.xy) + 0.5; }
void zwwm_store(vec4 value) { imageStore(zwwm_output, ivec2(gl_GlobalInvocationID.xy), value); }
#endif

#ifdef ZWWM_FRAGMENT_STAGE
layout(location = 0) in vec2 zwwm_uv;        // client texture coordinates
layout(location = 1) in vec2 zwwm_local;     // pixels within zwwm.draw_rect
layout(location = 2) in vec2 zwwm_position;  // output pixels
layout(location = 0) out vec4 zwwm_out;      // premultiplied alpha

vec2 zwwm_screen_uv() { return gl_FragCoord.xy / max(zwwm.output_size, vec2(1.0)); }

// Keeps undersized client buffers from stretching over decorations.
vec2 zwwm_texture_rect_uv_at(vec2 output_position) {
  vec2 position = clamp((output_position - zwwm.texture_rect.xy) / max(zwwm.texture_rect.zw, vec2(1.0)),
                        vec2(0.0), vec2(1.0));
  vec2 uv = mix(zwwm.source_uv.xy, zwwm.source_uv.zw, zwwm_transform(position));
  // Half a texel inside, so filtering skips pixels outside the window geometry.
  vec2 half_texel = 0.5 / vec2(max(textureSize(zwwm_textures[max(zwwm.window_texture, 0)], 0), ivec2(1)));
  vec2 low = min(zwwm.source_uv.xy, zwwm.source_uv.zw) + half_texel;
  vec2 high = max(zwwm.source_uv.xy, zwwm.source_uv.zw) - half_texel;
  return clamp(uv, min(low, high), max(low, high));
}
vec2 zwwm_texture_rect_uv() { return zwwm_texture_rect_uv_at(zwwm_position); }

float zwwm_coverage(float distance) {
  float smoothing = max(fwidth(distance), 0.0001);
  return 1.0 - smoothstep(-0.5 * smoothing, 0.5 * smoothing, distance);
}
#endif

#endif
