#include "zwwm/runtime_backend.hpp"
#include "backend/hdr.hpp"
#include "backend/scene.hpp"
#include "zwwm/compositor_server.hpp"
#include "zwwm/runtime_config.hpp"
#include "zwwm/animation.hpp"
#include "zwwm/output_capture.hpp"
#include "zwwm/unique_fd.hpp"
#include "zwwm/renderer/vulkan.hpp"

#include <zwwm-vlk/device.hpp>
#include <zwwm-vlk/image.hpp>

#include <zwayland/server/display.hpp>
#include <wayland-zwayland-server.hpp>
#include <X11/Xcursor/Xcursor.h>

extern "C" {
#include <gbm.h>
#include <libinput.h>
#include <libseat.h>
#include <libudev.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <chrono>
#include <fcntl.h>
#include <sys/mman.h>
#include <filesystem>
#include <functional>
#include <limits>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <unordered_map>
#include <unistd.h>
#include <vector>

namespace protocol = zwayland::generated;

namespace zwwm {
namespace {

constexpr std::array<float, 4> kBackgroundClear{0.125F, 0.141F, 0.169F, 1.0F};

std::uint64_t monotonic_ms() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

using backend_scene::animated_content;
using backend_scene::animated_decoration_scale;
using backend_scene::assigned_tile;
using backend_scene::source_uv;
using backend_scene::window_geometry;

// ZWWM_DRM_DEVICES is a colon-separated allow-list of cards; symlinks such as /dev/dri/by-path/* resolve.
bool drm_device_allowed(const char* path) {
  const char* list = std::getenv("ZWWM_DRM_DEVICES");
  if (list == nullptr || *list == '\0') return true;
  std::error_code error;
  const auto target = std::filesystem::weakly_canonical(path, error);
  for (const auto entry : std::views::split(std::string_view(list), ':')) {
    const std::string allowed(entry.begin(), entry.end());
    if (allowed.empty()) continue;
    if (allowed == path) return true;
    const auto resolved = std::filesystem::weakly_canonical(allowed, error);
    if (!error && resolved == target) return true;
  }
  return false;
}

bool is_drm_card(const char* path) {
  if (path == nullptr) {
    return false;
  }
  const std::string_view node(path);
  const std::size_t slash = node.rfind('/');
  const std::string_view name = node.substr(slash == std::string_view::npos ? 0 : slash + 1);
  return name.starts_with("card") && name.size() > 4 &&
         std::all_of(name.begin() + 4, name.end(), [](char character) { return character >= '0' && character <= '9'; });
}

std::string read_sysfs(const char* path) {
  std::string text;
  if (FILE* file = std::fopen(path, "r"); file != nullptr) {
    char line[64] = {};
    if (std::fgets(line, sizeof(line), file) != nullptr) text = line;
    std::fclose(file);
  }
  while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
  return text;
}

bool nvidia_card(int fd) {
  drmVersion* version = drmGetVersion(fd);
  const bool nvidia = version != nullptr && version->name != nullptr && std::string_view(version->name) == "nvidia-drm";
  drmFreeVersion(version);
  return nvidia;
}

bool check_nvidia(const char* path) {
  const auto modeset = read_sysfs("/sys/module/nvidia_drm/parameters/modeset");
  if (modeset == "N" || modeset == "0") {
    std::fprintf(stderr, "zwwm: DRM %s: the NVIDIA driver runs without kernel modesetting; "
                         "add nvidia-drm.modeset=1 to the kernel command line and reboot\n", path);
    return false;
  }
  const auto version = read_sysfs("/sys/module/nvidia/version");
  int major_version = 0;
  (void)std::from_chars(version.data(), version.data() + version.size(), major_version);
  if (major_version != 0 && major_version < 555)
    std::fprintf(stderr, "zwwm: DRM %s: NVIDIA %s has no explicit sync, so GPU apps may flicker; "
                         "driver 555 or newer fixes this\n", path, version.c_str());
  return true;
}

struct KmsProperty {
  std::uint32_t id = 0;
  std::uint64_t value = 0;
  std::uint64_t minimum = 0, maximum = 0;
};

KmsProperty kms_property(int fd, std::uint32_t object, std::uint32_t type,
                         const char* name) {
  KmsProperty result;
  auto* properties = drmModeObjectGetProperties(fd, object, type);
  if (properties == nullptr) return result;
  for (std::uint32_t index = 0; index < properties->count_props; ++index) {
    auto* property = drmModeGetProperty(fd, properties->props[index]);
    if (property == nullptr) continue;
    if (std::strcmp(property->name, name) == 0) {
      result.id = property->prop_id;
      result.value = properties->prop_values[index];
      if ((property->flags & DRM_MODE_PROP_RANGE) != 0 && property->count_values >= 2) {
        result.minimum = property->values[0];
        result.maximum = property->values[1];
      }
    }
    drmModeFreeProperty(property);
    if (result.id != 0) break;
  }
  drmModeFreeObjectProperties(properties);
  return result;
}

std::uint64_t kms_enum_value(int fd, std::uint32_t property_id, const char* name, std::uint64_t fallback) {
  auto* property = drmModeGetProperty(fd, property_id);
  if (property == nullptr) return fallback;
  std::uint64_t result = fallback;
  if ((property->flags & DRM_MODE_PROP_ENUM) != 0)
    for (int index = 0; index < property->count_enums; ++index)
      if (std::strcmp(property->enums[index].name, name) == 0) { result = property->enums[index].value; break; }
  drmModeFreeProperty(property);
  return result;
}

std::vector<std::pair<std::string, std::uint64_t>> kms_enums(int fd, std::uint32_t property_id) {
  std::vector<std::pair<std::string, std::uint64_t>> result;
  auto* property = drmModeGetProperty(fd, property_id);
  if (property == nullptr) return result;
  if ((property->flags & DRM_MODE_PROP_ENUM) != 0)
    for (int index = 0; index < property->count_enums; ++index)
      result.emplace_back(property->enums[index].name, property->enums[index].value);
  drmModeFreeProperty(property);
  return result;
}

// KMS color values are S31.32 sign-magnitude fixed point.
std::uint64_t s31_32(double value) {
  const auto magnitude = static_cast<std::uint64_t>(std::min(std::abs(value), 1.0e6) * 4294967296.0 + 0.5);
  return value < 0.0 ? magnitude | (1ULL << 63U) : magnitude;
}

backend_hdr::DisplayColor read_display_color(int fd, std::uint32_t connector) {
  const auto edid = kms_property(fd, connector, DRM_MODE_OBJECT_CONNECTOR, "EDID");
  if (edid.id == 0 || edid.value == 0) return {};
  auto* blob = drmModeGetPropertyBlob(fd, static_cast<std::uint32_t>(edid.value));
  if (blob == nullptr) return {};
  const auto color = backend_hdr::parse_edid({static_cast<const std::uint8_t*>(blob->data), blob->length});
  drmModeFreePropertyBlob(blob);
  return color;
}

const libseat_seat_listener kSeatListener{
    .enable_seat = RuntimeBackend::enable_seat,
    .disable_seat = RuntimeBackend::disable_seat,
};

const libinput_interface kLibinputInterface{
    .open_restricted = RuntimeBackend::open_restricted,
    .close_restricted = RuntimeBackend::close_restricted,
};

std::uint32_t mode_refresh_millihz(const drmModeModeInfo& mode) {
  if (mode.htotal == 0 || mode.vtotal == 0) return 0;
  std::uint64_t refresh = static_cast<std::uint64_t>(mode.clock) * 1000000U / mode.htotal / mode.vtotal;
  if ((mode.flags & DRM_MODE_FLAG_INTERLACE) != 0) refresh *= 2;
  if ((mode.flags & DRM_MODE_FLAG_DBLSCAN) != 0) refresh /= 2;
  if (mode.vscan > 1) refresh /= mode.vscan;
  return static_cast<std::uint32_t>(refresh);
}

bool same_drm_mode(const drmModeModeInfo& left, const drmModeModeInfo& right) {
  return left.clock == right.clock && left.hdisplay == right.hdisplay &&
         left.hsync_start == right.hsync_start && left.hsync_end == right.hsync_end &&
         left.htotal == right.htotal && left.hskew == right.hskew &&
         left.vdisplay == right.vdisplay && left.vsync_start == right.vsync_start &&
         left.vsync_end == right.vsync_end && left.vtotal == right.vtotal &&
         left.vscan == right.vscan && left.flags == right.flags;
}

OutputId stable_output_id(std::string_view card, std::string_view connector) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const auto part : {card, connector}) for (const unsigned char byte : part) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  return OutputId{hash == 0 ? 1 : hash};
}

void transform_frame(renderer::FramePlan& frame, const OutputConfig& output, renderer::Size physical,
                     renderer::Point logical_origin = {}) {
  const auto scale = output.scale_per_mille / 1000.0F;
  for (auto& draw : frame.draws) {
    backend_scene::transform_geometry(draw, output, physical, logical_origin);
    draw.bounds.origin.x -= logical_origin.x;
    draw.bounds.origin.y -= logical_origin.y;
    if (draw.clip_bounds) {
      draw.clip_bounds->origin.x -= logical_origin.x;
      draw.clip_bounds->origin.y -= logical_origin.y;
    }
    if (draw.texture_bounds) {
      draw.texture_bounds->origin.x -= logical_origin.x;
      draw.texture_bounds->origin.y -= logical_origin.y;
    }
    const renderer::Rect output_clip{{0, 0}, output.logical_size(physical)};
    draw.clip_bounds = draw.clip_bounds ? draw.clip_bounds : std::optional<renderer::Rect>{output_clip};
    draw.bounds = output.physical_bounds(draw.bounds, physical);
    if (!draw.toplevel_bounds.empty()) {
      draw.toplevel_bounds.origin.x -= logical_origin.x;
      draw.toplevel_bounds.origin.y -= logical_origin.y;
      draw.toplevel_bounds = output.physical_bounds(draw.toplevel_bounds, physical);
    }
    if (draw.clip_bounds) draw.clip_bounds = output.physical_bounds(*draw.clip_bounds, physical);
    if (draw.texture_bounds) draw.texture_bounds = output.physical_bounds(*draw.texture_bounds, physical);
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

bool turn_off_connector(int fd, std::uint32_t connector, std::uint32_t crtc) {
  auto* request = drmModeAtomicAlloc();
  if (request == nullptr) return false;
  bool valid = true;
  const auto add = [&](std::uint32_t object, std::uint32_t type, const char* name, std::uint64_t value) {
    const auto property = kms_property(fd, object, type, name);
    if (property.id == 0 || drmModeAtomicAddProperty(request, object, property.id, value) < 0) valid = false;
  };
  if (auto* planes = drmModeGetPlaneResources(fd); planes != nullptr) {
    for (std::uint32_t index = 0; index < planes->count_planes; ++index) {
      const auto plane = planes->planes[index];
      if (kms_property(fd, plane, DRM_MODE_OBJECT_PLANE, "CRTC_ID").value != crtc) continue;
      add(plane, DRM_MODE_OBJECT_PLANE, "FB_ID", 0);
      add(plane, DRM_MODE_OBJECT_PLANE, "CRTC_ID", 0);
    }
    drmModeFreePlaneResources(planes);
  }
  add(connector, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", 0);
  add(crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", 0);
  add(crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID", 0);
  const bool success = valid && drmModeAtomicCommit(fd, request, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) == 0;
  drmModeAtomicFree(request);
  return success;
}

}  // namespace

struct RuntimeBackend::DrmOutput {
  struct ShmTexture {
    std::uint64_t id = 0;
    std::uint64_t root_id = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t buffer_width = 0;
    std::int32_t buffer_height = 0;
    float source_left = 0.0F, source_top = 0.0F, source_right = 1.0F, source_bottom = 1.0F;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t geometry_x = 0;
    std::int32_t geometry_y = 0;
    std::int32_t geometry_width = 0;
    std::int32_t geometry_height = 0;
    std::int32_t assigned_tile_x = 0, assigned_tile_y = 0, assigned_tile_width = 0, assigned_tile_height = 0;
    std::int32_t assigned_content_x = 0, assigned_content_y = 0, assigned_content_width = 0, assigned_content_height = 0;
    std::uint32_t format = 0;
    std::uint32_t stack_index = 0;
    std::uint64_t scene_order = 0;
    std::uint32_t scene_rank = 2;
    std::int32_t layer_priority = 0;
    std::uint64_t root_order = 0, tree_order = 0;
    float compositor_opacity = 1.0F;
    std::uint32_t background_blur_radius = 0;
    float background_blur_ignore_alpha = 0.0F;
    bool glass = false;
    bool layer_surface = false;
    bool toplevel = false;
    bool popup = false;
    bool fullscreen = false;
    bool focused = false;
    bool opaque = false;
    bool content_ready = false;
    bool suppress_geometry_animation = false;
    bool track_geometry_animation = false;
    bool scale_close_reflow = true;
    bool camera_motion = false;
    bool restore_scene = false;
    double camera_scale = 1.0;
    std::int32_t camera_center_x = 0, camera_center_y = 0;
    double camera_offset_x = 0.0, camera_offset_y = 0.0;
    std::int64_t camera_world_x = 0, camera_world_y = 0;
    bool canvas_camera = false;
    renderer::TextureRef texture;
    bool owns_texture = false;
    std::uint32_t overview_tag = 0;
    std::uint64_t shm_generation = 0;
    bool removed = false;
    bool tag_outgoing = false;
    std::string window_shader;
    std::string border_shader;
    std::optional<renderer::ImageDescription> image_description;
    TearingMode tearing = TearingMode::vsync;
    std::vector<std::uint32_t> pixels;
    std::optional<renderer::DmabufAttributes> dmabuf;
    std::uint64_t buffer_id = 0;
  };

  struct ScanoutBuffer {
    gbm_bo* bo = nullptr;
    std::uint32_t framebuffer = 0;
    renderer::TextureRef image;
  };

  DrmDevice* device = nullptr;
  std::string connector_key;
  std::vector<ScanoutBuffer> scanout;
  std::vector<ShmTexture> shm_textures;
  bool tag_transition_preparing = false;
  bool camera_frame_preparing = false;
  bool overview = false;
  std::uint32_t overview_first_tag = 0, overview_active_tag = 1;
  double overview_progress = 0, overview_scroll = 0;
  std::uint32_t connector_id = 0;
  OutputInfo output;
  std::uint32_t crtc_id = 0;
  std::uint32_t crtc_index = 0;
  std::uint32_t plane_id = 0;
  std::uint32_t mode_blob = 0;
  struct AtomicProperties {
    std::uint32_t connector_crtc = 0, max_bpc = 0;
    std::uint32_t crtc_mode = 0, crtc_active = 0;
    std::uint32_t plane_fb = 0, plane_crtc = 0;
    std::uint32_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;
    std::uint32_t crtc_x = 0, crtc_y = 0, crtc_w = 0, crtc_h = 0;
  } atomic;
  std::uint64_t max_bpc_value = 0;
  struct HdrState {
    bool active = false;
    double sdr_white = renderer::kReferenceWhite;
    double maximum_luminance = 1000.0;
    double minimum_luminance = 0.0;
    bool operator==(const HdrState&) const = default;
  } hdr;
  backend_hdr::DisplayColor display_color;
  std::uint32_t hdr_metadata_property = 0, colorspace_property = 0;
  std::uint64_t colorspace_default = 0, colorspace_bt2020 = 0;
  std::uint32_t hdr_blob = 0;
  bool hdr_failed = false;
  bool hdr_warned = false;
  bool hdr_retry = false;
  bool needs_modeset = true;
  drmModeModeInfo mode{};
  int front_buffer = -1;
  int pending_buffer = -1;
  bool flip_pending = false;
  bool needs_repaint = false;
  // CLOCK_MONOTONIC time of the last completed flip, from the DRM event.
  std::uint64_t last_vblank_us = 0;
  std::uint32_t scanout_bit_depth = 8;
  AnimationSystem animations;
  renderer::TextureRef cursor_texture;
  renderer::TextureRef capture_texture;
  renderer::TextureRef capture_cursor_texture;
  // capture_texture is 10-bit (XBGR2101010), composing for a 10-bit scanout.
  bool capture_ten_bit = false;
  bool capture_hdr = false;
  std::int32_t cursor_width = 0, cursor_height = 0, cursor_hotspot_x = 0, cursor_hotspot_y = 0;
  std::vector<std::uint32_t> cursor_pixels;
  std::uint64_t cursor_serial = 0;
  struct CursorState {
    bool visible = false;
    std::int32_t x = 0, y = 0;
    int buffer = 0;
    bool operator==(const CursorState&) const = default;
  };
  struct CursorBuffer { std::uint32_t handle = 0, framebuffer = 0; std::uint32_t* pixels = nullptr; };
  // The KMS cursor plane; the cursor is composited whenever this cannot show it.
  struct CursorPlane {
    std::uint32_t id = 0;
    std::uint32_t fb = 0, crtc = 0, src_x = 0, src_y = 0, src_w = 0, src_h = 0;
    std::uint32_t crtc_x = 0, crtc_y = 0, crtc_w = 0, crtc_h = 0;
    std::uint32_t width = 0, height = 0, stride = 0;
    std::size_t bytes = 0;
    std::array<CursorBuffer, 2> buffers;
    CursorState committed;
    int staged = -1;
    std::uint64_t staged_serial = 0;
    renderer::Size staged_size{};
    bool failed = false;
  } cursor;
  bool cursor_dirty = false;
  bool cursor_composited = false;
  // The pending flip only moved the cursor, so the scanout buffers keep their roles.
  bool cursor_flip = false;
  bool capture_ready = false;
  bool retired = false;
  bool powered_off = false;
  // A client buffer shown on the primary plane without composition.
  struct DirectFrame { std::uint32_t framebuffer = 0; std::uint64_t buffer_id = 0; };
  std::optional<DirectFrame> direct_front, direct_pending;
  std::uint64_t direct_failed_buffer = 0;
  // The kernel's per-plane color pipelines, used to show SDR or mismatched HDR buffers on an HDR output.
  struct Colorop {
    enum class Kind : std::uint8_t { other, curve, matrix, multiplier };
    Kind kind = Kind::other;
    std::uint32_t id = 0, bypass = 0, curve = 0, data = 0, multiplier = 0;
    std::vector<std::pair<std::string, std::uint64_t>> curves;
  };
  struct ColorPipeline {
    std::uint64_t value = 0;
    std::vector<Colorop> ops;
  };
  struct ColorPlan {
    std::uint64_t serial = 0, pipeline = 0;
    std::optional<renderer::ImageDescription> source;
    double sdr_white = 0.0;
    std::uint32_t blob = 0;
    std::vector<std::array<std::uint64_t, 3>> properties;
  };
  std::uint32_t color_pipeline_property = 0;
  std::vector<ColorPipeline> color_pipelines;
  ColorPlan color_plan;
  std::uint64_t color_serial = 0;
  // The pipeline the next commit sends and the plan serial on screen; 0 is bypass.
  std::uint64_t plane_pipeline = 0, committed_color = 0;
  // How this frame's direct scanout candidate was presented, for tearing feedback.
  struct TearingResult {
    std::uint64_t surface = 0;
    bool torn = false;
    TearingReason reason = TearingReason::composited;
  } tearing_result;

  explicit DrmOutput(AnimationConfig config) : animations(config) {}

  void read_color_pipelines(int fd) {
    color_pipeline_property = 0;
    color_pipelines.clear();
    const auto property = kms_property(fd, plane_id, DRM_MODE_OBJECT_PLANE, "COLOR_PIPELINE");
    if (property.id == 0) return;
    color_pipeline_property = property.id;
    for (const auto& entry : kms_enums(fd, property.id)) {
      if (entry.second == 0) continue;
      ColorPipeline pipeline{entry.second, {}};
      for (std::uint64_t id = entry.second; id != 0 && pipeline.ops.size() < 32;) {
        auto* properties = drmModeObjectGetProperties(fd, static_cast<std::uint32_t>(id), DRM_MODE_OBJECT_COLOROP);
        if (properties == nullptr) break;
        Colorop op;
        op.id = static_cast<std::uint32_t>(id);
        id = 0;
        for (std::uint32_t index = 0; index < properties->count_props; ++index) {
          auto* item = drmModeGetProperty(fd, properties->props[index]);
          if (item == nullptr) continue;
          const std::string_view name = item->name;
          const auto value = properties->prop_values[index];
          if (name == "TYPE") {
            for (int choice = 0; choice < item->count_enums; ++choice) {
              if (item->enums[choice].value != value) continue;
              const std::string_view type = item->enums[choice].name;
              op.kind = type == "1D Curve" ? Colorop::Kind::curve : type == "3x4 Matrix" ? Colorop::Kind::matrix :
                        type == "Multiplier" ? Colorop::Kind::multiplier : Colorop::Kind::other;
            }
          } else if (name == "BYPASS") {
            op.bypass = item->prop_id;
          } else if (name == "NEXT") {
            id = value;
          } else if (name == "CURVE_1D_TYPE") {
            op.curve = item->prop_id;
            for (int choice = 0; choice < item->count_enums; ++choice)
              op.curves.emplace_back(item->enums[choice].name, item->enums[choice].value);
          } else if (name == "DATA") {
            op.data = item->prop_id;
          } else if (name == "MULTIPLIER") {
            op.multiplier = item->prop_id;
          }
          drmModeFreeProperty(item);
        }
        drmModeFreeObjectProperties(properties);
        pipeline.ops.push_back(std::move(op));
      }
      color_pipelines.push_back(std::move(pipeline));
    }
  }

  // Sets plane_pipeline so the plane shows the buffer exactly as composition would; false when it cannot.
  bool plan_color(int fd, const std::optional<renderer::ImageDescription>& description) {
    plane_pipeline = 0;
    if (!hdr.active) return !description || !renderer::working_space_transform(*description, false);
    const auto source = description.value_or(renderer::ImageDescription{});
    if (source.view != renderer::View::none) return false;
    const double reference = std::max(source.reference_luminance, 1e-3);
    if (source.transfer == renderer::TransferFunction::pq && source.primaries == renderer::kBt2020Primaries &&
        std::abs(reference - hdr.sdr_white) <= 0.5) return true;
    if (color_pipelines.empty()) return false;
    if (color_plan.serial != 0 && color_plan.source == description && color_plan.sdr_white == hdr.sdr_white) {
      plane_pipeline = color_plan.pipeline;
      return plane_pipeline != 0;
    }
    if (color_plan.blob != 0) drmModeDestroyPropertyBlob(fd, color_plan.blob);
    color_plan = {++color_serial, 0, description, hdr.sdr_white, 0, {}};
    // Decoded values are in units of 80 nits, the scale of the kernel's PQ 125 curves.
    const char* decode = nullptr;
    double scale = hdr.sdr_white / reference;
    if (source.transfer == renderer::TransferFunction::pq) {
      decode = "PQ 125 EOTF";
    } else {
      scale = source.maximum_luminance / reference * hdr.sdr_white / 80.0;
      if (source.transfer == renderer::TransferFunction::srgb) decode = "sRGB EOTF";
      else if (source.transfer == renderer::TransferFunction::power && std::abs(source.exponent - 2.2) < 1e-3)
        decode = "Gamma 2.2";
    }
    if (decode == nullptr) return false;
    const bool uniform = source.primaries == renderer::kBt2020Primaries;
    const auto conversion = renderer::conversion_matrix(source.primaries, renderer::kBt2020Primaries);
    drm_color_ctm_3x4 ctm{};
    for (std::size_t row = 0; row < 3; ++row)
      for (std::size_t column = 0; column < 3; ++column)
        ctm.matrix[row * 4 + column] =
            s31_32(uniform ? (row == column ? scale : 0.0) : conversion[row * 3 + column] * scale);
    const auto curve_value = [](const Colorop& op, std::string_view name) -> std::optional<std::uint64_t> {
      for (const auto& [curve, value] : op.curves) if (curve == name) return value;
      return std::nullopt;
    };
    for (const auto& pipeline : color_pipelines) {
      std::vector<std::array<std::uint64_t, 3>> properties;
      std::optional<std::size_t> matrix_slot;
      int step = 0;
      for (const auto& op : pipeline.ops) {
        std::optional<std::array<std::uint64_t, 2>> setting;
        if (step == 0 && op.kind == Colorop::Kind::curve) {
          if (const auto value = curve_value(op, decode))
            setting = std::array<std::uint64_t, 2>{op.curve, *value};
        } else if (step == 1 && op.kind == Colorop::Kind::multiplier && uniform && op.multiplier != 0) {
          setting = std::array<std::uint64_t, 2>{op.multiplier, s31_32(scale)};
        } else if (step == 1 && op.kind == Colorop::Kind::matrix && op.data != 0) {
          matrix_slot = properties.size();
          setting = std::array<std::uint64_t, 2>{op.data, 0};
        } else if (step == 2 && op.kind == Colorop::Kind::curve) {
          if (const auto value = curve_value(op, "PQ 125 Inverse EOTF"))
            setting = std::array<std::uint64_t, 2>{op.curve, *value};
        }
        if (setting) {
          properties.push_back({op.id, (*setting)[0], (*setting)[1]});
          if (op.bypass != 0) properties.push_back({op.id, op.bypass, 0});
          ++step;
        } else if (op.bypass != 0) {
          properties.push_back({op.id, op.bypass, 1});
        } else {
          step = -1;
          break;
        }
      }
      if (step != 3) continue;
      if (matrix_slot) {
        if (drmModeCreatePropertyBlob(fd, &ctm, sizeof(ctm), &color_plan.blob) != 0) {
          color_plan.blob = 0;
          return false;
        }
        properties[*matrix_slot][2] = color_plan.blob;
      }
      color_plan.pipeline = pipeline.value;
      color_plan.properties = std::move(properties);
      plane_pipeline = pipeline.value;
      return true;
    }
    return false;
  }

  void set_cursor_image(const XcursorImage& image, renderer::TextureRef texture) {
    cursor_texture = std::move(texture);
    cursor_width = static_cast<std::int32_t>(image.width);
    cursor_height = static_cast<std::int32_t>(image.height);
    cursor_hotspot_x = static_cast<std::int32_t>(image.xhot);
    cursor_hotspot_y = static_cast<std::int32_t>(image.yhot);
    cursor_pixels.assign(image.pixels, image.pixels + static_cast<std::size_t>(image.width) * image.height);
    ++cursor_serial;
  }

  renderer::ColorTransform cursor_encoding() const {
    return renderer::output_encoding(hdr.sdr_white, hdr.maximum_luminance);
  }

  // Physical pixels the cursor covers, matching where composition would draw it.
  renderer::Rect cursor_bounds(const OutputConfig& config, double x, double y) const {
    return config.physical_bounds(
        {{static_cast<std::int32_t>(std::lround(x)) - cursor_hotspot_x - output.logical_x,
          static_cast<std::int32_t>(std::lround(y)) - cursor_hotspot_y - output.logical_y},
         {static_cast<std::uint32_t>(cursor_width), static_cast<std::uint32_t>(cursor_height)}},
        {static_cast<std::uint32_t>(mode.hdisplay), static_cast<std::uint32_t>(mode.vdisplay)});
  }

  bool hardware_cursor(const OutputConfig& config) const {
    if (cursor.id == 0 || cursor.failed || cursor_pixels.empty() || cursor_width <= 0 || cursor_height <= 0 ||
        config.transform != OutputTransform::normal) return false;
    const auto size = cursor_bounds(config, 0, 0).size;
    return size.width <= cursor.width && size.height <= cursor.height;
  }

  // Only call with no flip pending: the buffer not on screen is redrawn here.
  CursorState stage_cursor(const OutputConfig& config, double x, double y, bool visible) {
    if (!visible || !hardware_cursor(config)) return {};
    const auto bounds = cursor_bounds(config, x, y);
    if (static_cast<std::int64_t>(bounds.origin.x) + bounds.size.width <= 0 ||
        static_cast<std::int64_t>(bounds.origin.y) + bounds.size.height <= 0 ||
        bounds.origin.x >= mode.hdisplay || bounds.origin.y >= mode.vdisplay) return {};
    const auto size = bounds.size;
    if (cursor.staged < 0 || cursor.staged_serial != cursor_serial ||
        cursor.staged_size.width != size.width || cursor.staged_size.height != size.height) {
      const int target = cursor.committed.visible && cursor.committed.buffer == 0 ? 1 : 0;
      auto* out = cursor.buffers[static_cast<std::size_t>(target)].pixels;
      std::memset(out, 0, cursor.bytes);
      const auto encoding = cursor_encoding();
      const double step_x = static_cast<double>(cursor_width) / size.width;
      const double step_y = static_cast<double>(cursor_height) / size.height;
      for (std::uint32_t row = 0; row < size.height; ++row) {
        const double sy = std::clamp((row + 0.5) * step_y - 0.5, 0.0, cursor_height - 1.0);
        const auto y0 = static_cast<std::size_t>(sy);
        const auto y1 = std::min(y0 + 1, static_cast<std::size_t>(cursor_height) - 1);
        const double fy = sy - static_cast<double>(y0);
        for (std::uint32_t column = 0; column < size.width; ++column) {
          const double sx = std::clamp((column + 0.5) * step_x - 0.5, 0.0, cursor_width - 1.0);
          const auto x0 = static_cast<std::size_t>(sx);
          const auto x1 = std::min(x0 + 1, static_cast<std::size_t>(cursor_width) - 1);
          const double fx = sx - static_cast<double>(x0);
          std::uint32_t pixel = 0;
          for (std::uint32_t shift = 0; shift < 32; shift += 8) {
            const auto channel = [&](std::size_t px, std::size_t py) {
              return static_cast<double>(
                  (cursor_pixels[py * static_cast<std::size_t>(cursor_width) + px] >> shift) & 0xffU);
            };
            const double top = channel(x0, y0) * (1.0 - fx) + channel(x1, y0) * fx;
            const double bottom = channel(x0, y1) * (1.0 - fx) + channel(x1, y1) * fx;
            pixel |= static_cast<std::uint32_t>(std::lround(top * (1.0 - fy) + bottom * fy)) << shift;
          }
          out[static_cast<std::size_t>(row) * cursor.stride + column] =
              hdr.active ? renderer::encode_pixel(pixel, encoding) : pixel;
        }
      }
      cursor.staged = target;
      cursor.staged_serial = cursor_serial;
      cursor.staged_size = size;
    }
    return {true, bounds.origin.x, bounds.origin.y, cursor.staged};
  }

  void release_cursor_plane(int fd) {
    for (auto& buffer : cursor.buffers) {
      if (buffer.pixels != nullptr) (void)munmap(buffer.pixels, cursor.bytes);
      if (buffer.framebuffer != 0) drmModeRmFB(fd, buffer.framebuffer);
      if (buffer.handle != 0) {
        drm_mode_destroy_dumb destroy{};
        destroy.handle = buffer.handle;
        (void)drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
      }
    }
    cursor = {};
  }
};

struct RuntimeBackend::DrmDevice {
  struct DmabufTexture {
    std::uint64_t generation = 0;
    renderer::TextureRef texture;
    bool failed = false;
  };
  RuntimeBackend* backend = nullptr;
  std::string path;
  int fd = -1;
  int seat_device_id = -1;
  gbm_device* gbm = nullptr;
  std::shared_ptr<vlk::Device> vulkan;
  std::uint32_t scanout_format = DRM_FORMAT_XRGB8888;
  std::uint32_t scanout_bit_depth = 8;
  bool async_flips = false, color_pipelines = false;
  std::unique_ptr<renderer::VulkanRenderer> renderer;
  renderer::TextureRef error_popup_texture;
  std::uint64_t error_popup_generation = 0;
  // Windows on hidden tags, kept only for toplevel capture.
  std::vector<DrmOutput::ShmTexture> capture_surfaces;
  std::unordered_map<std::uint64_t, DmabufTexture> dmabuf_textures;
  // Imported capture destinations, by wl_buffer key.
  std::vector<std::pair<std::uint64_t, renderer::TextureRef>> capture_targets;
  // What captures on this device render into; see describe_capture.
  std::optional<dev_t> capture_device;
  std::vector<std::pair<std::uint32_t, std::uint64_t>> capture_formats;
  std::vector<std::unique_ptr<DrmOutput>> outputs;
  std::vector<std::unique_ptr<DrmOutput>> retired_outputs;
  // A config change waits for in-flight flips so the output is never briefly unpublished.
  bool rescan_pending = false;
  int source = -1;
};

RuntimeBackend::RuntimeBackend(zwayland::server::EventLoop* event_loop, std::shared_ptr<const RuntimeConfig> config)
    : event_loop_(event_loop), config_(std::move(config)) {
  if (const char* theme = std::getenv("XCURSOR_THEME"); theme != nullptr && *theme != '\0')
    cursor_theme_ = theme;
  if (const char* size = std::getenv("XCURSOR_SIZE"); size != nullptr)
    cursor_size_ = static_cast<std::uint32_t>(std::max(1, std::atoi(size)));
}
RuntimeBackend::~RuntimeBackend() { stop(); }

bool RuntimeBackend::start() {
  std::fprintf(stderr, "zwwm: direct backend: opening libseat session\n");
  active_ = false;
  libinput_suspended_ = false;
  if (event_loop_ == nullptr) {
    last_error_ = "Wayland event loop is unavailable";
    return false;
  }
  seat_ = libseat_open_seat(&kSeatListener, this);
  if (seat_ == nullptr) {
    last_error_ = std::string("libseat could not open a compositor seat: ") + std::strerror(errno);
    return false;
  }
  std::fprintf(stderr, "zwwm: direct backend: libseat session opened\n");
  const int seat_fd = libseat_get_fd(seat_);
  if (seat_fd < 0) {
    last_error_ = std::string("libseat could not provide a seat event fd: ") + std::strerror(errno);
    stop();
    return false;
  }
  try {
    seat_source_ = event_loop_->add_fd(seat_fd, EPOLLIN, [this](int fd, int mask) {
      on_seat_fd(fd, static_cast<std::uint32_t>(mask), this);
      return true;
    });
  } catch (const std::exception&) {
    last_error_ = "could not register libseat event source";
    stop();
    return false;
  }

  udev_ = udev_new();
  udev_monitor_ = udev_ == nullptr ? nullptr : udev_monitor_new_from_netlink(udev_, "udev");
  if (udev_monitor_ == nullptr || udev_monitor_filter_add_match_subsystem_devtype(udev_monitor_, "drm", nullptr) < 0 ||
      udev_monitor_enable_receiving(udev_monitor_) < 0) {
    last_error_ = "could not initialize the udev DRM monitor";
    stop();
    return false;
  }
  try {
    udev_source_ = event_loop_->add_fd(udev_monitor_get_fd(udev_monitor_), EPOLLIN, [this](int fd, int mask) {
      on_udev_fd(fd, static_cast<std::uint32_t>(mask), this);
      return true;
    });
  } catch (const std::exception&) {
    last_error_ = "could not register udev event source";
    stop();
    return false;
  }

  const char* seat_name = libseat_seat_name(seat_);
  if (seat_name == nullptr || *seat_name == '\0') seat_name = "seat0";
  libinput_ = libinput_udev_create_context(&kLibinputInterface, this, udev_);
  if (libinput_ == nullptr || libinput_udev_assign_seat(libinput_, seat_name) != 0) {
    last_error_ = std::string("could not initialize libinput for ") + seat_name;
    stop();
    return false;
  }
  std::fprintf(stderr, "zwwm: direct backend: input initialized for %s\n", seat_name);
  try {
    libinput_source_ = event_loop_->add_fd(libinput_get_fd(libinput_), EPOLLIN, [this](int fd, int mask) {
      on_libinput_fd(fd, static_cast<std::uint32_t>(mask), this);
      return true;
    });
  } catch (const std::exception&) {
    last_error_ = "could not register libinput event source";
    stop();
    return false;
  }
  // libseat's logind backend sends the initial enable on the first dispatch, readable fd or not.
  if (libseat_dispatch(seat_, 0) < 0) {
    last_error_ = std::string("initial libseat dispatch failed: ") + std::strerror(errno);
    stop();
    return false;
  }
  if (!active_)
    std::fprintf(stderr, "zwwm: seat is inactive; waiting for the login session to become active\n");
  discover_drm_devices();
  return true;
}

void RuntimeBackend::stop() {
  if (error_timer_ >= 0) {
    event_loop_->remove(error_timer_);
    error_timer_ = -1;
  }
  for (auto& device : devices_) {
    close_drm_device(*device);
  }
  devices_.clear();
  if (libinput_source_ >= 0) {
    event_loop_->remove(libinput_source_);
    libinput_source_ = -1;
  }
  if (libinput_ != nullptr) {
    libinput_unref(libinput_);
    libinput_ = nullptr;
  }
  if (udev_source_ >= 0) {
    event_loop_->remove(udev_source_);
    udev_source_ = -1;
  }
  if (udev_monitor_ != nullptr) {
    udev_monitor_unref(udev_monitor_);
    udev_monitor_ = nullptr;
  }
  if (udev_ != nullptr) {
    udev_unref(udev_);
    udev_ = nullptr;
  }
  if (seat_source_ >= 0) {
    event_loop_->remove(seat_source_);
    seat_source_ = -1;
  }
  if (seat_ != nullptr) {
    libseat_close_seat(seat_);
    seat_ = nullptr;
  }
  restricted_devices_.clear();
  active_ = false;
  libinput_suspended_ = false;
}

bool RuntimeBackend::active() const { return active_; }
const std::string& RuntimeBackend::last_error() const { return last_error_; }
void RuntimeBackend::set_config(std::shared_ptr<const RuntimeConfig> config) {
  if (config == nullptr) return;
  const bool outputs_changed = config_ == nullptr || config_->output != config->output ||
                               config_->outputs != config->outputs;
  config_ = std::move(config);
  if (outputs_changed && active_)
    for (auto& device : devices_) device->rescan_pending = true;
  for (auto& device : devices_) for (auto& output : device->outputs) {
    output->capture_ready = false;
    if (outputs_changed) output->hdr_failed = output->hdr_warned = false;
    update_hdr(*output);
    output->animations.set_config(config_->animations, presentation_time_us(*output));
    const auto& configured = config_->output_for(output->output.connector);
    const auto logical = configured.logical_size({static_cast<std::uint32_t>(output->mode.hdisplay),
                                                   static_cast<std::uint32_t>(output->mode.vdisplay)});
    output->output.logical_width = logical.width;
    output->output.logical_height = logical.height;
    output->output.scale_per_mille = configured.scale_per_mille;
    output->output.transform = configured.transform;
    output->output.refresh_millihz = mode_refresh_millihz(output->mode);
    repaint(*output);
  }
  // Mode and bit-depth changes need new scanouts, so outputs are rebuilt like a hotplug.
  publish_outputs();
  for (auto& device : devices_) if (device->rescan_pending) rescan_when_idle(*device);
}
void RuntimeBackend::rescan_when_idle(DrmDevice& device) {
  const auto flipping = [](const auto& output) { return output->flip_pending; };
  if (std::ranges::any_of(device.outputs, flipping) || std::ranges::any_of(device.retired_outputs, flipping)) return;
  device.rescan_pending = false;
  if (!select_scanout_format(device)) return;
  rescan_drm_device(device);
  publish_outputs();
  publish_dmabuf_importer();
  for (auto& output : device.outputs) repaint(*output);
}
bool RuntimeBackend::rebuild_switch_shaders(std::string* error) {
  if (!prepare_config_shaders(*config_, error)) return false;
  commit_config_shaders();
  return true;
}
bool RuntimeBackend::prepare_config_shaders(const RuntimeConfig& config, std::string* error) {
  renderer::ShaderSources sources;
  if (!load_shader_sources(config, &sources, error)) return false;
  std::vector<DrmDevice*> prepared;
  for (auto& device : devices_) {
    if (device->renderer == nullptr || device->outputs.empty()) continue;
    if (!device->renderer->prepare_shaders(sources)) {
      if (error != nullptr && error->empty()) *error = device->renderer->last_error();
      for (auto* ready : prepared) ready->renderer->discard_shaders();
      return false;
    }
    prepared.push_back(device.get());
  }
  if (prepared.empty()) {
    if (error != nullptr) *error = "no active Vulkan renderer";
    return false;
  }
  return true;
}
void RuntimeBackend::commit_config_shaders() {
  for (auto& device : devices_) {
    if (device->renderer == nullptr || device->outputs.empty()) continue;
    device->renderer->commit_shaders();
    for (auto& item : device->outputs) repaint(*item);
  }
}
void RuntimeBackend::discard_config_shaders() {
  for (auto& device : devices_)
    if (device->renderer != nullptr) device->renderer->discard_shaders();
}
void RuntimeBackend::show_error(std::string message) {
  auto popup = render_error_popup(message);
  if (!popup) return;
  error_popup_ = std::move(popup);
  error_popup_visible_ = true;
  ++error_popup_generation_;
  if (error_timer_ < 0) error_timer_ = event_loop_->add_timer([this] { on_error_timeout(this); });
  event_loop_->update_timer(error_timer_, 7000);
  for (auto& device : devices_) for (auto& output : device->outputs) repaint(*output);
}
void RuntimeBackend::clear_error() {
  if (!error_popup_visible_) return;
  error_popup_visible_ = false;
  for (auto& device : devices_) for (auto& output : device->outputs) repaint(*output);
}
int RuntimeBackend::on_error_timeout(void* data) {
  static_cast<RuntimeBackend*>(data)->clear_error();
  return 0;
}
void RuntimeBackend::set_input_target(CompositorServer* compositor) { input_target_ = compositor; }
void RuntimeBackend::set_gesture_observer(GestureObserver observer, void* data) {
  gesture_observer_ = observer;
  gesture_data_ = data;
}
void RuntimeBackend::set_dmabuf_target(CompositorServer* compositor) {
  dmabuf_target_ = compositor;
  publish_dmabuf_importer();
}
void RuntimeBackend::set_cursor_shape(const char* xcursor_name) {
  if (xcursor_name == nullptr) {
    cursor_visible_ = false;
    for (auto& device : devices_) for (auto& output : device->outputs) update_cursor(*output);
    return;
  }
  cursor_visible_ = true;
  cursor_shape_ = xcursor_name;
  for (auto& device : devices_) for (auto& output : device->outputs) {
    if (device->renderer == nullptr) continue;
    XcursorImages* cursor = XcursorLibraryLoadImages(xcursor_name, cursor_theme_.c_str(), cursor_size_);
    if (cursor == nullptr || cursor->nimage == 0 || cursor->images[0] == nullptr) {
      if (cursor != nullptr) XcursorImagesDestroy(cursor);
      continue;
    }
    const XcursorImage* image = cursor->images[0];
    auto texture = device->renderer->upload(nullptr, image->pixels, image->width, image->height, image->width);
    if (texture != nullptr) output->set_cursor_image(*image, std::move(texture));
    XcursorImagesDestroy(cursor);
    update_cursor(*output);
  }
}
bool RuntimeBackend::set_cursor_theme(const std::string& theme, std::uint32_t size,
                                      std::string* error) {
  if (theme.empty()) {
    if (error != nullptr) *error = "cursor theme must not be empty";
    return false;
  }
  if (size == 0 || size > 1024) {
    if (error != nullptr) *error = "cursor size must be between 1 and 1024";
    return false;
  }
  XcursorImages* cursor = XcursorLibraryLoadImages(cursor_shape_.c_str(), theme.c_str(), size);
  if (cursor == nullptr || cursor->nimage == 0 || cursor->images[0] == nullptr) {
    if (cursor != nullptr) XcursorImagesDestroy(cursor);
    if (error != nullptr) *error = "could not load cursor theme '" + theme + "'";
    return false;
  }
  XcursorImagesDestroy(cursor);
  cursor_theme_ = theme;
  cursor_size_ = size;
  if (cursor_visible_) set_cursor_shape(cursor_shape_.c_str());
  return true;
}
void RuntimeBackend::set_cursor_position(std::int32_t x, std::int32_t y) {
  cursor_x_ = x;
  cursor_y_ = y;
  for (auto& device : devices_) for (auto& output : device->outputs) update_cursor(*output);
}

// Moves the cursor plane without composing a frame; falls back to a repaint.
void RuntimeBackend::update_cursor(DrmOutput& card) {
  if (!active_ || card.retired || card.powered_off) return;
  const auto& output_config = config_->output_for(card.output.connector);
  if (card.cursor_composited || (cursor_visible_ && !card.hardware_cursor(output_config))) {
    repaint(card);
    return;
  }
  if (card.flip_pending) { card.cursor_dirty = true; return; }
  card.cursor_dirty = false;
  const auto staged = card.stage_cursor(output_config, cursor_x_, cursor_y_, cursor_visible_);
  // The plane's color pipeline would also convert the cursor, so it is shown composed instead.
  if (staged.visible && card.committed_color != 0) { repaint(card); return; }
  if (staged == card.cursor.committed) return;
  const std::uint32_t framebuffer = card.direct_front ? card.direct_front->framebuffer :
      card.front_buffer >= 0 ? card.scanout[static_cast<std::size_t>(card.front_buffer)].framebuffer : 0;
  if (framebuffer == 0 || card.needs_modeset) { repaint(card); return; }
  card.flip_pending = true;
  card.cursor_flip = true;
  if (!commit_atomic_output(card, framebuffer, false)) {
    card.flip_pending = false;
    card.cursor_flip = false;
  }
}

namespace {
std::optional<renderer::ColorTransform> capture_encoding(const OutputCapture& capture, std::uint32_t format);
}  // namespace

bool RuntimeBackend::capture_output(OutputCapture& capture, bool overlay_cursor) {
  // Direct scanout bypasses the capture texture, so capturing switches back to composition.
  last_capture_ms_ = monotonic_ms();
  for (auto& device : devices_) for (auto& output : device->outputs)
    if (output->direct_front || output->direct_pending) repaint(*output);
  const auto requested = capture.output;
  DrmOutput* selected = nullptr;
  for (const auto& device : devices_) for (const auto& output : device->outputs)
    if ((!requested || output->output.id == requested) && output->capture_ready &&
        output->capture_texture != nullptr && output->mode.hdisplay > 0 && output->mode.vdisplay > 0) {
      if (selected == nullptr || output->output.connector < selected->output.connector) selected = output.get();
    }
  if (selected == nullptr || selected->device->renderer == nullptr) return false;
  auto& renderer = *selected->device->renderer;
  capture.output = selected->output.id;
  capture.width = static_cast<std::uint32_t>(selected->mode.hdisplay);
  capture.height = static_cast<std::uint32_t>(selected->mode.vdisplay);
  capture.ten_bit = selected->capture_ten_bit;
  capture.hdr = selected->capture_hdr;
  capture.reference_luminance = selected->hdr.sdr_white;
  capture.maximum_luminance = selected->hdr.maximum_luminance;
  describe_capture(*selected->device, capture);
  if (capture.probe) return true;
  renderer::TextureRef capture_texture = selected->capture_texture;
  const bool cursor = overlay_cursor && cursor_visible_;
  if (cursor && selected->cursor_texture == nullptr) return false;
  renderer::FramePlan cursor_frame;
  if (cursor) {
    cursor_frame.draws.push_back({std::numeric_limits<std::uint64_t>::max(),
                                  {{static_cast<std::int32_t>(std::lround(cursor_x_)) - selected->cursor_hotspot_x,
                                    static_cast<std::int32_t>(std::lround(cursor_y_)) - selected->cursor_hotspot_y},
                                   {static_cast<std::uint32_t>(selected->cursor_width),
                                    static_cast<std::uint32_t>(selected->cursor_height)}},
                                  1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, selected->cursor_texture});
    transform_frame(cursor_frame, config_->output_for(selected->output.connector),
                    {capture.width, capture.height},
                    {selected->output.logical_x, selected->output.logical_y});
  }
  if (capture.target.dmabuf != nullptr)
    return render_capture_target(*selected->device, capture, &capture_texture, cursor ? &cursor_frame : nullptr);
  if (cursor || selected->capture_hdr) {
    auto& composed = selected->capture_cursor_texture;
    if (composed == nullptr || composed->width() != capture.width || composed->height() != capture.height ||
        renderer::VulkanRenderer::format_of(composed) != (capture.ten_bit ? renderer::TargetFormat::ten_bit :
                                                                            renderer::TargetFormat::standard))
      composed = renderer.create_target({capture.width, capture.height}, capture.ten_bit);
    if (composed == nullptr) return false;
    // An HDR output reads back as PQ for clients that take its signal, tone-mapped SDR otherwise.
    const auto encoding = capture_encoding(capture, capture.hdr_signal && capture.ten_bit ? DRM_FORMAT_XBGR2101010
                                                                                           : DRM_FORMAT_XRGB8888);
    renderer::FramePlan encoded_cursor = cursor_frame;
    for (auto& draw : encoded_cursor.draws) if (!draw.color_transform) draw.color_transform = encoding;
    if (!renderer.begin() || !renderer.copy(selected->capture_texture, composed, encoding) ||
        (cursor && !renderer.render(encoded_cursor, composed)) || !renderer.submit()) {
      if (renderer.recording()) (void)renderer.submit();
      return false;
    }
    capture_texture = composed;
  }
  if (!renderer.read_pixels(capture_texture, &capture.pixels)) {
    capture = {};
    return false;
  }
  const std::uint32_t opaque = capture.ten_bit ? 0xc0000000U : 0xff000000U;
  for (auto& pixel : capture.pixels) pixel |= opaque;
  return true;
}
void RuntimeBackend::store_capture_surface(const ShmBufferView& buffer) {
  const auto requested = capture_requests_.find(buffer.root_surface_id);
  if (requested == capture_requests_.end() || monotonic_ms() - requested->second > 5000U) return;
  if ((buffer.pixels == nullptr && buffer.dmabuf == nullptr) || buffer.width <= 0 || buffer.height <= 0) return;
  DrmDevice* device = nullptr;
  for (auto& candidate : devices_) {
    if (candidate->renderer == nullptr) continue;
    if (device == nullptr) device = candidate.get();
    if (std::any_of(candidate->outputs.begin(), candidate->outputs.end(),
                    [&](const auto& output) { return output->output.id == buffer.output; })) { device = candidate.get(); break; }
  }
  if (device == nullptr) return;
  auto& list = device->capture_surfaces;
  auto entry = std::find_if(list.begin(), list.end(), [&](const auto& item) { return item.id == buffer.surface_id; });
  if (entry == list.end()) entry = list.insert(list.end(), DrmOutput::ShmTexture{});
  auto& item = *entry;
  item.id = buffer.surface_id;
  item.root_id = buffer.root_surface_id;
  item.toplevel = buffer.toplevel;
  item.popup = buffer.popup;
  item.x = buffer.x;
  item.y = buffer.y;
  item.width = buffer.logical_width;
  item.height = buffer.logical_height;
  item.source_left = buffer.source_left; item.source_top = buffer.source_top;
  item.source_right = buffer.source_right; item.source_bottom = buffer.source_bottom;
  item.opaque = buffer.opaque;
  item.content_ready = true;
  item.removed = false;
  if (buffer.dmabuf != nullptr) {
    if (item.texture == nullptr || item.owns_texture || item.shm_generation != buffer.buffer_generation) {
      item.texture = device->renderer->import_dmabuf(*buffer.dmabuf);
      item.owns_texture = false;
      item.pixels.clear();
    }
  } else {
    item.pixels.resize(static_cast<std::size_t>(buffer.width) * buffer.height);
    for (int y = 0; y < buffer.height; ++y) {
      auto* row = item.pixels.data() + static_cast<std::size_t>(y) * buffer.width;
      std::memcpy(row, buffer.pixels + static_cast<std::size_t>(y) * buffer.stride,
                  static_cast<std::size_t>(buffer.width) * sizeof(std::uint32_t));
      if (buffer.format == protocol::WL_SHM_FORMAT_XRGB8888)
        for (int x = 0; x < buffer.width; ++x) row[x] |= 0xff000000U;
    }
    item.texture = device->renderer->upload(item.owns_texture ? item.texture : nullptr, item.pixels.data(),
                                            static_cast<std::uint32_t>(buffer.width), static_cast<std::uint32_t>(buffer.height),
                                            static_cast<std::uint32_t>(buffer.width));
    item.owns_texture = item.texture != nullptr;
  }
  item.shm_generation = buffer.buffer_generation;
  if (list.size() > 64) list.erase(list.begin());
  // Flips pace both the hidden window's frame callbacks and the portal's captures.
  if (!device->outputs.empty()) repaint(*device->outputs.front());
}

bool RuntimeBackend::capture_toplevel(std::uint64_t id, OutputCapture& capture, bool overlay_cursor) {
  capture_requests_[id] = monotonic_ms();
  DrmOutput* selected = nullptr;
  const DrmOutput::ShmTexture* root_surface = nullptr;
  const std::vector<DrmOutput::ShmTexture>* surfaces = nullptr;
  const auto find_root = [id](const std::vector<DrmOutput::ShmTexture>& list) {
    return std::find_if(list.begin(), list.end(), [id](const auto& surface) {
      return surface.id == id && surface.root_id == id && surface.toplevel && !surface.removed &&
             surface.content_ready && surface.texture != nullptr && surface.width > 0 && surface.height > 0;
    });
  };
  for (const auto& device : devices_) for (const auto& output : device->outputs) {
    const auto root = find_root(output->shm_textures);
    if (root != output->shm_textures.end()) { selected = output.get(); root_surface = &*root; surfaces = &output->shm_textures; break; }
  }
  // Fall back to a window on a hidden tag; the cursor is not over it.
  for (const auto& device : devices_) if (selected == nullptr && !device->outputs.empty()) {
    const auto root = find_root(device->capture_surfaces);
    if (root == device->capture_surfaces.end()) continue;
    selected = device->outputs.front().get(); root_surface = &*root; surfaces = &device->capture_surfaces;
    overlay_cursor = false;
  }
  if (selected == nullptr) for (auto& device : devices_) if (!device->outputs.empty()) { repaint(*device->outputs.front()); break; }
  if (selected == nullptr || root_surface == nullptr || selected->device->renderer == nullptr) return false;

  capture.output = selected->output.id;
  capture.width = static_cast<std::uint32_t>(root_surface->width);
  capture.height = static_cast<std::uint32_t>(root_surface->height);
  capture.ten_bit = selected->capture_ten_bit;
  describe_capture(*selected->device, capture);
  if (capture.probe) return true;
  renderer::FramePlan frame;
  for (const auto& surface : *surfaces) {
    if (surface.root_id != id || surface.removed || surface.popup || surface.texture == nullptr ||
        surface.width <= 0 || surface.height <= 0) continue;
    renderer::DrawCall draw{surface.id,
        {{surface.x - root_surface->x, surface.y - root_surface->y},
         {static_cast<std::uint32_t>(surface.width), static_cast<std::uint32_t>(surface.height)}},
        1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, surface.texture, 0.0F, 0.0F,
        {surface.source_left, surface.source_top, surface.source_right, surface.source_bottom}};
    draw.opaque = surface.opaque;
    frame.draws.push_back(draw);
  }
  if (overlay_cursor && cursor_visible_ && selected->cursor_texture != nullptr &&
      root_surface->assigned_content_width > 0 && root_surface->assigned_content_height > 0) {
    const double scale_x = static_cast<double>(root_surface->width) / root_surface->assigned_content_width;
    const double scale_y = static_cast<double>(root_surface->height) / root_surface->assigned_content_height;
    const auto cursor_x = static_cast<std::int32_t>(std::lround(
        (cursor_x_ - root_surface->assigned_content_x) * scale_x - selected->cursor_hotspot_x));
    const auto cursor_y = static_cast<std::int32_t>(std::lround(
        (cursor_y_ - root_surface->assigned_content_y) * scale_y - selected->cursor_hotspot_y));
    frame.draws.push_back({std::numeric_limits<std::uint64_t>::max(),
                           {{cursor_x, cursor_y},
                            {static_cast<std::uint32_t>(selected->cursor_width),
                             static_cast<std::uint32_t>(selected->cursor_height)}},
                           1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, selected->cursor_texture});
  }
  // Composed at the output's precision, so 10-bit clients keep their depth.
  if (frame.draws.empty()) { capture = {}; return false; }
  if (capture.target.dmabuf != nullptr) return render_capture_target(*selected->device, capture, nullptr, &frame);
  auto& renderer = *selected->device->renderer;
  const auto target = frame.draws.empty() ? nullptr : renderer.create_target({capture.width, capture.height}, capture.ten_bit);
  if (target == nullptr || !renderer.render(frame, target, std::array<float, 4>{0.0F, 0.0F, 0.0F, 1.0F}) ||
      !renderer.read_pixels(target, &capture.pixels)) {
    capture = {};
    return false;
  }
  const std::uint32_t opaque = capture.ten_bit ? 0xc0000000U : 0xff000000U;
  for (auto& pixel : capture.pixels) pixel |= opaque;
  return true;
}
void RuntimeBackend::set_capture_target_probe(std::function<bool(std::uint64_t)> alive) {
  capture_target_alive_ = std::move(alive);
}

// Renders the frame on the GPU straight into the client's DMA-BUF: no readback, no CPU copy.
bool RuntimeBackend::render_capture_target(DrmDevice& device, OutputCapture& capture, const renderer::TextureRef* source,
                                           const renderer::FramePlan* overlay) {
  const auto& dmabuf = *capture.target.dmabuf;
  const std::uint32_t x = capture.target.x, y = capture.target.y;
  if (device.renderer == nullptr || dmabuf.width == 0 || dmabuf.height == 0 || x > capture.width ||
      y > capture.height || dmabuf.width > capture.width - x || dmabuf.height > capture.height - y)
    return false;
  auto& targets = device.capture_targets;
  if (capture_target_alive_)
    std::erase_if(targets, [this](const auto& entry) { return !capture_target_alive_(entry.first); });
  auto found = std::find_if(targets.begin(), targets.end(),
                            [&](const auto& entry) { return entry.first == capture.target.key; });
  if (found == targets.end()) {
    auto image = device.renderer->import_dmabuf_target(dmabuf);
    if (image == nullptr) {
      std::fprintf(stderr, "zwwm: capture DMA-BUF import failed: %s\n", device.renderer->last_error().c_str());
      return false;
    }
    if (targets.size() >= 16) targets.erase(targets.begin());
    found = targets.emplace(targets.end(), capture.target.key, std::move(image));
  }
  const auto image = found->second;
  auto& renderer = *device.renderer;
  const bool whole = x == 0 && y == 0 && dmabuf.width == capture.width && dmabuf.height == capture.height;
  const auto encoding = capture_encoding(capture, dmabuf.format);
  const auto shifted = [x, y, &encoding](renderer::FramePlan plan) {
    for (auto& draw : plan.draws) {
      draw.bounds.origin.x -= static_cast<std::int32_t>(x);
      draw.bounds.origin.y -= static_cast<std::int32_t>(y);
      if (!draw.color_transform) draw.color_transform = encoding;
    }
    return plan;
  };
  bool rendered = renderer.begin();
  if (rendered && source != nullptr && whole) {
    rendered = renderer.copy(*source, image, encoding);
  } else if (rendered && source != nullptr) {
    renderer::FramePlan crop;
    renderer::DrawCall draw{std::numeric_limits<std::uint64_t>::max() - 1,
                            {{-static_cast<std::int32_t>(x), -static_cast<std::int32_t>(y)}, {capture.width, capture.height}},
                            1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, *source};
    draw.opaque = true;
    draw.color_transform = encoding;
    crop.draws.push_back(draw);
    rendered = renderer.render(crop, image, std::array<float, 4>{0.0F, 0.0F, 0.0F, 1.0F});
  }
  if (rendered && overlay != nullptr)
    rendered = source != nullptr ? renderer.render(shifted(*overlay), image)
                                 : renderer.render(shifted(*overlay), image, std::array<float, 4>{0.0F, 0.0F, 0.0F, 1.0F});
  if (renderer.recording() && !renderer.submit()) rendered = false;
  if (!rendered) std::fprintf(stderr, "zwwm: capture into DMA-BUF failed: %s\n", renderer.last_error().c_str());
  return rendered;
}

bool RuntimeBackend::supports_embedded_cursor() const {
  // Capability is known before asynchronous DRM output setup completes.
  return true;
}
namespace {

// The render node clients allocate for, or the primary node without one.
std::optional<dev_t> render_device(int fd) {
  std::optional<dev_t> result;
  drmDevicePtr drm_device = nullptr;
  const bool got_device = drmGetDevice2(fd, 0, &drm_device) == 0 && drm_device != nullptr;
  const bool has_render_node = got_device && (drm_device->available_nodes & (1 << DRM_NODE_RENDER)) != 0 &&
                               drm_device->nodes[DRM_NODE_RENDER] != nullptr;
  struct stat status {};
  if (has_render_node) {
    if (stat(drm_device->nodes[DRM_NODE_RENDER], &status) == 0) result = status.st_rdev;
  } else if (fstat(fd, &status) == 0) {
    result = status.st_rdev;
  }
  if (drm_device != nullptr) drmFreeDevice(&drm_device);
  return result;
}

constexpr std::array<std::uint32_t, 3> kCaptureFormats{DRM_FORMAT_ABGR16161616F, DRM_FORMAT_XBGR2101010,
                                                       DRM_FORMAT_XRGB8888};

// The signal each capture format carries: see zwwm_screencopy_frame_v1.linux_dmabuf.
std::optional<renderer::ColorTransform> capture_encoding(const OutputCapture& capture, std::uint32_t format) {
  if (format == DRM_FORMAT_ABGR16161616F || format == DRM_FORMAT_XBGR16161616F) {
    renderer::ColorTransform linear;
    linear.output = renderer::TransferFunction::linear;
    return linear;
  }
  if (!capture.hdr) return std::nullopt;
  if (format == DRM_FORMAT_XBGR2101010 || format == DRM_FORMAT_ABGR2101010)
    return renderer::output_encoding(capture.reference_luminance, capture.maximum_luminance);
  renderer::ColorTransform tone_mapped;
  tone_mapped.peak = 1.0F;
  return tone_mapped;
}

}  // namespace

void RuntimeBackend::describe_capture(DrmDevice& device, OutputCapture& capture) {
  if (device.capture_formats.empty() && device.renderer != nullptr) {
    device.capture_device = render_device(device.fd);
    for (const std::uint32_t format : kCaptureFormats)
      for (const std::uint64_t modifier : device.renderer->render_dmabuf_modifiers(format))
        device.capture_formats.emplace_back(format, modifier);
  }
  capture.device = device.capture_device;
  capture.dmabuf_formats = device.capture_formats;
}

void RuntimeBackend::publish_dmabuf_importer() {
  if (dmabuf_target_ == nullptr) return;
  // Capture destinations are imported by the GPU that renders into them, whatever it samples.
  std::vector<std::pair<std::uint32_t, std::uint64_t>> capture_formats;
  for (const auto& device : devices_)
    if (device->renderer != nullptr)
      for (const std::uint32_t format : kCaptureFormats)
        for (const std::uint64_t modifier : device->renderer->render_dmabuf_modifiers(format))
          capture_formats.emplace_back(format, modifier);
  dmabuf_target_->set_capture_dmabuf_formats(std::move(capture_formats));
  std::vector<DrmDevice*> candidates;
  for (const auto& device : devices_)
    if (device->renderer != nullptr && !device->renderer->dmabuf_formats().empty()) candidates.push_back(device.get());
  std::sort(candidates.begin(), candidates.end(), [](const auto* left, const auto* right) { return left->path < right->path; });
  for (auto* device : candidates) {
    dmabuf_target_->set_dmabuf_feedback(device->renderer->dmabuf_formats(), render_device(device->fd));
    return;
  }
  dmabuf_target_->set_dmabuf_feedback({}, std::nullopt);
}
void RuntimeBackend::publish_outputs() {
  std::vector<OutputInfo> outputs;
  for (const auto& device : devices_) for (auto& output : device->outputs) {
    output->output.tearing_allowed = config_->output_for(output->output.connector).allow_tearing;
    output->output.async_flips = device->async_flips;
    if (output->output.enabled) outputs.push_back(output->output);
  }
  std::stable_sort(outputs.begin(), outputs.end(), [](const OutputInfo& left, const OutputInfo& right) {
    return left.connector < right.connector;
  });
  std::int64_t right = 0;
  bool positioned = false;
  for (auto& output : outputs) {
    const auto& position = config_->output_for(output.connector).position;
    if (!position) continue;
    output.logical_x = (*position)[0];
    output.logical_y = (*position)[1];
    right = positioned ? std::max(right, std::int64_t{output.logical_x} + output.logical_width)
                       : std::int64_t{output.logical_x} + output.logical_width;
    positioned = true;
  }
  for (auto& output : outputs) {
    if (config_->output_for(output.connector).position) continue;
    output.logical_x = static_cast<std::int32_t>(right);
    output.logical_y = 0;
    right += output.logical_width;
  }
  std::int64_t left = 0, top = 0;
  for (const auto& output : outputs) {
    left = std::min<std::int64_t>(left, output.logical_x);
    top = std::min<std::int64_t>(top, output.logical_y);
  }
  std::int64_t width = 1, height = 1;
  for (auto& output : outputs) {
    output.logical_x = static_cast<std::int32_t>(output.logical_x - left);
    output.logical_y = static_cast<std::int32_t>(output.logical_y - top);
    width = std::max(width, std::int64_t{output.logical_x} + output.logical_width);
    height = std::max(height, std::int64_t{output.logical_y} + output.logical_height);
    for (auto& device : devices_) for (auto& candidate : device->outputs)
      if (candidate->output.id == output.id) {
        candidate->output.logical_x = output.logical_x;
        candidate->output.logical_y = output.logical_y;
      }
  }
  for (std::size_t first = 0; first < outputs.size(); ++first)
    for (std::size_t second = first + 1; second < outputs.size(); ++second) {
      const auto& a = outputs[first];
      const auto& b = outputs[second];
      if (a.logical_x < b.logical_x + static_cast<std::int32_t>(b.logical_width) &&
          b.logical_x < a.logical_x + static_cast<std::int32_t>(a.logical_width) &&
          a.logical_y < b.logical_y + static_cast<std::int32_t>(b.logical_height) &&
          b.logical_y < a.logical_y + static_cast<std::int32_t>(a.logical_height))
        std::fprintf(stderr, "zwwm: outputs %s and %s overlap; check their positions\n",
                     a.connector.c_str(), b.connector.c_str());
    }
  output_width_ = static_cast<std::uint32_t>(std::min<std::int64_t>(width, std::numeric_limits<std::int32_t>::max()));
  output_height_ = static_cast<std::uint32_t>(std::min<std::int64_t>(height, std::numeric_limits<std::int32_t>::max()));
  cursor_x_ = std::clamp(cursor_x_, 0.0, static_cast<double>(output_width_ - 1));
  cursor_y_ = std::clamp(cursor_y_, 0.0, static_cast<double>(output_height_ - 1));
  if (input_target_ != nullptr) input_target_->set_outputs(std::move(outputs));
}
RuntimeBackend::DrmOutput* RuntimeBackend::touch_output() const {
  DrmOutput* selected = nullptr;
  const auto rank = [this](const DrmOutput& output) {
    if (config_->output_for(output.output.connector).touch) return 0;
    const auto& name = output.output.connector;
    if (name.contains("-eDP-") || name.contains("-LVDS-") || name.contains("-DSI-")) return 1;
    return 2;
  };
  for (const auto& device : devices_) for (const auto& output : device->outputs) {
    if (!output->output.enabled) continue;
    if (selected == nullptr || rank(*output) < rank(*selected) ||
        (rank(*output) == rank(*selected) && output->output.connector < selected->output.connector))
      selected = output.get();
  }
  return selected;
}
void RuntimeBackend::present(const ShmBufferView& buffer) {
  if (buffer.capture_only) {
    store_capture_surface(buffer);
    return;
  }
  if (buffer.pixels != nullptr || buffer.dmabuf != nullptr)
    for (auto& device : devices_)
      std::erase_if(device->capture_surfaces, [&](const auto& item) { return item.id == buffer.surface_id; });
  for (auto& device : devices_) for (auto& output_ptr : device->outputs) {
    auto* card = output_ptr.get();
    if (buffer.output && buffer.output != card->output.id) continue;
    if (device->renderer == nullptr || card->scanout.empty()) continue;
    if (buffer.overview_changed) {
      card->overview = buffer.overview;
      card->overview_first_tag = buffer.overview_first_tag;
      card->overview_active_tag = buffer.overview_active_tag;
      card->overview_progress = buffer.overview_progress;
      card->overview_scroll = buffer.overview_scroll;
      continue;
    }
    if (buffer.camera_frame) {
      card->camera_frame_preparing = !buffer.camera_frame_ready;
      if (buffer.camera_frame_ready) repaint(*card);
      continue;
    }
    if (buffer.tag_transition) {
      if (buffer.tag_transition_ready) {
        card->tag_transition_preparing = false;
        card->animations.start_tag_transition(buffer.tag_transition_direction, presentation_time_us(*card));
        repaint(*card);
        continue;
      }
      for (auto& item : card->shm_textures) {
        const auto root = std::find_if(card->shm_textures.begin(), card->shm_textures.end(), [&item](const auto& candidate) { return candidate.id == item.root_id; });
        if (root != card->shm_textures.end() && root->toplevel) {
          item.tag_outgoing = true;
        }
      }
      card->tag_transition_preparing = true;
      continue;
    }
    if (buffer.scene_reset) {
      const auto root_id = buffer.root_surface_id;
      card->animations.remove(root_id);
      for (auto& item : card->shm_textures)
        if (item.root_id == root_id || item.id == root_id) item.removed = true;
      if (!card->camera_frame_preparing) repaint(*card);
      continue;
    }
    auto surface = std::find_if(card->shm_textures.begin(), card->shm_textures.end(), [&buffer](const auto& item) {
      return item.id == buffer.surface_id;
    });
    if (buffer.pixels == nullptr && buffer.dmabuf == nullptr) {
      if (surface != card->shm_textures.end() && surface->removed) continue;
      if (buffer.toplevel && buffer.assigned_content_width > 0 && buffer.assigned_content_height > 0) {
        DrmOutput::ShmTexture updated = surface == card->shm_textures.end() ? DrmOutput::ShmTexture{} : std::move(*surface);
        const bool retain_content = surface != card->shm_textures.end() && updated.texture != nullptr;
        const bool closing = retain_content && buffer.unmapped;
        updated.id = buffer.surface_id;
        updated.root_id = buffer.root_surface_id;
        updated.assigned_tile_x = buffer.assigned_tile_x; updated.assigned_tile_y = buffer.assigned_tile_y;
        updated.assigned_tile_width = buffer.assigned_tile_width; updated.assigned_tile_height = buffer.assigned_tile_height;
        updated.assigned_content_x = buffer.assigned_content_x; updated.assigned_content_y = buffer.assigned_content_y;
        updated.assigned_content_width = buffer.assigned_content_width; updated.assigned_content_height = buffer.assigned_content_height;
        if (!retain_content) {
          updated.width = buffer.assigned_content_width;
          updated.height = buffer.assigned_content_height;
        }
        updated.x = buffer.x;
         updated.y = buffer.y;
         if (!retain_content) {
           updated.geometry_x = buffer.window_geometry_x;
           updated.geometry_y = buffer.window_geometry_y;
           updated.geometry_width = buffer.window_geometry_width;
           updated.geometry_height = buffer.window_geometry_height;
         }
        updated.stack_index = buffer.stack_index;
        updated.scene_order = buffer.scene_order;
        updated.background_blur_radius = buffer.background_blur_radius;
        updated.glass = buffer.glass;
        updated.toplevel = true;
        updated.overview_tag = buffer.overview_tag;
        updated.popup = buffer.popup;
        updated.focused = buffer.focused;
        updated.fullscreen = buffer.fullscreen;
        updated.compositor_opacity = buffer.compositor_opacity;
        updated.window_shader = buffer.window_shader;
        updated.border_shader = buffer.border_shader;
        if (!retain_content) updated.content_ready = buffer.content_ready;
        updated.removed = closing; updated.tag_outgoing = false;
        updated.suppress_geometry_animation = buffer.suppress_geometry_animation;
        updated.track_geometry_animation = buffer.track_geometry_animation;
        updated.scale_close_reflow = buffer.scale_close_reflow;
        updated.camera_motion = buffer.camera_motion;
        updated.restore_scene = buffer.restore_scene;
        updated.camera_scale = buffer.camera_scale;
        updated.camera_center_x = buffer.camera_center_x;
        updated.camera_center_y = buffer.camera_center_y;
        updated.camera_offset_x = buffer.camera_offset_x;
        updated.camera_offset_y = buffer.camera_offset_y;
        updated.camera_world_x = buffer.camera_world_x;
        updated.camera_world_y = buffer.camera_world_y;
        updated.canvas_camera = buffer.canvas_camera;
        if (!retain_content) {
          updated.texture.reset();
          updated.owns_texture = false;
          updated.pixels.clear();
        }
        if (surface == card->shm_textures.end()) card->shm_textures.push_back(std::move(updated)); else *surface = std::move(updated);
        if (closing) {
          for (auto& item : card->shm_textures) if (item.root_id == buffer.surface_id) {
            if (item.texture != nullptr && !item.owns_texture) {
              item.texture = device->renderer->snapshot(item.texture);
              item.owns_texture = item.texture != nullptr;
              device->dmabuf_textures.erase(item.id);
            }
            item.content_ready = true;
            item.removed = true;
          }
        }
      } else if (surface != card->shm_textures.end()) {
        const auto retained_root = std::find_if(card->shm_textures.begin(), card->shm_textures.end(),
                                                [&](const auto& item) { return item.id == surface->root_id; });
        if (surface->tag_outgoing || (retained_root != card->shm_textures.end() && retained_root->removed)) {
          // Keep this scene intact until the output-level slide completes.
        } else if (surface->toplevel && config_->animations.enabled && config_->animations.close) {
          for (auto& item : card->shm_textures) if (item.root_id == surface->id) {
            if (item.texture != nullptr && !item.owns_texture) {
              item.texture = device->renderer->snapshot(item.texture);
              item.owns_texture = item.texture != nullptr;
              device->dmabuf_textures.erase(item.id);
            }
            item.removed = true;
          }
        } else {
          card->shm_textures.erase(surface);
        }
      }
      if (!card->tag_transition_preparing && !card->camera_frame_preparing) repaint(*card);
      continue;
    }
    if (buffer.width <= 0 || buffer.height <= 0 || buffer.width > std::numeric_limits<std::int32_t>::max() / 4 ||
        (buffer.pixels != nullptr &&
         ((buffer.format != protocol::WL_SHM_FORMAT_ARGB8888 && buffer.format != protocol::WL_SHM_FORMAT_XRGB8888) ||
          buffer.stride < buffer.width * 4))) {
      continue;
    }
    DrmOutput::ShmTexture updated = surface == card->shm_textures.end() ? DrmOutput::ShmTexture{} : std::move(*surface);
    if (buffer.pixels != nullptr) device->dmabuf_textures.erase(buffer.surface_id);
    const bool resized = updated.buffer_width != buffer.width || updated.buffer_height != buffer.height;
    const bool full_upload = buffer.pixels != nullptr && (resized || updated.pixels.empty() || updated.texture == nullptr ||
        !updated.owns_texture || updated.shm_generation != buffer.buffer_generation);
    updated.id = buffer.surface_id;
    updated.root_id = buffer.root_surface_id;
    updated.assigned_tile_x = buffer.assigned_tile_x; updated.assigned_tile_y = buffer.assigned_tile_y;
    updated.assigned_tile_width = buffer.assigned_tile_width; updated.assigned_tile_height = buffer.assigned_tile_height;
    updated.assigned_content_x = buffer.assigned_content_x; updated.assigned_content_y = buffer.assigned_content_y;
    updated.assigned_content_width = buffer.assigned_content_width; updated.assigned_content_height = buffer.assigned_content_height;
    updated.width = buffer.logical_width;
    updated.height = buffer.logical_height;
    updated.buffer_width = buffer.width;
    updated.buffer_height = buffer.height;
    updated.source_left = buffer.source_left; updated.source_top = buffer.source_top;
    updated.source_right = buffer.source_right; updated.source_bottom = buffer.source_bottom;
    updated.x = buffer.x;
    updated.y = buffer.y;
    updated.geometry_x = buffer.window_geometry_x;
    updated.geometry_y = buffer.window_geometry_y;
    updated.geometry_width = buffer.window_geometry_width;
    updated.geometry_height = buffer.window_geometry_height;
    updated.format = buffer.format;
    updated.stack_index = buffer.stack_index;
    updated.scene_order = buffer.scene_order;
    updated.scene_rank = buffer.scene_rank; updated.layer_priority = buffer.layer_priority;
    updated.root_order = buffer.root_order; updated.tree_order = buffer.tree_order;
    updated.compositor_opacity = buffer.compositor_opacity;
    updated.background_blur_radius = buffer.background_blur_radius;
    updated.background_blur_ignore_alpha = buffer.background_blur_ignore_alpha;
    updated.glass = buffer.glass;
    updated.layer_surface = buffer.layer_surface;
    updated.toplevel = buffer.toplevel;
    updated.overview_tag = buffer.overview_tag;
    updated.popup = buffer.popup;
    updated.fullscreen = buffer.fullscreen;
    updated.suppress_geometry_animation = buffer.suppress_geometry_animation;
    updated.track_geometry_animation = buffer.track_geometry_animation;
    updated.scale_close_reflow = buffer.scale_close_reflow;
    updated.camera_motion = buffer.camera_motion;
    updated.restore_scene = buffer.restore_scene;
    updated.camera_scale = buffer.camera_scale;
    updated.camera_center_x = buffer.camera_center_x;
    updated.camera_center_y = buffer.camera_center_y;
    updated.camera_offset_x = buffer.camera_offset_x;
    updated.camera_offset_y = buffer.camera_offset_y;
    updated.camera_world_x = buffer.camera_world_x;
    updated.camera_world_y = buffer.camera_world_y;
    updated.canvas_camera = buffer.canvas_camera;
    updated.focused = buffer.focused;
    updated.window_shader = buffer.window_shader;
    updated.border_shader = buffer.border_shader;
    updated.image_description = buffer.image_description;
    updated.tearing = buffer.tearing;
    updated.opaque = buffer.opaque;
    updated.content_ready = buffer.content_ready;
    updated.removed = false; updated.tag_outgoing = false;
    if (buffer.pixels != nullptr && (resized || updated.pixels.empty())) updated.pixels.resize(static_cast<std::size_t>(buffer.width) * buffer.height);
    const int left = std::clamp(full_upload ? 0 : buffer.damage_x, 0, buffer.width);
    const int top = std::clamp(full_upload ? 0 : buffer.damage_y, 0, buffer.height);
    const int right = std::clamp(full_upload ? buffer.width : buffer.damage_x + buffer.damage_width, left, buffer.width);
    const int bottom = std::clamp(full_upload ? buffer.height : buffer.damage_y + buffer.damage_height, top, buffer.height);
    for (int y = top; buffer.pixels != nullptr && y < bottom; ++y) {
      std::memcpy(updated.pixels.data() + static_cast<std::size_t>(y) * buffer.width + left,
                  buffer.pixels + static_cast<std::size_t>(y) * buffer.stride + left * sizeof(std::uint32_t),
                  static_cast<std::size_t>(right - left) * sizeof(std::uint32_t));
      if (buffer.format == protocol::WL_SHM_FORMAT_XRGB8888) {
        auto* row = updated.pixels.data() + static_cast<std::size_t>(y) * buffer.width;
        for (int x = left; x < right; ++x) row[x] |= 0xff000000U;
      }
    }
    if (buffer.pixels != nullptr) {
      updated.shm_generation = buffer.buffer_generation;
      if (full_upload || (right > left && bottom > top)) {
        if (!updated.owns_texture) updated.texture.reset();
        const std::optional<renderer::Rect> damage = full_upload ? std::nullopt : std::optional<renderer::Rect>{
            {{left, top}, {static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top)}}};
        auto uploaded = device->renderer->upload(updated.texture, updated.pixels.data(),
                                                 static_cast<std::uint32_t>(updated.buffer_width),
                                                 static_cast<std::uint32_t>(updated.buffer_height),
                                                 static_cast<std::uint32_t>(updated.buffer_width), damage);
        if (uploaded == nullptr)
          std::fprintf(stderr, "zwwm: DRM %s: shm upload failed for surface %llu: %s\n", device->path.c_str(),
                       static_cast<unsigned long long>(buffer.surface_id), device->renderer->last_error().c_str());
        updated.texture = std::move(uploaded);
        updated.owns_texture = updated.texture != nullptr;
      }
    } else {
      auto& imported = device->dmabuf_textures[buffer.surface_id];
      if (imported.generation != buffer.buffer_generation) {
        imported = DrmDevice::DmabufTexture{};
        imported.generation = buffer.buffer_generation;
        imported.texture = device->renderer->import_dmabuf(*buffer.dmabuf);
        imported.failed = imported.texture == nullptr;
        if (imported.failed) {
          std::fprintf(stderr, "zwwm: DRM %s: DMA-BUF import failed for surface %llu generation %llu: %s; skipping it on this device\n",
                       device->path.c_str(), static_cast<unsigned long long>(buffer.surface_id),
                       static_cast<unsigned long long>(buffer.buffer_generation),
                       device->renderer->last_error().c_str());
        }
      }
      updated.texture = imported.texture;
      updated.owns_texture = false;
      updated.pixels.clear();
      updated.dmabuf = *buffer.dmabuf;
      updated.buffer_id = buffer.buffer_id;
    }
    if (buffer.pixels != nullptr) {
      updated.dmabuf.reset();
      updated.buffer_id = 0;
    }
    if (surface == card->shm_textures.end()) card->shm_textures.push_back(std::move(updated)); else *surface = std::move(updated);
    std::stable_sort(card->shm_textures.begin(), card->shm_textures.end(), [](const auto& left, const auto& right) {
      return std::tie(left.scene_rank, left.layer_priority, left.root_order, left.tree_order) <
             std::tie(right.scene_rank, right.layer_priority, right.root_order, right.tree_order);
    });
    if (!card->tag_transition_preparing && !card->camera_frame_preparing) repaint(*card);
  }
  if (buffer.pixels == nullptr && buffer.dmabuf == nullptr && !buffer.toplevel) {
    for (auto& device : devices_) {
      const auto imported = device->dmabuf_textures.find(buffer.surface_id);
      if (imported == device->dmabuf_textures.end()) continue;
      const auto retained_by_transition = [&](const auto& outputs) {
        return std::any_of(outputs.begin(), outputs.end(), [&](const auto& output) {
          return std::any_of(output->shm_textures.begin(), output->shm_textures.end(),
                             [&](const auto& surface) {
                               return surface.id == buffer.surface_id && (surface.tag_outgoing || surface.removed);
                             });
        });
      };
      if (retained_by_transition(device->outputs) || retained_by_transition(device->retired_outputs)) continue;
      device->dmabuf_textures.erase(imported);
    }
  }
}

int RuntimeBackend::on_seat_fd(int, std::uint32_t, void* data) {
  static_cast<RuntimeBackend*>(data)->dispatch_seat();
  return 0;
}

int RuntimeBackend::on_udev_fd(int, std::uint32_t, void* data) {
  static_cast<RuntimeBackend*>(data)->dispatch_udev();
  return 0;
}

int RuntimeBackend::on_libinput_fd(int, std::uint32_t, void* data) {
  static_cast<RuntimeBackend*>(data)->dispatch_libinput();
  return 0;
}

int RuntimeBackend::on_drm_fd(int, std::uint32_t, void* data) {
  auto* device = static_cast<DrmDevice*>(data);
  device->backend->dispatch_drm(*device);
  return 0;
}

void RuntimeBackend::enable_seat(libseat*, void* data) {
  auto* backend = static_cast<RuntimeBackend*>(data);
  std::fprintf(stderr, "zwwm: direct backend: seat activated, discovering DRM outputs\n");
  if (backend->libinput_ != nullptr && backend->libinput_suspended_) {
    if (libinput_resume(backend->libinput_) == 0) {
      backend->libinput_suspended_ = false;
    } else {
      backend->last_error_ = "libinput could not resume after seat activation";
    }
  }
  backend->active_ = true;
  backend->resume_drm_devices();
  if (backend->udev_ != nullptr) backend->probe_outputs();
}

void RuntimeBackend::disable_seat(libseat* seat, void* data) {
  auto* backend = static_cast<RuntimeBackend*>(data);
  backend->active_ = false;
  backend->left_control_pressed_ = false;
  backend->right_control_pressed_ = false;
  backend->left_alt_pressed_ = false;
  backend->right_alt_pressed_ = false;
  backend->consumed_vt_key_ = 0;
  backend->touch_outputs_.clear();
  if (backend->input_target_ != nullptr) backend->input_target_->input_reset(true);
  if (backend->libinput_ != nullptr && !backend->libinput_suspended_) {
    libinput_suspend(backend->libinput_);
    backend->libinput_suspended_ = true;
  }
  backend->suspend_drm_devices();
  libseat_disable_seat(seat);
}

int RuntimeBackend::open_restricted(const char* path, int flags, void* data) {
  return static_cast<RuntimeBackend*>(data)->open_device(path, flags);
}

void RuntimeBackend::close_restricted(int fd, void* data) { static_cast<RuntimeBackend*>(data)->close_device(fd); }

void RuntimeBackend::dispatch_seat() {
  if (libseat_dispatch(seat_, 0) < 0) {
    last_error_ = "libseat event dispatch failed";
  }
}

void RuntimeBackend::dispatch_udev() {
  while (udev_device* device = udev_monitor_receive_device(udev_monitor_)) {
    const char* path = udev_device_get_devnode(device);
    const char* action = udev_device_get_action(device);
    if (action != nullptr) {
      udev_device* parent = is_drm_card(path) ? nullptr :
          udev_device_get_parent_with_subsystem_devtype(device, "drm", "drm_minor");
      const char* card_path = is_drm_card(path) ? path : parent == nullptr ? nullptr : udev_device_get_devnode(parent);
      const auto rescan = [&] {
        const auto drm_device = std::find_if(devices_.begin(), devices_.end(), [card_path](const auto& item) {
          return item->path == card_path;
        });
        if (drm_device == devices_.end()) { add_drm_device(card_path); return; }
        rescan_drm_device(**drm_device);
        publish_outputs();
        publish_dmabuf_importer();
        for (auto& output : (*drm_device)->outputs) repaint(*output);
      };
      if (std::strcmp(action, "add") == 0 && active_ && is_drm_card(card_path) && is_drm_card(path)) {
        add_drm_device(card_path);
      } else if (std::strcmp(action, "remove") == 0 && is_drm_card(card_path) && is_drm_card(path)) {
        remove_drm_device(card_path);
      } else if (active_ && is_drm_card(card_path) &&
                 (std::strcmp(action, "add") == 0 || std::strcmp(action, "remove") == 0 ||
                  std::strcmp(action, "change") == 0)) rescan();
      else if (active_ && !is_drm_card(card_path) &&
               (std::strcmp(action, "add") == 0 || std::strcmp(action, "remove") == 0 ||
                std::strcmp(action, "change") == 0)) {
        for (auto& drm_device : devices_) rescan_drm_device(*drm_device);
        publish_outputs();
        publish_dmabuf_importer();
        for (auto& drm_device : devices_) for (auto& output : drm_device->outputs) repaint(*output);
      }
    }
    udev_device_unref(device);
  }
}

void RuntimeBackend::dispatch_libinput() {
  if (libinput_dispatch(libinput_) != 0) {
    last_error_ = "libinput event dispatch failed";
    return;
  }
  while (libinput_event* event = libinput_get_event(libinput_)) {
    if (input_target_ != nullptr) {
      const auto type = libinput_event_get_type(event);
      if (type == LIBINPUT_EVENT_POINTER_MOTION) {
        auto* pointer = libinput_event_get_pointer_event(event);
        const double relative_dx = libinput_event_pointer_get_dx(pointer);
        const double relative_dy = libinput_event_pointer_get_dy(pointer);
        const double relative_dx_unaccelerated = libinput_event_pointer_get_dx_unaccelerated(pointer);
        const double relative_dy_unaccelerated = libinput_event_pointer_get_dy_unaccelerated(pointer);
        const OutputConfig* pointer_config = &config_->output;
        for (const auto& device : devices_) for (const auto& output : device->outputs) {
          if (cursor_x_ >= output->output.logical_x && cursor_y_ >= output->output.logical_y &&
              cursor_x_ < output->output.logical_x + output->output.logical_width &&
              cursor_y_ < output->output.logical_y + output->output.logical_height)
            pointer_config = &config_->output_for(output->output.connector);
        }
        double dx = relative_dx * 1000.0 / pointer_config->scale_per_mille;
        double dy = relative_dy * 1000.0 / pointer_config->scale_per_mille;
        double dx_unaccelerated = relative_dx_unaccelerated * 1000.0 / pointer_config->scale_per_mille;
        double dy_unaccelerated = relative_dy_unaccelerated * 1000.0 / pointer_config->scale_per_mille;
        const auto transform_delta = [pointer_config](double& x, double& y) {
          if (pointer_config->transform == OutputTransform::rotate_90) { const double next = y; y = -x; x = next; }
          else if (pointer_config->transform == OutputTransform::rotate_180) { x = -x; y = -y; }
          else if (pointer_config->transform == OutputTransform::rotate_270) { const double next = -y; y = x; x = next; }
        };
        transform_delta(dx, dy);
        transform_delta(dx_unaccelerated, dy_unaccelerated);
        input_target_->pointer_relative_motion(libinput_event_pointer_get_time_usec(pointer), relative_dx, relative_dy,
                                               relative_dx_unaccelerated, relative_dy_unaccelerated);
        const bool panning = input_target_->pointer_pan_motion(dx, dy);
        if (!panning) {
          cursor_x_ = std::clamp(cursor_x_ + dx, 0.0, static_cast<double>(output_width_ - 1));
          cursor_y_ = std::clamp(cursor_y_ + dy, 0.0, static_cast<double>(output_height_ - 1));
        }
        const bool inside = std::any_of(devices_.begin(), devices_.end(), [&](const auto& device) {
          return std::any_of(device->outputs.begin(), device->outputs.end(), [&](const auto& card) {
          const auto& output = card->output;
          return cursor_x_ >= output.logical_x && cursor_y_ >= output.logical_y &&
                 cursor_x_ < output.logical_x + output.logical_width &&
                 cursor_y_ < output.logical_y + output.logical_height;
          });
        });
        std::vector<DrmOutput*> outputs;
        for (auto& device : devices_) for (auto& output : device->outputs) outputs.push_back(output.get());
        if (!inside && !outputs.empty()) {
          const auto nearest = std::min_element(outputs.begin(), outputs.end(), [&](const auto* left, const auto* right) {
            const auto distance = [&](const auto& card) {
              const auto& output = card->output;
              const double x = std::clamp(cursor_x_, static_cast<double>(output.logical_x),
                                          static_cast<double>(output.logical_x + output.logical_width - 1));
              const double y = std::clamp(cursor_y_, static_cast<double>(output.logical_y),
                                          static_cast<double>(output.logical_y + output.logical_height - 1));
              return std::abs(cursor_x_ - x) + std::abs(cursor_y_ - y);
            };
            return distance(left) < distance(right);
          });
          const auto& output = (*nearest)->output;
          cursor_x_ = std::clamp(cursor_x_, static_cast<double>(output.logical_x),
                                 static_cast<double>(output.logical_x + output.logical_width - 1));
          cursor_y_ = std::clamp(cursor_y_, static_cast<double>(output.logical_y),
                                 static_cast<double>(output.logical_y + output.logical_height - 1));
        }
        if (!panning)
          input_target_->pointer_motion_global(libinput_event_pointer_get_time(pointer), static_cast<std::int32_t>(std::lround(cursor_x_)), static_cast<std::int32_t>(std::lround(cursor_y_)));
        for (auto& device : devices_) for (auto& output : device->outputs) repaint(*output);
      } else if (type == LIBINPUT_EVENT_POINTER_MOTION_ABSOLUTE) {
        auto* pointer = libinput_event_get_pointer_event(event);
        if (const auto* target = touch_output(); target != nullptr) {
          const auto& info = target->output;
          const renderer::Point physical{
              std::clamp(static_cast<std::int32_t>(libinput_event_pointer_get_absolute_x_transformed(pointer, info.physical_width)),
                         0, static_cast<std::int32_t>(info.physical_width) - 1),
              std::clamp(static_cast<std::int32_t>(libinput_event_pointer_get_absolute_y_transformed(pointer, info.physical_height)),
                         0, static_cast<std::int32_t>(info.physical_height) - 1)};
          const auto logical = config_->output_for(info.connector).physical_to_logical(
              physical, {info.physical_width, info.physical_height});
          cursor_x_ = std::clamp(static_cast<double>(info.logical_x + logical.x), 0.0, static_cast<double>(output_width_ - 1));
          cursor_y_ = std::clamp(static_cast<double>(info.logical_y + logical.y), 0.0, static_cast<double>(output_height_ - 1));
          input_target_->pointer_motion_global(libinput_event_pointer_get_time(pointer), static_cast<std::int32_t>(std::lround(cursor_x_)), static_cast<std::int32_t>(std::lround(cursor_y_)));
          for (auto& device : devices_) for (auto& output : device->outputs) repaint(*output);
        }
      } else if (type == LIBINPUT_EVENT_TOUCH_FRAME) {
        input_target_->touch_frame();
      } else if (type == LIBINPUT_EVENT_TOUCH_CANCEL) {
        input_target_->touch_cancel();
        touch_outputs_.clear();
      } else if (type == LIBINPUT_EVENT_TOUCH_UP) {
        auto* touch = libinput_event_get_touch_event(event);
        const auto slot = libinput_event_touch_get_seat_slot(touch);
        input_target_->touch_up(libinput_event_touch_get_time(touch), slot);
        touch_outputs_.erase(slot);
      } else if (type == LIBINPUT_EVENT_TOUCH_DOWN || type == LIBINPUT_EVENT_TOUCH_MOTION) {
        auto* touch = libinput_event_get_touch_event(event);
        const auto slot = libinput_event_touch_get_seat_slot(touch);
        DrmOutput* selected = nullptr;
        const auto assigned = touch_outputs_.find(slot);
        if (assigned != touch_outputs_.end()) {
          for (const auto& device : devices_) for (const auto& output : device->outputs)
            if (output->output.id == assigned->second) selected = output.get();
        } else if (type == LIBINPUT_EVENT_TOUCH_DOWN) {
          selected = touch_output();
        }
        if (selected != nullptr) {
          const auto& info = selected->output;
          const renderer::Point physical{
              std::clamp(static_cast<std::int32_t>(std::lround(
                  libinput_event_touch_get_x_transformed(touch, info.physical_width))),
                  0, static_cast<std::int32_t>(info.physical_width) - 1),
              std::clamp(static_cast<std::int32_t>(std::lround(
                  libinput_event_touch_get_y_transformed(touch, info.physical_height))),
                  0, static_cast<std::int32_t>(info.physical_height) - 1)};
          const auto logical = config_->output_for(info.connector).physical_to_logical(
              physical, {info.physical_width, info.physical_height});
          const auto time = libinput_event_touch_get_time(touch);
          if (type == LIBINPUT_EVENT_TOUCH_DOWN) {
            touch_outputs_[slot] = info.id;
            input_target_->touch_down(time, slot, info.logical_x + logical.x, info.logical_y + logical.y);
          } else input_target_->touch_motion(time, slot, info.logical_x + logical.x, info.logical_y + logical.y);
        } else if (assigned != touch_outputs_.end()) {
          input_target_->touch_cancel();
          touch_outputs_.clear();
        }
      } else if (type == LIBINPUT_EVENT_POINTER_BUTTON) {
        auto* pointer = libinput_event_get_pointer_event(event);
        input_target_->pointer_button(libinput_event_pointer_get_time(pointer),
                                      libinput_event_pointer_get_button(pointer),
                                      libinput_event_pointer_get_button_state(pointer) == LIBINPUT_BUTTON_STATE_PRESSED
                                          ? protocol::WL_POINTER_BUTTON_STATE_PRESSED
                                          : protocol::WL_POINTER_BUTTON_STATE_RELEASED);
      } else if (type == LIBINPUT_EVENT_POINTER_AXIS) {
        auto* pointer = libinput_event_get_pointer_event(event);
        const auto source = libinput_event_pointer_get_axis_source(pointer);
        const auto wayland_source =
            source == LIBINPUT_POINTER_AXIS_SOURCE_FINGER       ? protocol::WL_POINTER_AXIS_SOURCE_FINGER
            : source == LIBINPUT_POINTER_AXIS_SOURCE_CONTINUOUS ? protocol::WL_POINTER_AXIS_SOURCE_CONTINUOUS
            : source == LIBINPUT_POINTER_AXIS_SOURCE_WHEEL_TILT ? protocol::WL_POINTER_AXIS_SOURCE_WHEEL_TILT
                                                                : protocol::WL_POINTER_AXIS_SOURCE_WHEEL;
        for (const auto axis : {LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL}) {
          if (!libinput_event_pointer_has_axis(pointer, axis)) continue;
          const auto wl_axis = axis == LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL ? protocol::WL_POINTER_AXIS_VERTICAL_SCROLL : protocol::WL_POINTER_AXIS_HORIZONTAL_SCROLL;
          const auto value = libinput_event_pointer_get_axis_value(pointer, axis);
          const auto discrete = libinput_event_pointer_get_axis_value_discrete(pointer, axis);
          const auto value120 = discrete * 120;
          input_target_->pointer_axis(libinput_event_pointer_get_time(pointer), wl_axis, value, wayland_source, discrete, value120, value == 0.0);
        }
      } else if (gesture_observer_ != nullptr &&
                 (type == LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN ||
                  type == LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE ||
                  type == LIBINPUT_EVENT_GESTURE_SWIPE_END ||
                  type == LIBINPUT_EVENT_GESTURE_PINCH_BEGIN ||
                  type == LIBINPUT_EVENT_GESTURE_PINCH_UPDATE ||
                  type == LIBINPUT_EVENT_GESTURE_PINCH_END ||
                  type == LIBINPUT_EVENT_GESTURE_HOLD_BEGIN ||
                  type == LIBINPUT_EVENT_GESTURE_HOLD_END)) {
        auto* gesture = libinput_event_get_gesture_event(event);
        ZwwmPluginGesture input{};
        input.kind = type == LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN ||
                     type == LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE ||
                     type == LIBINPUT_EVENT_GESTURE_SWIPE_END ? ZwwmGestureKind::swipe :
                     type == LIBINPUT_EVENT_GESTURE_PINCH_BEGIN ||
                     type == LIBINPUT_EVENT_GESTURE_PINCH_UPDATE ||
                     type == LIBINPUT_EVENT_GESTURE_PINCH_END ? ZwwmGestureKind::pinch :
                     ZwwmGestureKind::hold;
        input.phase = type == LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN ||
                      type == LIBINPUT_EVENT_GESTURE_PINCH_BEGIN ||
                      type == LIBINPUT_EVENT_GESTURE_HOLD_BEGIN ? ZwwmGesturePhase::begin :
                      type == LIBINPUT_EVENT_GESTURE_SWIPE_END ||
                      type == LIBINPUT_EVENT_GESTURE_PINCH_END ||
                      type == LIBINPUT_EVENT_GESTURE_HOLD_END ? ZwwmGesturePhase::end :
                      ZwwmGesturePhase::update;
        input.fingers = libinput_event_gesture_get_finger_count(gesture);
        input.time_usec = libinput_event_gesture_get_time_usec(gesture);
        input.scale = 1.0;
        input.output = "";
        input.device = libinput_device_get_sysname(libinput_event_get_device(event));
        const OutputConfig* output_config = &config_->output;
        for (const auto& device : devices_) for (const auto& output : device->outputs) {
          const auto& info = output->output;
          if (cursor_x_ >= info.logical_x && cursor_y_ >= info.logical_y &&
              cursor_x_ < info.logical_x + info.logical_width &&
              cursor_y_ < info.logical_y + info.logical_height) {
            input.output = info.connector.c_str();
            output_config = &config_->output_for(info.connector);
          }
        }
        if (input.phase == ZwwmGesturePhase::update) {
          input.dx = libinput_event_gesture_get_dx(gesture) * 1000.0 / output_config->scale_per_mille;
          input.dy = libinput_event_gesture_get_dy(gesture) * 1000.0 / output_config->scale_per_mille;
          if (output_config->transform == OutputTransform::rotate_90) {
            const double x = input.dy; input.dy = -input.dx; input.dx = x;
          } else if (output_config->transform == OutputTransform::rotate_180) {
            input.dx = -input.dx; input.dy = -input.dy;
          } else if (output_config->transform == OutputTransform::rotate_270) {
            const double x = -input.dy; input.dy = input.dx; input.dx = x;
          }
          if (input.kind == ZwwmGestureKind::pinch) {
            input.scale = libinput_event_gesture_get_scale(gesture);
            input.angle_delta = libinput_event_gesture_get_angle_delta(gesture);
          }
        }
        if (input.phase == ZwwmGesturePhase::end)
          input.cancelled = libinput_event_gesture_get_cancelled(gesture) != 0;
        gesture_observer_(gesture_data_, input);
      } else if (type == LIBINPUT_EVENT_KEYBOARD_KEY) {
        auto* keyboard = libinput_event_get_keyboard_event(event);
        const auto key = libinput_event_keyboard_get_key(keyboard);
        const bool pressed = libinput_event_keyboard_get_key_state(keyboard) == LIBINPUT_KEY_STATE_PRESSED;
        if (key == KEY_LEFTCTRL) left_control_pressed_ = pressed;
        else if (key == KEY_RIGHTCTRL) right_control_pressed_ = pressed;
        else if (key == KEY_LEFTALT) left_alt_pressed_ = pressed;
        else if (key == KEY_RIGHTALT) right_alt_pressed_ = pressed;

        bool consumed = key == consumed_vt_key_;
        if (consumed && !pressed) consumed_vt_key_ = 0;
        if (!consumed && pressed && (left_control_pressed_ || right_control_pressed_) &&
            (left_alt_pressed_ || right_alt_pressed_)) {
          int vt = 0;
          if (key >= KEY_F1 && key <= KEY_F12) vt = static_cast<int>(key - KEY_F1 + 1);
          else if (key >= KEY_1 && key <= KEY_9) vt = static_cast<int>(key - KEY_1 + 1);
          else if (key == KEY_0) vt = 10;
          if (vt != 0 && libseat_switch_session(seat_, vt) == 0) {
            consumed_vt_key_ = key;
            consumed = true;
          }
        }
        if (!consumed)
          input_target_->keyboard_key(libinput_event_keyboard_get_time(keyboard), key,
                                      pressed ? protocol::WL_KEYBOARD_KEY_STATE_PRESSED : protocol::WL_KEYBOARD_KEY_STATE_RELEASED);
      }
    }
    libinput_event_destroy(event);
  }
}

void RuntimeBackend::dispatch_drm(DrmDevice& device) {
  drmEventContext events{};
  events.version = DRM_EVENT_CONTEXT_VERSION;
  events.page_flip_handler = [](int, unsigned int, unsigned int sec, unsigned int usec, void* data) {
    auto* output = static_cast<DrmOutput*>(data);
    output->last_vblank_us = std::uint64_t{sec} * 1000000U + usec;
    output->device->backend->page_flip_complete(*output);
  };
  if (drmHandleEvent(device.fd, &events) != 0) {
    std::fprintf(stderr, "zwwm: failed to dispatch DRM event for %s\n", device.path.c_str());
  }
}

// Vblank after the one that just completed a flip, 0 when the timing is unknown.
std::uint64_t RuntimeBackend::next_vblank_us(const DrmOutput& card) {
  const auto millihz = card.output.refresh_millihz;
  if (card.last_vblank_us == 0 || millihz == 0) return 0;
  return card.last_vblank_us + 1000000000ULL / millihz;
}

// A frame rendered now is shown at the next vblank; animating to that instant keeps steps even.
std::uint64_t RuntimeBackend::presentation_time_us(const DrmOutput& card) {
  const auto now = monotonic_us();
  const auto millihz = card.output.refresh_millihz;
  if (card.last_vblank_us == 0 || millihz == 0 || card.last_vblank_us > now ||
      now - card.last_vblank_us > 1000000U) return now;
  const std::uint64_t period = 1000000000ULL / millihz;
  if (period == 0) return now;
  return card.last_vblank_us + ((now - card.last_vblank_us) / period + 1) * period;
}

void RuntimeBackend::repaint(DrmOutput& card) {
  if (!active_ || card.retired || card.powered_off) return;
  if (card.camera_frame_preparing || card.tag_transition_preparing || card.device->rescan_pending) {
    card.needs_repaint = true;
    return;
  }
  auto& device = *card.device;
  const auto& output_config = config_->output_for(card.output.connector);
  if (card.flip_pending) { card.needs_repaint = true; return; }
  if (card.crtc_id == 0 || card.connector_id == 0 || card.scanout.empty() || device.renderer == nullptr) return;
  card.tearing_result = {};
  renderer::FramePlan frame;
  frame.draw_background = true;
  frame.damage.push_back({{0, 0}, {static_cast<std::uint32_t>(card.mode.hdisplay), static_cast<std::uint32_t>(card.mode.vdisplay)}});
  const renderer::Size physical{static_cast<std::uint32_t>(card.mode.hdisplay), static_cast<std::uint32_t>(card.mode.vdisplay)};
  const std::uint64_t now = presentation_time_us(card);
  frame.shader_time = static_cast<float>(now % 1000000000U) / 1000000.0F;
  frame.overview_backdrop = card.overview;
  frame.overview_backdrop_opacity = static_cast<float>(card.overview_progress);
  frame.overview_backdrop_blur_radius = config_->overview_backdrop_blur_radius;
  frame.overview_backdrop_blur_passes = config_->overview_backdrop_blur_passes;
  if (card.overview) backend_scene::overview_scenes(frame,
      {{card.output.logical_x, card.output.logical_y}, {card.output.logical_width, card.output.logical_height}},
      card.overview_scroll, card.overview_active_tag, card.overview_progress, config_->background_shader, config_->overview_scene_radius,
      config_->overview_stack_master, config_->overview_master_ratio / 100.0);
  const auto tag = card.overview ? std::nullopt : card.animations.tag_transition(now);
  if (!tag) {
    for (auto& surface : card.shm_textures) {
      if (!surface.tag_outgoing) continue;
      card.animations.remove(surface.root_id);
      surface.removed = true;
    }
  }
  std::vector<AnimationTarget> animation_targets;
  animation_targets.reserve(card.shm_textures.size());
  for (const auto& surface : card.shm_textures) {
    const auto bounds = assigned_tile(surface);
    const renderer::Rect viewport{{card.output.logical_x, card.output.logical_y},
                                  {card.output.logical_width, card.output.logical_height}};
    if (tag && surface.toplevel && !backend_scene::intersects(bounds, viewport)) {
      card.animations.remove(surface.id);
      continue;
    }
    if (surface.toplevel && !surface.removed && surface.content_ready && surface.texture != nullptr)
      animation_targets.push_back(
          {surface.id, bounds, !surface.suppress_geometry_animation,
            !surface.restore_scene && (!tag || surface.tag_outgoing), surface.track_geometry_animation,
            surface.camera_motion || surface.restore_scene, surface.scale_close_reflow});
  }
  card.animations.update(animation_targets, now);
  for (auto& surface : card.shm_textures) {
    surface.track_geometry_animation = false;
    surface.camera_motion = false;
    surface.restore_scene = false;
  }
  for (auto it = card.shm_textures.begin(); it != card.shm_textures.end();) {
    if (it->removed && !card.animations.retains(it->root_id)) {
      card.device->dmabuf_textures.erase(it->id);
      it = card.shm_textures.erase(it);
    } else ++it;
  }
  std::vector<layout::Placement> placements;
  std::unordered_map<std::uint64_t, renderer::FloatRect> precise_bounds;
  for (const auto id : card.animations.retained_ids()) {
    const auto sample = card.animations.sample(id, now);
    if (sample) {
      placements.push_back({id, sample->bounds});
      precise_bounds.emplace(id, sample->precise);
    }
  }
  const auto apply_blur_parameters = [&](renderer::DrawCall& draw, std::string_view shader = {}) {
    draw.background_blur_passes = static_cast<std::uint32_t>(std::clamp(
        config_->shader_integer(shader, "blur_passes", 3), 1, 8));
    draw.background_blur_brightness = std::clamp(
        config_->shader_integer(shader, "blur_brightness", 100), 0, 200) / 100.0F;
    draw.background_blur_contrast = std::clamp(
        config_->shader_integer(shader, "blur_contrast", 100), 0, 200) / 100.0F;
    draw.background_blur_saturation = std::clamp(
        config_->shader_integer(shader, "blur_saturation", 100), 0, 200) / 100.0F;
    draw.background_blur_noise = std::clamp(
        config_->shader_integer(shader, "blur_noise", 0), 0, 100) / 100.0F;
  };
  // Tiled shadows go under all tiled windows.
  std::optional<std::size_t> tiled_shadows_at;
  std::vector<renderer::DrawCall> tiled_shadows;
  for (const auto& surface : card.shm_textures) {
    const auto placement = std::find_if(placements.begin(), placements.end(), [&surface](const auto& item) { return item.id == surface.root_id; });
    const auto root = std::find_if(card.shm_textures.begin(), card.shm_textures.end(), [&surface](const auto& item) { return item.id == surface.root_id; });
    if (root == card.shm_textures.end() || !root->content_ready || surface.texture == nullptr || root->width <= 0 || root->height <= 0) continue;
    if (!root->toplevel) {
      frame.draws.push_back({surface.id,
                             {{surface.x, surface.y},
                              {static_cast<std::uint32_t>(surface.width), static_cast<std::uint32_t>(surface.height)}},
                             surface.compositor_opacity,
                             {1.0F, 1.0F, 1.0F, 1.0F},
                             surface.texture,
                             0.0F,
                             0.0F,
                             {surface.source_left, surface.source_top, surface.source_right, surface.source_bottom}});
      frame.draws.back().opaque = surface.opaque && surface.compositor_opacity == 1.0F;
      if (surface.image_description)
        frame.draws.back().color_transform = renderer::working_space_transform(
            *surface.image_description, card.hdr.active, card.hdr.sdr_white, card.hdr.maximum_luminance);
      frame.draws.back().background_blur_radius = static_cast<float>(surface.background_blur_radius);
      frame.draws.back().background_mask_texture = surface.layer_surface;
      frame.draws.back().background_mask_alpha_threshold = surface.background_blur_ignore_alpha;
      apply_blur_parameters(frame.draws.back());
      if (card.overview && root->layer_surface) {
        auto draw = std::move(frame.draws.back());
        frame.draws.pop_back();
        const renderer::Rect area{{card.output.logical_x, card.output.logical_y}, {card.output.logical_width, card.output.logical_height}};
        for (unsigned scene = 1; scene <= 9; ++scene) {
          auto projected = backend_scene::overview_layer(draw, area, card.overview_scroll, card.overview_active_tag, card.overview_progress, scene,
              config_->overview_scene_radius, config_->overview_stack_master, config_->overview_master_ratio / 100.0);
          if (backend_scene::overview_draw_visible(projected, area)) frame.draws.push_back(std::move(projected));
        }
      }
      continue;
    }
    renderer::Rect tag_bounds;
    if (placement != placements.end()) tag_bounds = placement->bounds;
    else continue;
    const auto precise_root = precise_bounds.find(surface.root_id);
    const renderer::FloatRect root_bounds = precise_root == precise_bounds.end() ? renderer::FloatRect(tag_bounds) : precise_root->second;
    const auto tag_root = tag ? transform_tag_root(root_bounds, card.output.logical_width, card.output.logical_height, *tag, root->tag_outgoing)
                               : TagRootSample{tag_bounds, root_bounds, 1.0F};
    tag_bounds = tag_root.bounds;
    const float decoration_scale = animated_decoration_scale(*root, tag_bounds);
    const float border_width = config_->border_width() * decoration_scale;
    const float inner_radius = config_->radius() * decoration_scale;
    const float outer_radius = inner_radius + border_width;
    const auto content = animated_content(*root, tag_bounds);
    const int content_width = static_cast<int>(content.size.width);
    const int content_height = static_cast<int>(content.size.height);
    if (content_width <= 0 || content_height <= 0) continue;
    const auto animation = card.animations.sample(surface.root_id, now);
    const auto geometry = surface.toplevel ? window_geometry(surface) : window_geometry(*root);
    const int goal_width = root->assigned_content_width > 0 ? root->assigned_content_width : geometry.width;
    const int goal_height = root->assigned_content_height > 0 ? root->assigned_content_height : geometry.height;
    const renderer::Rect root_texture_bounds{
        content.origin,
        {static_cast<std::uint32_t>(std::max<std::int64_t>(
             1, static_cast<std::int64_t>(geometry.width) * content_width / goal_width)),
         static_cast<std::uint32_t>(std::max<std::int64_t>(
             1, static_cast<std::int64_t>(geometry.height) * content_height / goal_height))}};
    const int relative_x = surface.x - root->x;
    const int relative_y = surface.y - root->y;
    const renderer::Rect bounds = surface.toplevel
                                        ? tag_bounds
                                       : renderer::Rect{{content.origin.x + (relative_x - geometry.x) * content_width / goal_width,
                                                          content.origin.y + (relative_y - geometry.y) * content_height / goal_height},
                                                        {static_cast<std::uint32_t>(std::max(1, surface.width * content_width / goal_width)),
                                                          static_cast<std::uint32_t>(std::max(1, surface.height * content_height / goal_height))}};
    const bool root_surface = surface.toplevel;
    if (root_surface && !root->fullscreen && !card.overview) {
      const std::uint32_t state = surface.focused ? 1U : 0U;
      if (auto shadow = backend_scene::shadow_draw(*config_, surface.id, tag_bounds, outer_radius, decoration_scale,
              (animation ? animation->opacity : 1.0F) * tag_root.opacity * surface.compositor_opacity, state,
              frame.shader_time)) {
        backend_scene::camera_geometry(*shadow, *root, surface, tag_bounds);
        backend_scene::subpixel_geometry(*shadow, tag_bounds, tag_root.precise);
        // Canvas windows overlap, so their shadows stay in stacking order.
        if (root->layer_priority == 0 && !root->canvas_camera) {
          if (!tiled_shadows_at) tiled_shadows_at = frame.draws.size();
          tiled_shadows.push_back(std::move(*shadow));
        } else {
          frame.draws.push_back(std::move(*shadow));
        }
      }
    }
    frame.draws.push_back({surface.id, bounds,
                                 (animation ? animation->opacity : 1.0F) * tag_root.opacity * surface.compositor_opacity, {1.0F, 1.0F, 1.0F, 1.0F}, surface.texture,
                                  root_surface && !root->fullscreen ? outer_radius : 0.0F,
                              0.0F, surface.toplevel ? source_uv(geometry, surface) : std::array<float, 4>{surface.source_left, surface.source_top, surface.source_right, surface.source_bottom},
                                surface.popup ? std::nullopt : std::optional<renderer::Rect>{content},
                                  (surface.popup || root->fullscreen) ? 0.0F : inner_radius});
    frame.draws.back().opaque = surface.opaque;
    if (surface.image_description)
      frame.draws.back().color_transform = renderer::working_space_transform(
          *surface.image_description, card.hdr.active, card.hdr.sdr_white, card.hdr.maximum_luminance);
    frame.draws.back().shader_role = renderer::ShaderRole::window;
    frame.draws.back().shader_name = surface.window_shader;
    frame.draws.back().toplevel_id = surface.root_id;
    frame.draws.back().toplevel_bounds = tag_bounds;
    frame.draws.back().toplevel_state = (surface.focused ? 1U : 0U) |
        (root->fullscreen ? 2U : 0U) | (surface.popup ? 4U : 0U);
    frame.draws.back().shader_time = frame.shader_time;
    // Only non-overlapping tiles share one backdrop; canvas windows must see the windows below.
    frame.draws.back().shared_backdrop = root_surface && root->layer_priority == 0 && !root->fullscreen &&
        !root->canvas_camera;
    if (root_surface) {
      frame.draws.back().texture_bounds = root_texture_bounds;
      frame.draws.back().texture_corner_radius = root->fullscreen ? 0.0F : inner_radius;
    }
    frame.draws.back().background_blur_radius = static_cast<float>(surface.background_blur_radius);
    apply_blur_parameters(frame.draws.back(), surface.window_shader);
    backend_scene::camera_geometry(frame.draws.back(), *root, surface, tag_bounds);
    backend_scene::subpixel_geometry(frame.draws.back(), tag_bounds, tag_root.precise,
                                     backend_scene::PixelGrid{output_config.scale_per_mille / 1000.0,
                                                              {card.output.logical_x, card.output.logical_y}});
    if (root_surface && !root->fullscreen && std::lround(border_width) > 0) backend_scene::extend_under_border(frame.draws.back());
    if (card.overview && !backend_scene::overview_draw_visible(frame.draws.back(),
        {{card.output.logical_x, card.output.logical_y}, {card.output.logical_width, card.output.logical_height}})) frame.draws.pop_back();
    if (surface.toplevel && !root->fullscreen) {
      const auto border_animation = card.animations.sample(surface.id, now);
      if (auto border = backend_scene::border_draw(surface.id, content, tag_bounds, border_width, inner_radius,
              (border_animation ? border_animation->opacity : 1.0F) * tag_root.opacity, surface.focused ? 1U : 0U,
              frame.shader_time)) {
        border->shader_name = surface.border_shader;
        border->toplevel_id = surface.root_id;
        backend_scene::camera_geometry(*border, *root, surface, tag_bounds);
        backend_scene::subpixel_geometry(*border, tag_bounds, tag_root.precise);
        frame.draws.push_back(std::move(*border));
      }
    }
  }
  if (tiled_shadows_at)
    frame.draws.insert(frame.draws.begin() + static_cast<std::ptrdiff_t>(*tiled_shadows_at),
                       std::make_move_iterator(tiled_shadows.begin()), std::make_move_iterator(tiled_shadows.end()));
  if (error_popup_visible_ && error_popup_) {
    if (device.error_popup_generation != error_popup_generation_ || device.error_popup_texture == nullptr) {
      device.error_popup_texture = device.renderer->upload(nullptr, error_popup_.pixels.data(), error_popup_.width,
                                                           error_popup_.height, error_popup_.width);
      device.error_popup_generation = error_popup_generation_;
    }
    const auto popup_x = card.output.logical_x + std::max(8, (static_cast<int>(card.output.logical_width) -
                                                              static_cast<int>(error_popup_.width)) / 2);
    if (device.error_popup_texture != nullptr)
      frame.draws.push_back({std::numeric_limits<std::uint64_t>::max() - 1,
                             {{popup_x, card.output.logical_y + 24}, {error_popup_.width, error_popup_.height}},
                             1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, device.error_popup_texture});
  }
  renderer::FramePlan cursor_frame;
  if (cursor_visible_ && !card.hardware_cursor(output_config) && card.cursor_texture != nullptr &&
      card.cursor_width > 0 && card.cursor_height > 0) {
    cursor_frame.draws.push_back({std::numeric_limits<std::uint64_t>::max(),
                           {{static_cast<std::int32_t>(std::lround(cursor_x_)) - card.cursor_hotspot_x,
                             static_cast<std::int32_t>(std::lround(cursor_y_)) - card.cursor_hotspot_y},
                            {static_cast<std::uint32_t>(card.cursor_width), static_cast<std::uint32_t>(card.cursor_height)}},
                           1.0F, {1.0F, 1.0F, 1.0F, 1.0F}, card.cursor_texture});
    if (card.hdr.active) cursor_frame.draws.back().color_transform = card.cursor_encoding();
  }
  card.cursor_composited = !cursor_frame.draws.empty();
  const bool continue_animation = card.animations.active(now);
  const renderer::Point logical_origin{card.output.logical_x, card.output.logical_y};
  transform_frame(frame, output_config, physical, logical_origin);
  transform_frame(cursor_frame, output_config, physical, logical_origin);

  if (!card.overview && !tag && !continue_animation && !error_popup_visible_ && cursor_frame.draws.empty() &&
      !card.needs_modeset && monotonic_ms() - last_capture_ms_ > 2000U && try_direct_scanout(card)) {
    report_tearing(card);
    return;
  }
  card.plane_pipeline = 0;
  int next = -1;
  for (int index = 0; index < static_cast<int>(card.scanout.size()); ++index)
    if (index != card.front_buffer && index != card.pending_buffer) { next = index; break; }
  if (next < 0) { card.needs_repaint = true; return; }
  auto& buffer = card.scanout[static_cast<std::size_t>(next)];
  auto& renderer = *device.renderer;
  // Composed at the scanout's depth, so a 10-bit output keeps its precision.
  const bool ten_bit = card.scanout_bit_depth == 10;
  if (card.capture_texture == nullptr || card.capture_texture->width() != physical.width ||
      card.capture_texture->height() != physical.height || card.capture_ten_bit != ten_bit ||
      card.capture_hdr != card.hdr.active) {
    card.capture_texture = renderer.create_target(physical, card.hdr.active ? renderer::TargetFormat::extended :
                                                  ten_bit ? renderer::TargetFormat::ten_bit : renderer::TargetFormat::standard);
    card.capture_ten_bit = ten_bit;
    card.capture_hdr = card.hdr.active;
  }
  if (card.capture_texture == nullptr) {
    last_error_ = "could not allocate the offscreen frame: " + renderer.last_error();
    std::fprintf(stderr, "zwwm: %s\n", last_error_.c_str());
    return;
  }
  const bool recorded = renderer.begin() &&
      renderer.render(frame, card.capture_texture, kBackgroundClear) &&
      renderer.copy(card.capture_texture, buffer.image,
                    card.hdr.active ? std::optional{card.cursor_encoding()} : std::nullopt) &&
      (cursor_frame.draws.empty() || renderer.render(cursor_frame, buffer.image));
  // Submit even partial work so imported buffers return to their owners.
  const bool submitted = renderer.recording() && renderer.submit();
  if (!recorded || !submitted) {
    last_error_ = "could not render direct frame: " + renderer.last_error();
    std::fprintf(stderr, "zwwm: %s\n", last_error_.c_str());
    return;
  }
  card.capture_ready = true;
  if (card.needs_modeset) {
    card.needs_repaint = false;
    if (!commit_atomic_output(card, buffer.framebuffer, true)) {
      if (std::exchange(card.hdr_retry, false)) {
        publish_outputs();
        repaint(card);
      }
      return;
    }
    card.front_buffer = next;
    card.needs_modeset = false;
    if (input_target_ != nullptr) input_target_->notify_frame_presented(card.output.id, presentation_time_us(card));
    if (continue_animation || card.needs_repaint) repaint(card);
    return;
  }
  card.pending_buffer = next;
  card.flip_pending = true;
  card.needs_repaint = continue_animation;
  if (!commit_atomic_output(card, buffer.framebuffer, false)) {
    card.flip_pending = false;
    card.pending_buffer = -1;
    return;
  }
  report_tearing(card);
}

void RuntimeBackend::report_tearing(DrmOutput& card) {
  if (input_target_ == nullptr) return;
  const auto& output_config = config_->output_for(card.output.connector);
  for (const auto& surface : card.shm_textures) {
    if (surface.removed || !surface.toplevel || surface.tearing == TearingMode::vsync) continue;
    if (surface.id == card.tearing_result.surface) {
      input_target_->notify_tearing(surface.id, card.tearing_result.torn, card.tearing_result.reason);
      continue;
    }
    input_target_->notify_tearing(surface.id, false,
        !output_config.allow_tearing ? TearingReason::disabled :
        !card.device->async_flips ? TearingReason::unsupported :
        !surface.fullscreen ? TearingReason::not_fullscreen : TearingReason::composited);
  }
}

void RuntimeBackend::page_flip_complete(DrmOutput& card) {
  auto& device = *card.device;
  if (!card.flip_pending) return;
  if (card.cursor_flip) {
    card.cursor_flip = false;
  } else {
    // The frame that just left the screen can go back to its client.
    if (card.direct_front) release_direct_frame(card, card.direct_front->framebuffer, card.direct_front->buffer_id);
    card.direct_front = card.direct_pending;
    card.direct_pending.reset();
    card.front_buffer = card.pending_buffer;
    card.pending_buffer = -1;
  }
  card.flip_pending = false;
  if (card.retired) {
    auto* retired = &card;
    close_drm_output(card);
    std::erase_if(device.retired_outputs, [retired](const auto& output) { return output.get() == retired; });
    if (device.rescan_pending) {
      rescan_when_idle(device);
      return;
    }
    rescan_drm_device(device);
    publish_outputs();
    publish_dmabuf_importer();
    for (auto& output : device.outputs) repaint(*output);
    return;
  }
  if (device.rescan_pending) {
    // The rescan may replace this output, so nothing below may touch it afterwards.
    rescan_when_idle(device);
    return;
  }
  if (card.powered_off) {
    if (!disable_atomic_output(card))
      std::fprintf(stderr, "zwwm: DRM %s: could not power off output %u: %s\n", device.path.c_str(), card.connector_id,
                   std::strerror(errno));
    return;
  }
  if (input_target_ != nullptr) input_target_->notify_frame_presented(card.output.id, next_vblank_us(card));
  if (card.needs_repaint) repaint(card);
  if (card.cursor_dirty) update_cursor(card);
}

void RuntimeBackend::release_direct_frame(DrmOutput& card, std::uint32_t framebuffer, std::uint64_t buffer_id) {
  if (framebuffer != 0) drmModeRmFB(card.device->fd, framebuffer);
  if (input_target_ != nullptr) input_target_->release_buffer_hold(buffer_id);
}

// A fullscreen opaque DMA-BUF that exactly fills the mode goes straight to the primary plane.
bool RuntimeBackend::try_direct_scanout(DrmOutput& card) {
  if (input_target_ == nullptr || card.flip_pending || card.output.transform != OutputTransform::normal) return false;
  const DrmOutput::ShmTexture* candidate = nullptr;
  for (auto it = card.shm_textures.rbegin(); it != card.shm_textures.rend(); ++it) {
    if (it->removed || it->texture == nullptr || !it->content_ready) continue;
    candidate = &*it;
    break;
  }
  if (candidate == nullptr || !candidate->toplevel || !candidate->fullscreen || !candidate->opaque || !candidate->dmabuf ||
      candidate->buffer_id == 0 || candidate->buffer_id == card.direct_failed_buffer ||
      candidate->compositor_opacity < 1.0F || candidate->glass || candidate->background_blur_radius != 0 ||
      candidate->source_left != 0.0F || candidate->source_top != 0.0F || candidate->source_right != 1.0F ||
      candidate->source_bottom != 1.0F) return false;
  const auto& attributes = *candidate->dmabuf;
  if (attributes.width != static_cast<std::uint32_t>(card.mode.hdisplay) ||
      attributes.height != static_cast<std::uint32_t>(card.mode.vdisplay) || attributes.planes.empty() ||
      attributes.planes.size() > 4) return false;
  // Nothing new to flip; composition keeps frame callbacks paced by vblank.
  if (card.direct_front && card.direct_front->buffer_id == candidate->buffer_id) return false;
  auto& device = *card.device;
  const auto& output_config = config_->output_for(card.output.connector);
  if (!card.plan_color(device.fd, candidate->image_description)) return false;
  // AMD runs the cursor through the primary plane's pipeline too, so a visible cursor needs composition.
  if (card.plane_pipeline != 0 && card.stage_cursor(output_config, cursor_x_, cursor_y_, cursor_visible_).visible)
    return false;
  // Alpha is ignored on the primary plane, so opaque ARGB content scans out as XRGB.
  std::uint32_t format = attributes.format;
  if (format == DRM_FORMAT_ARGB8888) format = DRM_FORMAT_XRGB8888;
  else if (format == DRM_FORMAT_ABGR8888) format = DRM_FORMAT_XBGR8888;
  else if (format == DRM_FORMAT_ARGB2101010) format = DRM_FORMAT_XRGB2101010;
  else if (format == DRM_FORMAT_ABGR2101010) format = DRM_FORMAT_XBGR2101010;
  if (!input_target_->hold_buffer(candidate->buffer_id)) return false;
  // GBM shares RADV's refcounted GEM handles; closing them by hand loses the device.
  gbm_import_fd_modifier_data import{};
  import.width = attributes.width;
  import.height = attributes.height;
  import.format = format;
  import.num_fds = static_cast<std::uint32_t>(attributes.planes.size());
  import.modifier = attributes.planes.front().modifier;
  for (std::size_t index = 0; index < attributes.planes.size(); ++index) {
    import.fds[index] = attributes.planes[index].fd;
    import.strides[index] = static_cast<int>(attributes.planes[index].stride);
    import.offsets[index] = static_cast<int>(attributes.planes[index].offset);
  }
  gbm_bo* bo = gbm_bo_import(device.gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, GBM_BO_USE_SCANOUT);
  const std::uint32_t framebuffer = bo == nullptr ? 0 : add_framebuffer(device, bo);
  // The framebuffer holds its own reference to the buffer.
  if (bo != nullptr) gbm_bo_destroy(bo);
  const bool imported = framebuffer != 0;
  card.needs_repaint = false;
  auto reason = TearingReason::none;
  bool tear = false;
  if (candidate->tearing != TearingMode::vsync) {
    const auto period = card.output.refresh_millihz == 0 ? 0 : 1000000000ULL / card.output.refresh_millihz;
    // Adaptive tears only a frame that missed the vblank after the one now on screen.
    const bool late = period != 0 && card.last_vblank_us != 0 && monotonic_us() > card.last_vblank_us + period;
    const auto settled_color = card.plane_pipeline != 0 ? card.color_plan.serial : 0;
    reason = !output_config.allow_tearing ? TearingReason::disabled :
             !device.async_flips ? TearingReason::unsupported :
             candidate->tearing == TearingMode::adaptive && !late ? TearingReason::on_time :
             !card.direct_front || card.committed_color != settled_color ? TearingReason::refused :
             TearingReason::none;
    tear = reason == TearingReason::none;
  }
  bool torn = imported && tear && commit_atomic_output(card, framebuffer, false, true);
  if (tear && !torn) reason = TearingReason::refused;
  if (imported && (torn || commit_atomic_output(card, framebuffer, false))) {
    card.tearing_result = {candidate->id, torn, reason};
    card.direct_pending = DrmOutput::DirectFrame{framebuffer, candidate->buffer_id};
    card.pending_buffer = -1;
    card.flip_pending = true;
    card.capture_ready = false;
    return true;
  }
  card.direct_failed_buffer = candidate->buffer_id;
  release_direct_frame(card, framebuffer, candidate->buffer_id);
  return false;
}

bool RuntimeBackend::set_output_power(OutputId id, bool on) {
  for (auto& device : devices_) for (auto& output : device->outputs) {
    if (output->output.id != id) continue;
    if (output->powered_off == !on) return true;
    output->powered_off = !on;
    output->needs_modeset = true;
    if (on) {
      repaint(*output);
      return true;
    }
    // A pending flip powers the output off once it lands.
    if (output->flip_pending || !active_) return true;
    if (disable_atomic_output(*output)) return true;
    output->powered_off = false;
    return false;
  }
  return false;
}

void RuntimeBackend::discover_drm_devices() {
  udev_enumerate* enumeration = udev_enumerate_new(udev_);
  if (enumeration == nullptr) {
    return;
  }
  udev_enumerate_add_match_subsystem(enumeration, "drm");
  udev_enumerate_scan_devices(enumeration);
  udev_list_entry* entry = nullptr;
  udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(enumeration)) {
    udev_device* device = udev_device_new_from_syspath(udev_, udev_list_entry_get_name(entry));
    if (device != nullptr) {
      if (active_) {
        add_drm_device(udev_device_get_devnode(device));
      }
      udev_device_unref(device);
    }
  }
  udev_enumerate_unref(enumeration);
}

void RuntimeBackend::probe_outputs() {
  discover_drm_devices();
  for (auto& drm_device : devices_) rescan_drm_device(*drm_device);
  publish_outputs();
  publish_dmabuf_importer();
  for (auto& drm_device : devices_) for (auto& output : drm_device->outputs) repaint(*output);
}

bool RuntimeBackend::select_scanout_format(DrmDevice& device) {
  const bool wants_ten_bit = config_->output.bit_depth == 10 || config_->output.hdr ||
      std::any_of(config_->outputs.begin(), config_->outputs.end(), [](const auto& configured) {
        return configured.second.bit_depth == 10 || configured.second.hdr;
      });
  if (wants_ten_bit && !device.vulkan->render_modifiers(DRM_FORMAT_XRGB2101010).empty()) {
    device.scanout_format = DRM_FORMAT_XRGB2101010;
    device.scanout_bit_depth = 10;
  } else if (!device.vulkan->render_modifiers(DRM_FORMAT_XRGB8888).empty()) {
    device.scanout_format = DRM_FORMAT_XRGB8888;
    device.scanout_bit_depth = 8;
  } else return false;
  return true;
}

void RuntimeBackend::update_hdr(DrmOutput& output) {
  auto& device = *output.device;
  const auto& configured = config_->output_for(output.output.connector);
  const auto& display = output.display_color;
  DrmOutput::HdrState wanted;
  const bool ten_bit_capable = !device.vulkan->render_modifiers(DRM_FORMAT_XRGB2101010).empty();
  output.output.hdr_support = OutputInfo::kHdrKnown | (display.pq ? OutputInfo::kHdrDisplayPq : 0U) |
      (output.hdr_metadata_property != 0 ? OutputInfo::kHdrDriverMetadata : 0U) |
      (ten_bit_capable ? OutputInfo::kHdrTenBit : 0U) | (display.bt2020 ? OutputInfo::kHdrWideGamut : 0U);
  output.output.display_peak =
      display.maximum_luminance > 0.0 ? static_cast<std::uint32_t>(std::lround(display.maximum_luminance)) : 0;
  const char* blocker = output.hdr_failed ? "the display or driver refused the HDR mode" :
      !display.pq ? "the display does not report PQ (SMPTE ST 2084) support" :
      output.hdr_metadata_property == 0 ? "the driver has no HDR_OUTPUT_METADATA property" :
      !ten_bit_capable ? "the GPU cannot scan out 10-bit frames" : nullptr;
  output.output.hdr_blocker = blocker != nullptr ? blocker : "";
  if (configured.hdr && !output.hdr_failed) {
    const char* missing = !display.pq ? "the display does not report PQ (SMPTE ST 2084) support" :
        output.hdr_metadata_property == 0 ? "the driver has no HDR_OUTPUT_METADATA property" :
        output.scanout_bit_depth != 10 ? "the GPU cannot scan out 10-bit frames" : nullptr;
    if (missing != nullptr) {
      if (!output.hdr_warned)
        std::fprintf(stderr, "zwwm: %s: HDR stays off because %s\n", output.output.connector.c_str(), missing);
      output.hdr_warned = true;
    } else {
      wanted.active = true;
      wanted.maximum_luminance = configured.max_luminance != 0 ? configured.max_luminance :
                                 display.maximum_luminance > 0.0 ? display.maximum_luminance : 1000.0;
      wanted.minimum_luminance = std::min(display.minimum_luminance, wanted.maximum_luminance / 100.0);
      wanted.sdr_white = std::min<double>(configured.sdr_white, wanted.maximum_luminance);
    }
  }
  output.output.hdr = wanted.active;
  output.output.sdr_white = static_cast<std::uint32_t>(std::lround(wanted.sdr_white));
  output.output.max_luminance = wanted.active ? static_cast<std::uint32_t>(std::lround(wanted.maximum_luminance)) : 0;
  output.output.min_luminance =
      wanted.active ? static_cast<std::uint32_t>(std::lround(wanted.minimum_luminance * 10000.0)) : 0;
  if (wanted == output.hdr) return;
  if (wanted.active == output.hdr.active && (!wanted.active ||
      (wanted.maximum_luminance == output.hdr.maximum_luminance &&
       wanted.minimum_luminance == output.hdr.minimum_luminance))) {
    output.hdr = wanted;
    output.capture_ready = false;
    ++output.cursor_serial;
    return;
  }
  std::uint32_t blob = 0;
  if (wanted.active) {
    hdr_output_metadata metadata{};
    metadata.metadata_type = 0;
    auto& frame = metadata.hdmi_metadata_type1;
    frame.eotf = 2;
    frame.metadata_type = 0;
    const auto& primaries = display.has_primaries ? display.primaries : renderer::kBt2020Primaries;
    const auto chromaticity = [](double value) {
      return static_cast<std::uint16_t>(std::clamp(std::lround(value * 50000.0), 0L, 50000L));
    };
    const std::array<renderer::Chromaticity, 3> points{primaries.red, primaries.green, primaries.blue};
    for (std::size_t index = 0; index < points.size(); ++index) {
      frame.display_primaries[index].x = chromaticity(points[index].x);
      frame.display_primaries[index].y = chromaticity(points[index].y);
    }
    frame.white_point.x = chromaticity(primaries.white.x);
    frame.white_point.y = chromaticity(primaries.white.y);
    const auto nits = static_cast<std::uint16_t>(std::clamp(std::lround(wanted.maximum_luminance), 1L, 65535L));
    frame.max_display_mastering_luminance = nits;
    frame.min_display_mastering_luminance =
        static_cast<std::uint16_t>(std::clamp(std::lround(wanted.minimum_luminance * 10000.0), 0L, 65535L));
    frame.max_cll = nits;
    frame.max_fall = display.maximum_average > 0.0 ?
        static_cast<std::uint16_t>(std::clamp(std::lround(std::min(display.maximum_average, wanted.maximum_luminance)),
                                              1L, 65535L)) : nits;
    if (drmModeCreatePropertyBlob(device.fd, &metadata, sizeof(metadata), &blob) != 0) {
      std::fprintf(stderr, "zwwm: %s: could not create the HDR metadata: %s\n", output.output.connector.c_str(),
                   std::strerror(errno));
      output.hdr_failed = true;
      update_hdr(output);
      return;
    }
  }
  if (output.hdr_blob != 0) drmModeDestroyPropertyBlob(device.fd, output.hdr_blob);
  output.hdr_blob = blob;
  output.hdr = wanted;
  output.needs_modeset = true;
  output.capture_ready = false;
  ++output.cursor_serial;
  if (wanted.active)
    std::fprintf(stderr, "zwwm: %s: HDR on, SDR white %.0f nits, peak %.0f nits\n", output.output.connector.c_str(),
                 wanted.sdr_white, wanted.maximum_luminance);
  else std::fprintf(stderr, "zwwm: %s: HDR off\n", output.output.connector.c_str());
}

void RuntimeBackend::add_drm_device(const char* path) {
  if (!is_drm_card(path) || std::any_of(devices_.begin(), devices_.end(), [path](const auto& device) { return device->path == path; })) {
    return;
  }
  if (!drm_device_allowed(path)) {
    std::fprintf(stderr, "zwwm: DRM %s: skipped, not listed in ZWWM_DRM_DEVICES\n", path);
    return;
  }
  auto device = std::make_unique<DrmDevice>();
  device->backend = this;
  device->path = path;
  device->fd = open_device(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
  if (device->fd < 0) {
    std::fprintf(stderr, "zwwm: DRM %s: libseat could not open card\n", path);
    return;
  }
  device->seat_device_id = restricted_devices_.back().second;
  if (nvidia_card(device->fd) && !check_nvidia(path)) {
    close_drm_device(*device);
    return;
  }
  if (drmSetClientCap(device->fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) != 0 ||
      drmSetClientCap(device->fd, DRM_CLIENT_CAP_ATOMIC, 1) != 0) {
    std::fprintf(stderr, "zwwm: DRM %s: atomic KMS is unavailable: %s\n", path, std::strerror(errno));
    close_drm_device(*device);
    return;
  }
  std::uint64_t async_cap = 0;
  device->async_flips = drmGetCap(device->fd, DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP, &async_cap) == 0 && async_cap != 0;
  device->color_pipelines = drmSetClientCap(device->fd, DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE, 1) == 0;
  device->gbm = gbm_create_device(device->fd);
  if (device->gbm == nullptr) {
    std::fprintf(stderr, "zwwm: DRM %s: gbm_create_device failed\n", path);
    close_drm_device(*device);
    return;
  }
  struct stat node {};
  std::string vulkan_error;
  if (fstat(device->fd, &node) == 0)
    device->vulkan = vlk::Device::create({.drm_device = node.st_rdev, .require_dmabuf = true}, &vulkan_error);
  if (device->vulkan == nullptr) {
    std::fprintf(stderr, "zwwm: DRM %s: Vulkan initialization failed: %s\n", path,
                 vulkan_error.empty() ? "could not stat the DRM node" : vulkan_error.c_str());
    close_drm_device(*device);
    return;
  }
  if (!select_scanout_format(*device)) {
    std::fprintf(stderr, "zwwm: DRM %s: %s cannot render to any scanout format\n", path,
                 device->vulkan->name().c_str());
    close_drm_device(*device);
    return;
  }
  device->renderer = std::make_unique<renderer::VulkanRenderer>();
  if (!device->renderer->initialize(device->vulkan)) {
    std::fprintf(stderr, "zwwm: DRM %s: Vulkan renderer initialization failed: %s\n", path,
                 device->renderer->last_error().c_str());
    close_drm_device(*device);
    return;
  }
  {
    renderer::ShaderSources sources;
    std::string shader_error;
    if (load_shader_sources(*config_, &sources, &shader_error) && device->renderer->prepare_shaders(sources))
      device->renderer->commit_shaders();
    else
      last_error_ = shader_error.empty() ? device->renderer->last_error() : shader_error;
  }
  try {
    auto* monitored = device.get();
    device->source = event_loop_->add_fd(device->fd, EPOLLIN, [monitored](int fd, int mask) {
      on_drm_fd(fd, static_cast<std::uint32_t>(mask), monitored);
      return true;
    });
  } catch (const std::exception&) {
    std::fprintf(stderr, "zwwm: DRM %s: could not monitor DRM events\n", path);
    close_drm_device(*device);
    return;
  }
  devices_.push_back(std::move(device));
  rescan_drm_device(*devices_.back());
  std::fprintf(stderr, "zwwm: activated DRM device %s with %zu output(s), %u-bit using Vulkan on %s\n",
               path, devices_.back()->outputs.size(), devices_.back()->scanout_bit_depth,
               devices_.back()->vulkan->name().c_str());
  publish_outputs();
  publish_dmabuf_importer();
  for (auto& output : devices_.back()->outputs) repaint(*output);
}

bool RuntimeBackend::initialize_atomic_output(DrmOutput& output,
                                             const std::vector<std::uint32_t>& reserved_planes) {
  auto& device = *output.device;
  auto& p = output.atomic;
  p.connector_crtc = kms_property(device.fd, output.connector_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID").id;
  p.crtc_mode = kms_property(device.fd, output.crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID").id;
  p.crtc_active = kms_property(device.fd, output.crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE").id;
  const auto bpc = kms_property(device.fd, output.connector_id, DRM_MODE_OBJECT_CONNECTOR, "max bpc");
  if (bpc.id != 0 && bpc.maximum >= bpc.minimum && bpc.maximum != 0) {
    p.max_bpc = bpc.id;
    output.max_bpc_value = std::clamp<std::uint64_t>(device.scanout_bit_depth, bpc.minimum, bpc.maximum);
  }
  output.hdr_metadata_property =
      kms_property(device.fd, output.connector_id, DRM_MODE_OBJECT_CONNECTOR, "HDR_OUTPUT_METADATA").id;
  output.colorspace_property = kms_property(device.fd, output.connector_id, DRM_MODE_OBJECT_CONNECTOR, "Colorspace").id;
  if (output.colorspace_property != 0) {
    output.colorspace_default = kms_enum_value(device.fd, output.colorspace_property, "Default", 0);
    output.colorspace_bt2020 = kms_enum_value(device.fd, output.colorspace_property, "BT2020_RGB", 0);
  }
  output.display_color = read_display_color(device.fd, output.connector_id);
  auto* planes = drmModeGetPlaneResources(device.fd);
  if (planes != nullptr) {
    for (std::uint32_t index = 0; index < planes->count_planes; ++index) {
      const auto id = planes->planes[index];
      if (std::ranges::contains(reserved_planes, id)) continue;
      const auto busy = [id, &output](const auto& item) {
        return item != nullptr && item->plane_id == id &&
               (item->flip_pending || item->crtc_id != output.crtc_id);
      };
      if (std::any_of(device.outputs.begin(), device.outputs.end(), busy) ||
          std::any_of(device.retired_outputs.begin(), device.retired_outputs.end(), busy)) continue;
      auto* plane = drmModeGetPlane(device.fd, id);
      if (plane == nullptr) continue;
      const bool compatible = output.crtc_index < 32 &&
          (plane->possible_crtcs & (1U << output.crtc_index)) != 0 &&
          std::find(plane->formats, plane->formats + plane->count_formats, device.scanout_format) !=
              plane->formats + plane->count_formats;
      drmModeFreePlane(plane);
      const auto type = kms_property(device.fd, id, DRM_MODE_OBJECT_PLANE, "type");
      if (!compatible || type.id == 0 || type.value != DRM_PLANE_TYPE_PRIMARY) continue;
      output.plane_id = id;
      break;
    }
    drmModeFreePlaneResources(planes);
  }
  const auto plane_property = [&](const char* name) {
    return kms_property(device.fd, output.plane_id, DRM_MODE_OBJECT_PLANE, name).id;
  };
  if (output.plane_id != 0) {
    p.plane_fb = plane_property("FB_ID"); p.plane_crtc = plane_property("CRTC_ID");
    p.src_x = plane_property("SRC_X"); p.src_y = plane_property("SRC_Y");
    p.src_w = plane_property("SRC_W"); p.src_h = plane_property("SRC_H");
    p.crtc_x = plane_property("CRTC_X"); p.crtc_y = plane_property("CRTC_Y");
    p.crtc_w = plane_property("CRTC_W"); p.crtc_h = plane_property("CRTC_H");
    if (device.color_pipelines) output.read_color_pipelines(device.fd);
  }
  if (p.connector_crtc == 0 || p.crtc_mode == 0 || p.crtc_active == 0 ||
      p.plane_fb == 0 || p.plane_crtc == 0 || p.src_x == 0 || p.src_y == 0 ||
      p.src_w == 0 || p.src_h == 0 || p.crtc_x == 0 || p.crtc_y == 0 ||
      p.crtc_w == 0 || p.crtc_h == 0) {
    std::fprintf(stderr, "zwwm: DRM %s: no compatible atomic primary plane/properties for connector %u\n",
                 device.path.c_str(), output.connector_id);
    return false;
  }
  if (drmModeCreatePropertyBlob(device.fd, &output.mode, sizeof(output.mode), &output.mode_blob) != 0) {
    std::fprintf(stderr, "zwwm: DRM %s: could not create mode blob: %s\n",
                 device.path.c_str(), std::strerror(errno));
    return false;
  }
  return true;
}

// Optional: without a usable cursor plane the output keeps composing its cursor.
void RuntimeBackend::create_cursor_plane(DrmOutput& output, const std::vector<std::uint32_t>& reserved_planes) {
  auto& device = *output.device;
  auto& cursor = output.cursor;
  std::uint32_t found = 0;
  auto* planes = drmModeGetPlaneResources(device.fd);
  if (planes == nullptr) return;
  for (std::uint32_t index = 0; index < planes->count_planes && found == 0; ++index) {
    const auto id = planes->planes[index];
    if (std::ranges::contains(reserved_planes, id)) continue;
    const auto taken = [id](const auto& item) { return item != nullptr && item->cursor.id == id; };
    if (std::any_of(device.outputs.begin(), device.outputs.end(), taken) ||
        std::any_of(device.retired_outputs.begin(), device.retired_outputs.end(), taken)) continue;
    const auto type = kms_property(device.fd, id, DRM_MODE_OBJECT_PLANE, "type");
    if (type.id == 0 || type.value != DRM_PLANE_TYPE_CURSOR) continue;
    auto* plane = drmModeGetPlane(device.fd, id);
    if (plane == nullptr) continue;
    if (output.crtc_index < 32 && (plane->possible_crtcs & (1U << output.crtc_index)) != 0 &&
        std::find(plane->formats, plane->formats + plane->count_formats, DRM_FORMAT_ARGB8888) !=
            plane->formats + plane->count_formats) found = id;
    drmModeFreePlane(plane);
  }
  drmModeFreePlaneResources(planes);
  if (found == 0) return;
  const auto property = [&](const char* name) {
    return kms_property(device.fd, found, DRM_MODE_OBJECT_PLANE, name).id;
  };
  cursor.fb = property("FB_ID"); cursor.crtc = property("CRTC_ID");
  cursor.src_x = property("SRC_X"); cursor.src_y = property("SRC_Y");
  cursor.src_w = property("SRC_W"); cursor.src_h = property("SRC_H");
  cursor.crtc_x = property("CRTC_X"); cursor.crtc_y = property("CRTC_Y");
  cursor.crtc_w = property("CRTC_W"); cursor.crtc_h = property("CRTC_H");
  if (cursor.fb == 0 || cursor.crtc == 0 || cursor.src_x == 0 || cursor.src_y == 0 || cursor.src_w == 0 ||
      cursor.src_h == 0 || cursor.crtc_x == 0 || cursor.crtc_y == 0 || cursor.crtc_w == 0 || cursor.crtc_h == 0) {
    cursor = {};
    return;
  }
  std::uint64_t width = 0, height = 0;
  if (drmGetCap(device.fd, DRM_CAP_CURSOR_WIDTH, &width) != 0 || width == 0) width = 64;
  if (drmGetCap(device.fd, DRM_CAP_CURSOR_HEIGHT, &height) != 0 || height == 0) height = 64;
  cursor.width = static_cast<std::uint32_t>(width);
  cursor.height = static_cast<std::uint32_t>(height);
  bool created = true;
  for (auto& buffer : cursor.buffers) {
    drm_mode_create_dumb create{};
    create.width = cursor.width;
    create.height = cursor.height;
    create.bpp = 32;
    if (drmIoctl(device.fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) { created = false; break; }
    buffer.handle = create.handle;
    cursor.stride = create.pitch / 4U;
    cursor.bytes = static_cast<std::size_t>(create.size);
    const std::uint32_t handles[4]{create.handle}, pitches[4]{create.pitch}, offsets[4]{};
    drm_mode_map_dumb map{};
    map.handle = create.handle;
    if (drmModeAddFB2(device.fd, cursor.width, cursor.height, DRM_FORMAT_ARGB8888, handles, pitches, offsets,
                      &buffer.framebuffer, 0) != 0 ||
        drmIoctl(device.fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) { created = false; break; }
    void* pixels = mmap(nullptr, cursor.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, device.fd,
                        static_cast<off_t>(map.offset));
    if (pixels == MAP_FAILED) { created = false; break; }
    buffer.pixels = static_cast<std::uint32_t*>(pixels);
  }
  if (!created) {
    output.release_cursor_plane(device.fd);
    return;
  }
  cursor.id = found;
}

std::uint32_t RuntimeBackend::add_framebuffer(DrmDevice& device, gbm_bo* bo) {
  std::uint32_t fb = 0;
  std::uint32_t handles[4]{}, strides[4]{}, offsets[4]{};
  std::uint64_t modifiers[4]{};
  const auto modifier = gbm_bo_get_modifier(bo);
  const int planes = gbm_bo_get_plane_count(bo);
  if (planes < 1 || planes > 4) return 0;
  for (int index = 0; index < planes; ++index) {
    handles[index] = gbm_bo_get_handle_for_plane(bo, index).u32;
    strides[index] = gbm_bo_get_stride_for_plane(bo, index);
    offsets[index] = gbm_bo_get_offset(bo, index);
    modifiers[index] = modifier;
  }
  std::uint64_t modifier_support = 0;
  (void)drmGetCap(device.fd, DRM_CAP_ADDFB2_MODIFIERS, &modifier_support);
  const bool explicit_modifier = modifier != DRM_FORMAT_MOD_INVALID && modifier_support != 0;
  int added = explicit_modifier ?
      drmModeAddFB2WithModifiers(device.fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo),
                                gbm_bo_get_format(bo), handles, strides, offsets, modifiers,
                                &fb, DRM_MODE_FB_MODIFIERS) :
      drmModeAddFB2(device.fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo), gbm_bo_get_format(bo),
                    handles, strides, offsets, &fb, 0);
  if (added != 0 && explicit_modifier && modifier == DRM_FORMAT_MOD_LINEAR)
    added = drmModeAddFB2(device.fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo), gbm_bo_get_format(bo),
                         handles, strides, offsets, &fb, 0);
  return added == 0 ? fb : 0;
}

bool RuntimeBackend::create_scanout(DrmOutput& output) {
  auto& device = *output.device;
  if (device.renderer == nullptr || device.vulkan == nullptr) return false;
  const auto width = static_cast<std::uint32_t>(output.mode.hdisplay);
  const auto height = static_cast<std::uint32_t>(output.mode.vdisplay);
  std::vector<std::uint64_t> modifiers = device.vulkan->render_modifiers(device.scanout_format);
  const auto in_formats = kms_property(device.fd, output.plane_id, DRM_MODE_OBJECT_PLANE, "IN_FORMATS");
  if (in_formats.id != 0 && in_formats.value != 0) {
    if (auto* blob = drmModeGetPropertyBlob(device.fd, static_cast<std::uint32_t>(in_formats.value))) {
      std::vector<std::uint64_t> scanout_modifiers;
      drmModeFormatModifierIterator iterator{};
      while (drmModeFormatModifierBlobIterNext(blob, &iterator))
        if (iterator.fmt == device.scanout_format) scanout_modifiers.push_back(iterator.mod);
      drmModeFreePropertyBlob(blob);
      std::erase_if(modifiers, [&](std::uint64_t modifier) {
        return !std::ranges::contains(scanout_modifiers, modifier);
      });
    }
  }
  const auto renderable = device.vulkan->render_modifiers(device.scanout_format);
  const bool linear = std::ranges::contains(renderable, DRM_FORMAT_MOD_LINEAR);
  constexpr std::size_t kScanoutBuffers = 3;
  for (std::size_t index = 0; index < kScanoutBuffers; ++index) {
    DrmOutput::ScanoutBuffer buffer;
    if (!modifiers.empty())
      buffer.bo = gbm_bo_create_with_modifiers2(device.gbm, width, height, device.scanout_format, modifiers.data(),
                                                static_cast<unsigned>(modifiers.size()),
                                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    if (buffer.bo == nullptr && linear)
      buffer.bo = gbm_bo_create(device.gbm, width, height, device.scanout_format,
                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR);
    if (buffer.bo == nullptr) {
      std::fprintf(stderr, "zwwm: DRM %s: could not allocate a %ux%u scanout buffer: %s\n", device.path.c_str(),
                   width, height, std::strerror(errno));
      return false;
    }
    renderer::DmabufAttributes attributes{width, height, device.scanout_format, {}};
    std::vector<UniqueFd> fds;
    const auto modifier = gbm_bo_get_modifier(buffer.bo);
    for (int plane = 0; plane < gbm_bo_get_plane_count(buffer.bo); ++plane) {
      fds.emplace_back(gbm_bo_get_fd_for_plane(buffer.bo, plane));
      attributes.planes.push_back({fds.back().get(), gbm_bo_get_stride_for_plane(buffer.bo, plane),
                                   gbm_bo_get_offset(buffer.bo, plane), modifier});
    }
    std::string error;
    buffer.image = vlk::Image::import_dmabuf(device.vulkan, attributes, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &error);
    buffer.framebuffer = buffer.image == nullptr ? 0 : add_framebuffer(device, buffer.bo);
    if (buffer.image == nullptr || buffer.framebuffer == 0) {
      std::fprintf(stderr, "zwwm: DRM %s: scanout buffer setup failed: %s\n", device.path.c_str(),
                   buffer.image == nullptr ? error.c_str() : std::strerror(errno));
      buffer.image.reset();
      gbm_bo_destroy(buffer.bo);
      return false;
    }
    // Fresh scanout memory holds whatever the GPU last left there; never let that reach the screen.
    if (device.renderer != nullptr && device.renderer->ready())
      (void)device.renderer->render({}, buffer.image, kBackgroundClear);
    output.scanout.push_back(std::move(buffer));
  }
  return true;
}

bool RuntimeBackend::commit_atomic_output(DrmOutput& output, std::uint32_t framebuffer, bool modeset, bool async) {
  auto& device = *output.device;
  const auto& p = output.atomic;
  auto& cursor = output.cursor;
  if (async) {
    // Async flips may only change FB_ID, so the cursor and color state stay as last committed.
    auto* request = drmModeAtomicAlloc();
    if (request == nullptr) return false;
    const bool success = drmModeAtomicAddProperty(request, output.plane_id, p.plane_fb, framebuffer) >= 0 &&
        drmModeAtomicCommit(device.fd, request,
                            DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_PAGE_FLIP_ASYNC, &output) == 0;
    drmModeAtomicFree(request);
    return success;
  }
  int saved_errno = 0;
  const auto commit = [&](const DrmOutput::CursorState& shown) {
    auto* request = drmModeAtomicAlloc();
    if (request == nullptr) { saved_errno = ENOMEM; return false; }
    bool valid = true;
    const auto add = [&](std::uint32_t object, std::uint32_t property, std::uint64_t value) {
      if (property == 0 || drmModeAtomicAddProperty(request, object, property, value) < 0) valid = false;
    };
    add(output.plane_id, p.plane_fb, framebuffer);
    add(output.plane_id, p.plane_crtc, output.crtc_id);
    if (output.color_pipeline_property != 0) {
      add(output.plane_id, output.color_pipeline_property, output.plane_pipeline);
      if (output.plane_pipeline != 0)
        for (const auto& [object, property, value] : output.color_plan.properties)
          add(static_cast<std::uint32_t>(object), static_cast<std::uint32_t>(property), value);
    }
    if (cursor.id != 0) {
      add(cursor.id, cursor.fb, shown.visible ? cursor.buffers[static_cast<std::size_t>(shown.buffer)].framebuffer : 0);
      add(cursor.id, cursor.crtc, shown.visible ? output.crtc_id : 0);
      if (shown.visible) {
        add(cursor.id, cursor.src_x, 0); add(cursor.id, cursor.src_y, 0);
        add(cursor.id, cursor.src_w, static_cast<std::uint64_t>(cursor.width) << 16U);
        add(cursor.id, cursor.src_h, static_cast<std::uint64_t>(cursor.height) << 16U);
        add(cursor.id, cursor.crtc_x, static_cast<std::uint64_t>(static_cast<std::int64_t>(shown.x)));
        add(cursor.id, cursor.crtc_y, static_cast<std::uint64_t>(static_cast<std::int64_t>(shown.y)));
        add(cursor.id, cursor.crtc_w, cursor.width);
        add(cursor.id, cursor.crtc_h, cursor.height);
      }
    }
    if (modeset) {
      add(output.connector_id, p.connector_crtc, output.crtc_id);
      if (p.max_bpc != 0) add(output.connector_id, p.max_bpc, output.max_bpc_value);
      if (output.hdr_metadata_property != 0)
        add(output.connector_id, output.hdr_metadata_property, output.hdr.active ? output.hdr_blob : 0);
      if (output.colorspace_property != 0)
        add(output.connector_id, output.colorspace_property,
            output.hdr.active ? output.colorspace_bt2020 : output.colorspace_default);
      add(output.crtc_id, p.crtc_mode, output.mode_blob);
      add(output.crtc_id, p.crtc_active, 1);
      add(output.plane_id, p.src_x, 0); add(output.plane_id, p.src_y, 0);
      add(output.plane_id, p.src_w, static_cast<std::uint64_t>(output.mode.hdisplay) << 16U);
      add(output.plane_id, p.src_h, static_cast<std::uint64_t>(output.mode.vdisplay) << 16U);
      add(output.plane_id, p.crtc_x, 0); add(output.plane_id, p.crtc_y, 0);
      add(output.plane_id, p.crtc_w, output.mode.hdisplay);
      add(output.plane_id, p.crtc_h, output.mode.vdisplay);
      const auto rotation = kms_property(device.fd, output.plane_id, DRM_MODE_OBJECT_PLANE, "rotation");
      if (rotation.id != 0) add(output.plane_id, rotation.id, DRM_MODE_ROTATE_0);
      // Clear planes a previous seat owner left on this CRTC; zwwm composes into the primary.
      auto* planes = drmModeGetPlaneResources(device.fd);
      if (planes != nullptr) {
        for (std::uint32_t index = 0; index < planes->count_planes; ++index) {
          const auto id = planes->planes[index];
          if (id == output.plane_id || id == cursor.id) continue;
          const auto crtc = kms_property(device.fd, id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
          if (crtc.value != output.crtc_id) continue;
          add(id, crtc.id, 0);
          add(id, kms_property(device.fd, id, DRM_MODE_OBJECT_PLANE, "FB_ID").id, 0);
        }
        drmModeFreePlaneResources(planes);
      }
    }
    const std::uint32_t flags = modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET :
        DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT;
    bool success = valid;
    if (success && modeset)
      success = drmModeAtomicCommit(device.fd, request, DRM_MODE_ATOMIC_TEST_ONLY | flags, nullptr) == 0;
    if (success) success = drmModeAtomicCommit(device.fd, request, flags, modeset ? nullptr : &output) == 0;
    saved_errno = errno;
    drmModeAtomicFree(request);
    return success;
  };
  const auto wanted = output.stage_cursor(config_->output_for(output.output.connector), cursor_x_, cursor_y_,
                                          cursor_visible_);
  bool success = commit(wanted);
  if (!success && modeset && output.hdr.active) {
    std::fprintf(stderr, "zwwm: DRM %s: connector %u refused HDR (%s); using SDR\n", device.path.c_str(),
                 output.connector_id, std::strerror(saved_errno));
    output.hdr_failed = true;
    output.hdr_retry = true;
    update_hdr(output);
    return false;
  }
  const int refused = saved_errno;
  if (success) {
    cursor.committed = wanted;
  } else if (wanted.visible && commit({})) {
    // The driver refused the cursor plane; compose the cursor from here on.
    success = true;
    cursor.failed = true;
    cursor.committed = {};
    output.needs_repaint = true;
    std::fprintf(stderr, "zwwm: DRM %s: cursor plane rejected on connector %u (%s); composing the cursor\n",
                 device.path.c_str(), output.connector_id, std::strerror(refused));
  }
  if (success) {
    output.cursor_dirty = false;
    output.committed_color = output.plane_pipeline != 0 ? output.color_plan.serial : 0;
  }
  if (!success) {
    last_error_ = std::string(modeset ? "atomic modeset failed: " : "atomic page flip failed: ") +
                  std::strerror(saved_errno);
    std::fprintf(stderr, "zwwm: %s (%s connector %u)\n", last_error_.c_str(),
                 device.path.c_str(), output.connector_id);
  }
  return success;
}

bool RuntimeBackend::disable_atomic_output(DrmOutput& output) {
  auto& device = *output.device;
  const auto& p = output.atomic;
  auto* request = drmModeAtomicAlloc();
  if (request == nullptr) return false;
  bool valid = true;
  const auto add = [&](std::uint32_t object, std::uint32_t property) {
    if (property == 0 || drmModeAtomicAddProperty(request, object, property, 0) < 0) valid = false;
  };
  add(output.plane_id, p.plane_fb); add(output.plane_id, p.plane_crtc);
  add(output.connector_id, p.connector_crtc);
  add(output.crtc_id, p.crtc_active); add(output.crtc_id, p.crtc_mode);
  if (output.cursor.id != 0) { add(output.cursor.id, output.cursor.fb); add(output.cursor.id, output.cursor.crtc); }
  if (output.hdr_metadata_property != 0) add(output.connector_id, output.hdr_metadata_property);
  if (output.colorspace_property != 0 &&
      drmModeAtomicAddProperty(request, output.connector_id, output.colorspace_property, output.colorspace_default) < 0)
    valid = false;
  const bool success = valid && drmModeAtomicCommit(device.fd, request, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) == 0;
  drmModeAtomicFree(request);
  if (success) output.cursor.committed = {};
  return success;
}

void RuntimeBackend::rescan_drm_device(DrmDevice& device) {
  struct Candidate {
    std::string key;
    std::string name;
    std::uint32_t connector_id = 0;
    std::uint32_t possible_crtcs = 0;
    std::uint32_t current_crtc = 0;
    drmModeModeInfo mode{};
    std::vector<OutputInfo::Mode> modes;
    std::uint32_t crtc_index = std::numeric_limits<std::uint32_t>::max();
  };
  drmModeRes* resources = drmModeGetResources(device.fd);
  if (resources == nullptr) return;
  std::uint32_t primary_crtcs = 0;
  auto* primary_planes = drmModeGetPlaneResources(device.fd);
  if (primary_planes != nullptr) {
    for (std::uint32_t index = 0; index < primary_planes->count_planes; ++index) {
      const auto id = primary_planes->planes[index];
      const auto type = kms_property(device.fd, id, DRM_MODE_OBJECT_PLANE, "type");
      if (type.id == 0 || type.value != DRM_PLANE_TYPE_PRIMARY) continue;
      auto* plane = drmModeGetPlane(device.fd, id);
      if (plane == nullptr) continue;
      if (std::find(plane->formats, plane->formats + plane->count_formats, device.scanout_format) !=
          plane->formats + plane->count_formats) primary_crtcs |= plane->possible_crtcs;
      drmModeFreePlane(plane);
    }
    drmModeFreePlaneResources(primary_planes);
  }
  const auto device_name = device.path.substr(device.path.rfind('/') == std::string::npos ? 0 : device.path.rfind('/') + 1);
  std::vector<Candidate> candidates;
  for (int connector_index = 0; connector_index < resources->count_connectors; ++connector_index) {
    drmModeConnector* connector = drmModeGetConnector(device.fd, resources->connectors[connector_index]);
    if (connector == nullptr) continue;
    // Built-in panels often report an unknown status until the kernel's next hotplug probe.
    const bool usable = connector->connection != DRM_MODE_DISCONNECTED && connector->count_modes > 0 &&
                        connector->connector_type != DRM_MODE_CONNECTOR_WRITEBACK;
    if (!usable) { drmModeFreeConnector(connector); continue; }
    const char* type = drmModeGetConnectorTypeName(connector->connector_type);
    Candidate candidate;
    candidate.name = device_name + "-" + (type == nullptr ? "UNKNOWN" : type) + "-" +
                     std::to_string(connector->connector_type_id);
    candidate.key = device.path + ":" + candidate.name;
    candidate.connector_id = connector->connector_id;
    candidate.modes.reserve(static_cast<std::size_t>(connector->count_modes));
    for (int index = 0; index < connector->count_modes; ++index) {
      const auto& available = connector->modes[index];
      candidate.modes.push_back({static_cast<std::uint32_t>(available.hdisplay),
                                 static_cast<std::uint32_t>(available.vdisplay),
                                 mode_refresh_millihz(available),
                                 (available.type & DRM_MODE_TYPE_PREFERRED) != 0});
    }
    const drmModeModeInfo* mode = &connector->modes[0];
    for (int index = 0; index < connector->count_modes; ++index)
      if ((connector->modes[index].type & DRM_MODE_TYPE_PREFERRED) != 0) { mode = &connector->modes[index]; break; }
    const auto& configured = config_->output_for(candidate.name);
    if (!configured.mode.preferred) {
      const auto requested = configured.mode;
      const auto exact = std::find_if(connector->modes, connector->modes + connector->count_modes,
          [requested](const drmModeModeInfo& item) {
            const auto refresh = mode_refresh_millihz(item);
            return item.hdisplay == requested.width && item.vdisplay == requested.height &&
                   refresh + 500U >= requested.refresh_millihz && refresh <= requested.refresh_millihz + 500U;
          });
      if (exact != connector->modes + connector->count_modes) mode = exact;
    }
    candidate.mode = *mode;
    for (int index = 0; index < connector->count_encoders; ++index) {
      drmModeEncoder* encoder = drmModeGetEncoder(device.fd, connector->encoders[index]);
      if (encoder == nullptr) continue;
      candidate.possible_crtcs |= encoder->possible_crtcs;
      if (connector->encoder_id == encoder->encoder_id) candidate.current_crtc = encoder->crtc_id;
      drmModeFreeEncoder(encoder);
    }
    if (!configured.enabled) {
      const bool ours = std::ranges::any_of(device.outputs, [&](const auto& output) {
        return output != nullptr && (output->connector_id == candidate.connector_id || output->crtc_id == candidate.current_crtc);
      });
      if (candidate.current_crtc != 0 && !ours && active_ &&
          !turn_off_connector(device.fd, candidate.connector_id, candidate.current_crtc))
        std::fprintf(stderr, "zwwm: DRM %s: could not turn off disabled output %s: %s\n", device.path.c_str(),
                     candidate.name.c_str(), std::strerror(errno));
      drmModeFreeConnector(connector);
      continue;
    }
    candidate.possible_crtcs &= primary_crtcs;
    if (candidate.possible_crtcs != 0) candidates.push_back(std::move(candidate));
    drmModeFreeConnector(connector);
  }
  std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
    return left.key < right.key;
  });
  const std::size_t crtc_count = static_cast<std::size_t>(resources->count_crtcs);
  std::vector<int> crtc_owner(crtc_count, -1);
  std::vector<bool> crtc_locked(crtc_count, false);
  for (const auto& output : device.retired_outputs) if (output->flip_pending && output->crtc_index < crtc_count)
    crtc_locked[output->crtc_index] = true;
  for (const auto& output : device.outputs) if (output->flip_pending && output->crtc_index < crtc_count) {
    const auto candidate = std::find_if(candidates.begin(), candidates.end(), [&](const Candidate& item) {
      return item.key == output->connector_key && item.connector_id == output->connector_id &&
             same_drm_mode(item.mode, output->mode) && output->scanout_bit_depth == device.scanout_bit_depth;
    });
    if (candidate == candidates.end()) crtc_locked[output->crtc_index] = true;
  }
  // Preserve valid CRTC assignments during rescans.
  for (std::size_t index = 0; index < candidates.size(); ++index) {
    auto& candidate = candidates[index];
    const auto existing = std::find_if(device.outputs.begin(), device.outputs.end(), [&](const auto& output) {
      return output->connector_key == candidate.key && output->connector_id == candidate.connector_id &&
             same_drm_mode(output->mode, candidate.mode) && output->scanout_bit_depth == device.scanout_bit_depth;
    });
    if (existing == device.outputs.end() || (*existing)->crtc_index >= crtc_count || (*existing)->crtc_index >= 32 ||
        (candidate.possible_crtcs & (1U << (*existing)->crtc_index)) == 0 || crtc_locked[(*existing)->crtc_index] ||
        crtc_owner[(*existing)->crtc_index] != -1) continue;
    candidate.crtc_index = (*existing)->crtc_index;
    crtc_owner[candidate.crtc_index] = static_cast<int>(index);
    crtc_locked[candidate.crtc_index] = true;
  }
  std::function<bool(std::size_t, std::vector<bool>&)> assign_crtc;
  assign_crtc = [&](std::size_t candidate_index, std::vector<bool>& visited) {
    auto& candidate = candidates[candidate_index];
    std::vector<std::uint32_t> order;
    for (int index = 0; index < resources->count_crtcs && index < 32; ++index)
      if (resources->crtcs[index] == candidate.current_crtc) order.push_back(static_cast<std::uint32_t>(index));
    for (int index = 0; index < resources->count_crtcs && index < 32; ++index)
      if (order.empty() || order.front() != static_cast<std::uint32_t>(index)) order.push_back(static_cast<std::uint32_t>(index));
    for (const auto crtc : order) {
      if ((candidate.possible_crtcs & (1U << crtc)) == 0 || visited[crtc] || crtc_locked[crtc]) continue;
      visited[crtc] = true;
      const int owner = crtc_owner[crtc];
      if (owner >= 0 && !assign_crtc(static_cast<std::size_t>(owner), visited)) continue;
      crtc_owner[crtc] = static_cast<int>(candidate_index);
      candidate.crtc_index = crtc;
      return true;
    }
    return false;
  };
  for (std::size_t index = 0; index < candidates.size(); ++index) if (candidates[index].crtc_index == std::numeric_limits<std::uint32_t>::max()) {
    std::vector<bool> visited(crtc_count, false);
    (void)assign_crtc(index, visited);
  }
  std::vector<std::unique_ptr<DrmOutput>> next;
  std::vector<std::uint32_t> reserved_planes;
  for (auto& candidate : candidates) {
    if (candidate.crtc_index == std::numeric_limits<std::uint32_t>::max()) continue;
    const auto existing = std::find_if(device.outputs.begin(), device.outputs.end(), [&](const auto& output) {
      return output != nullptr && output->connector_key == candidate.key && output->connector_id == candidate.connector_id &&
             output->crtc_index == candidate.crtc_index && same_drm_mode(output->mode, candidate.mode) &&
             output->scanout_bit_depth == device.scanout_bit_depth;
    });
    if (existing != device.outputs.end()) {
      (*existing)->output.modes = candidate.modes;
      (*existing)->output.bit_depth = device.scanout_bit_depth;
      reserved_planes.push_back((*existing)->plane_id);
      if ((*existing)->cursor.id != 0) reserved_planes.push_back((*existing)->cursor.id);
      next.push_back(std::move(*existing));
      continue;
    }
    auto output = std::make_unique<DrmOutput>(config_->animations);
    output->device = &device;
    output->connector_key = candidate.key;
    output->connector_id = candidate.connector_id;
    output->crtc_index = candidate.crtc_index;
    output->crtc_id = resources->crtcs[candidate.crtc_index];
    output->mode = candidate.mode;
    output->scanout_bit_depth = device.scanout_bit_depth;
    if (!initialize_atomic_output(*output, reserved_planes)) continue;
    if (!create_scanout(*output)) { close_drm_output(*output); continue; }
    reserved_planes.push_back(output->plane_id);
    create_cursor_plane(*output, reserved_planes);
    if (output->cursor.id != 0) reserved_planes.push_back(output->cursor.id);
    const auto& configured = config_->output_for(candidate.name);
    const auto logical = configured.logical_size({static_cast<std::uint32_t>(candidate.mode.hdisplay),
                                                   static_cast<std::uint32_t>(candidate.mode.vdisplay)});
    output->output = {.id = stable_output_id(device.path, candidate.key), .connector = candidate.name,
        .logical_width = logical.width, .logical_height = logical.height,
        .physical_width = static_cast<std::uint32_t>(candidate.mode.hdisplay),
        .physical_height = static_cast<std::uint32_t>(candidate.mode.vdisplay),
        .refresh_millihz = mode_refresh_millihz(candidate.mode),
        .scale_per_mille = configured.scale_per_mille, .transform = configured.transform,
        .bit_depth = device.scanout_bit_depth, .modes = std::move(candidate.modes)};
    next.push_back(std::move(output));
  }
  if (next.empty() && !device.outputs.empty()) device.dmabuf_textures.clear();
  for (auto& output : device.outputs) if (output != nullptr) {
    output->retired = true;
    output->output.enabled = false;
    if (output->flip_pending) device.retired_outputs.push_back(std::move(output));
    else close_drm_output(*output);
  }
  device.outputs = std::move(next);
  drmModeFreeResources(resources);
  for (auto& output : device.outputs) update_hdr(*output);
  XcursorImages* cursor = XcursorLibraryLoadImages(cursor_shape_.c_str(), cursor_theme_.c_str(), cursor_size_);
  for (auto& output : device.outputs) if (output->cursor_texture == nullptr && device.renderer != nullptr &&
      cursor != nullptr && cursor->nimage > 0 && cursor->images[0] != nullptr) {
    const auto* image = cursor->images[0];
    output->set_cursor_image(
        *image, device.renderer->upload(nullptr, image->pixels, image->width, image->height, image->width));
  }
  if (cursor != nullptr) XcursorImagesDestroy(cursor);
}

void RuntimeBackend::remove_drm_device(const char* path) {
  const auto device = std::find_if(devices_.begin(), devices_.end(), [path](const auto& item) { return item->path == path; });
  if (device != devices_.end()) {
    close_drm_device(**device);
    devices_.erase(device);
    publish_outputs();
    publish_dmabuf_importer();
  }
}

void RuntimeBackend::suspend_drm_devices() {
  for (auto& device : devices_) {
    if (device->source >= 0) {
      event_loop_->remove(device->source);
      device->source = -1;
    }
  }
}

void RuntimeBackend::resume_drm_devices() {
  for (auto& device : devices_) {
    if (device->source < 0) {
      auto* resumed = device.get();
      try {
        device->source = event_loop_->add_fd(device->fd, EPOLLIN, [resumed](int fd, int mask) {
          on_drm_fd(fd, static_cast<std::uint32_t>(mask), resumed);
          return true;
        });
      } catch (const std::exception&) {
        device->source = -1;
      }
    }
    for (auto& output : device->outputs) {
      output->needs_modeset = true;
      repaint(*output);
    }
  }
}

void RuntimeBackend::close_drm_output(DrmOutput& output) {
  auto& device = *output.device;
  if (active_ && device.fd >= 0 && (output.front_buffer >= 0 || output.pending_buffer >= 0)) {
    if (!disable_atomic_output(output))
      std::fprintf(stderr, "zwwm: DRM %s: could not disable atomic output %u: %s\n",
                   device.path.c_str(), output.connector_id, std::strerror(errno));
  }
  for (auto& buffer : output.scanout) {
    if (buffer.framebuffer != 0) drmModeRmFB(device.fd, buffer.framebuffer);
    if (buffer.bo != nullptr) gbm_bo_destroy(buffer.bo);
  }
  output.scanout.clear();
  output.front_buffer = output.pending_buffer = -1;
  if (output.direct_front) release_direct_frame(output, output.direct_front->framebuffer, output.direct_front->buffer_id);
  if (output.direct_pending) release_direct_frame(output, output.direct_pending->framebuffer, output.direct_pending->buffer_id);
  output.direct_front.reset();
  output.direct_pending.reset();
  output.shm_textures.clear();
  output.cursor_texture.reset();
  output.release_cursor_plane(device.fd);
  output.cursor_flip = output.cursor_dirty = false;
  output.capture_texture.reset();
  output.capture_cursor_texture.reset();
  if (output.mode_blob != 0) drmModeDestroyPropertyBlob(device.fd, output.mode_blob);
  output.mode_blob = 0;
  if (output.hdr_blob != 0) drmModeDestroyPropertyBlob(device.fd, output.hdr_blob);
  output.hdr_blob = 0;
  if (output.color_plan.blob != 0) drmModeDestroyPropertyBlob(device.fd, output.color_plan.blob);
  output.color_plan = {};
  output.plane_pipeline = output.committed_color = 0;
}

void RuntimeBackend::close_drm_device(DrmDevice& device) {
  if (device.source >= 0) {
    event_loop_->remove(device.source);
    device.source = -1;
  }
  if (device.vulkan != nullptr) device.vulkan->wait_idle();
  device.dmabuf_textures.clear();
  device.error_popup_texture.reset();
  for (auto& output : device.outputs) close_drm_output(*output);
  for (auto& output : device.retired_outputs) close_drm_output(*output);
  device.outputs.clear();
  device.retired_outputs.clear();
  if (device.renderer != nullptr) device.renderer->shutdown();
  device.renderer.reset();
  if (device.vulkan != nullptr) device.vulkan->wait_idle();
  device.vulkan.reset();
  if (device.gbm != nullptr) {
    gbm_device_destroy(device.gbm);
    device.gbm = nullptr;
  }
  if (device.fd >= 0) {
    close_device(device.fd);
    device.fd = -1;
  }
}

int RuntimeBackend::open_device(const char* path, int flags) {
  int fd = -1;
  const int device_id = libseat_open_device(seat_, path, &fd);
  if (device_id < 0) {
    std::fprintf(stderr, "zwwm: libseat could not open %s: %s\n", path, std::strerror(-device_id));
    return -1;
  }
  if ((flags & O_NONBLOCK) != 0) {
    const int current_flags = fcntl(fd, F_GETFL);
    if (current_flags >= 0) {
      fcntl(fd, F_SETFL, current_flags | O_NONBLOCK);
    }
  }
  restricted_devices_.push_back({fd, device_id});
  return fd;
}

void RuntimeBackend::close_device(int fd) {
  const auto device = std::find_if(restricted_devices_.begin(), restricted_devices_.end(), [fd](const auto& item) { return item.first == fd; });
  if (device != restricted_devices_.end()) {
    libseat_close_device(seat_, device->second);
    restricted_devices_.erase(device);
  }
}

}  // namespace zwwm
