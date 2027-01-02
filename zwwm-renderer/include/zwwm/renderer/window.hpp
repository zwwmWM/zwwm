#pragma once

#include "zwwm/renderer/color.hpp"
#include "zwwm/renderer/frame.hpp"
#include "zwwm/renderer/geometry.hpp"
#include "zwwm/renderer/vulkan.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace zwwm::renderer {

// The output a frame is built for.
struct ZwwmOutput {
  // Logical position and physical pixels per logical pixel.
  Point origin = {};
  double scale = 1.0;
  bool ten_bit = false;
  bool hdr = false;
  // In cd/m², used on HDR outputs.
  double sdr_white = kReferenceWhite;
  double maximum_luminance = kReferenceWhite;
};

// One client buffer, placed in logical pixels relative to the root surface of its tree.
struct ZwwmSurface {
  NodeId id = 0;
  TextureRef texture = {};
  Point position = {};
  Size size = {};
  // Normalized crop: left, top, right, bottom.
  std::array<float, 4> source_uv{0.0F, 0.0F, 1.0F, 1.0F};
  bool opaque = false;
  // May reach outside its window, so it is not clipped to it and not part of its texture.
  bool popup = false;
  // Empty for content already in the output's space.
  std::optional<ImageDescription> color = {};
  // Change it whenever the same texture gets new content.
  std::uint64_t serial = 0;

  bool operator==(const ZwwmSurface&) const = default;
};

struct ZwwmBlur {
  float radius = 0.0F;
  std::uint32_t passes = 3;
  float brightness = 1.0F;
  float contrast = 1.0F;
  float saturation = 1.0F;
  float noise = 0.0F;
};

// A root surface with its subsurfaces and popups. All textures belong to one renderer.
class ZwwmSurfaceTree {
 public:
  explicit ZwwmSurfaceTree(NodeId root) : root_(root) {}
  ZwwmSurfaceTree(ZwwmSurfaceTree&&) = default;
  ZwwmSurfaceTree& operator=(ZwwmSurfaceTree&&) = default;

  [[nodiscard]] NodeId id() const { return root_; }
  // Null until the root surface has a size.
  [[nodiscard]] const ZwwmSurface* root() const;
  [[nodiscard]] const std::vector<ZwwmSurface>& surfaces() const { return surfaces_; }
  // The whole tree, bottom to top.
  void set_surfaces(std::vector<ZwwmSurface> surfaces);

  // The client's pixels, with the root at the origin: no popups, decorations or colour conversion.
  [[nodiscard]] FramePlan contents(double scale = 1.0) const;
  // The tree as one surface, cut to its root: the client's own buffer if that is all there is,
  // else a composed copy kept until a surface changes.
  [[nodiscard]] std::optional<ZwwmSurface> texture(VulkanRenderer& renderer, const ZwwmOutput& output);

 private:
  [[nodiscard]] bool compose(VulkanRenderer& renderer, const ZwwmOutput& output, const ZwwmSurface& base, bool opaque);

  NodeId root_ = 0;
  std::vector<ZwwmSurface> surfaces_;
  TextureRef composed_;
  ZwwmOutput composed_for_;
  bool stale_ = true;
};

// Empty shader names use the configured defaults.
struct ZwwmStyle {
  std::string window_shader = {}, border_shader = {}, shadow_shader = {};
  float corner_radius = 0.0F;
  float border_width = 0.0F;
  // Zero draws no shadow.
  float shadow_size = 0.0F;
  Point shadow_offset = {};
  ZwwmBlur blur = {};
};

// A zoomed canvas: a window's tile sits at `world`, seen through this offset and scale.
struct ZwwmCamera {
  double scale = 1.0;
  double offset_x = 0.0, offset_y = 0.0;
  std::int64_t world_x = 0, world_y = 0;
};

// Where a window goes this frame, in logical pixels.
struct ZwwmPlacement {
  // At rest: the window with its border, and the client area inside it.
  Rect frame = {}, content = {};
  // Where `frame` appears now, during an animation.
  std::optional<FloatRect> shown = {};
  float opacity = 1.0F;
  // Tiled windows never overlap: they share one backdrop, and their shadows go below them all.
  bool tiled = false;
  // Places the window by the camera's exact scale instead of whole pixels.
  std::optional<ZwwmCamera> camera = {};
  // Leaves out content that is entirely outside.
  std::optional<Rect> area = {};

  // Where `frame` and `content` appear now, on whole pixels.
  [[nodiscard]] Rect bounds() const;
  [[nodiscard]] Rect shown_content() const;
  // How much borders, corners and shadows shrink with the window.
  [[nodiscard]] float scale() const;
};

struct ZwwmWindow : ZwwmSurfaceTree {
  using ZwwmSurfaceTree::ZwwmSurfaceTree;

  // Visible part of the root surface, without client-side shadows; empty means all of it.
  Rect geometry;
  bool focused = false;
  bool fullscreen = false;
  // Fades content and shadow; the border follows only the placement's opacity.
  float opacity = 1.0F;
  ZwwmStyle style;

  // Adds every surface, bottom to top. The root surface brings the shadow and border.
  void draw(const ZwwmOutput& output, const ZwwmPlacement& placement, FramePlan& frame) const;
  // One surface, for callers with their own stacking order. `visible` comes from visible_part().
  void draw_surface(const ZwwmSurface& surface, const Rect& visible, const ZwwmOutput& output,
                    const ZwwmPlacement& placement, FramePlan& frame) const;
};

// Anything that is not a window: bars, launchers, wallpapers, lock screens.
struct ZwwmLayer : ZwwmSurfaceTree {
  using ZwwmSurfaceTree::ZwwmSurfaceTree;

  Point position;
  float opacity = 1.0F;
  ZwwmBlur blur;
  // Blurs only behind pixels with more alpha than the threshold.
  bool mask_blur = false;
  float blur_alpha_threshold = 0.0F;

  void draw(const ZwwmOutput& output, FramePlan& frame) const;
  void draw_surface(const ZwwmSurface& surface, const ZwwmOutput& output, FramePlan& frame) const;
};

// The part of `geometry` inside a surface of this size, or all of the surface if nothing is.
[[nodiscard]] Rect visible_part(const Rect& geometry, Size size);
[[nodiscard]] bool touches(const DrawCall& draw, const Rect& area);

}  // namespace zwwm::renderer
