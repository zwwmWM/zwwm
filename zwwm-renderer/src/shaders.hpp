#pragma once

// clang 21 still flags C++26 #embed as an extension.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

namespace zwwm::renderer::shader {

inline constexpr char zwwm_library[] = {
#embed "../shaders/zwwm.glsl"
  , 0};
inline constexpr char glass_physics[] = {
#embed "../shaders/glass_physics.glsl"
  , 0};
inline constexpr char surface_vertex[] = {
#embed "../shaders/surface.vert"
  , 0};
inline constexpr char surface_fragment[] = {
#embed "../shaders/surface.frag"
  , 0};
inline constexpr char glass_fragment[] = {
#embed "../shaders/glass.frag"
  , 0};
inline constexpr char kawase_fragment[] = {
#embed "../shaders/kawase.frag"
  , 0};

}  // namespace zwwm::renderer::shader

#pragma clang diagnostic pop
