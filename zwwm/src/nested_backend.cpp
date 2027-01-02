#include "zwwm/nested_backend.hpp"
#include "backend/scene.hpp"
#include "zwwm/renderer/vulkan.hpp"
#include "zwwm/runtime_config.hpp"
#include "zwwm-vlk/device.hpp"
#include "zwwm-vlk/window.hpp"

#include <wayland-zwayland-client.hpp>
#include <xdg-shell-zwayland-client.hpp>
#include <zwayland/client/core.hpp>
#include <zwayland/server/event_loop.hpp>

#include <X11/Xcursor/Xcursor.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/memfd.h>
#include <libdrm/drm_fourcc.h>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace zwwm {
namespace protocol = zwayland::generated;
namespace client_core = zwayland::client::core;

constexpr std::string_view kNestedConnector = "nested-1";

class renderer_holder {
 public:
  renderer::VulkanRenderer renderer;
};

struct NestedBackend::RegistryObserver {
  NestedBackend* backend;
  void global(zwayland::client::Proxy&, std::uint32_t, std::string, std::uint32_t) const;
  void global_remove(zwayland::client::Proxy&, std::uint32_t) const;
};
struct NestedBackend::WmBaseObserver {
  NestedBackend* backend;
  void ping(zwayland::client::Proxy&, std::uint32_t) const;
};
struct NestedBackend::XdgSurfaceObserver {
  NestedBackend* backend;
  void configure(zwayland::client::Proxy&, std::uint32_t) const;
};
struct NestedBackend::BufferObserver {
  NestedBackend* backend;
  void release(zwayland::client::Proxy&) const;
};
struct NestedBackend::FrameObserver {
  NestedBackend* backend;
  void done(zwayland::client::Proxy&, std::uint32_t) const;
};
struct NestedBackend::SeatObserver {
  NestedBackend* backend;
  void capabilities(zwayland::client::Proxy&, std::uint32_t) const;
  void name(zwayland::client::Proxy&, std::string) const;
};
struct NestedBackend::PointerObserver {
  NestedBackend* backend;
  void enter(zwayland::client::Proxy&, std::uint32_t, zwayland::client::Proxy*, double, double) const;
  void leave(zwayland::client::Proxy&, std::uint32_t, zwayland::client::Proxy*) const;
  void motion(zwayland::client::Proxy&, std::uint32_t, double, double) const;
  void button(zwayland::client::Proxy&, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) const;
  void axis(zwayland::client::Proxy&, std::uint32_t, std::uint32_t, double) const;
  void frame(zwayland::client::Proxy&) const;
  void axis_source(zwayland::client::Proxy&, std::uint32_t) const;
  void axis_stop(zwayland::client::Proxy&, std::uint32_t, std::uint32_t) const;
  void axis_discrete(zwayland::client::Proxy&, std::uint32_t, std::int32_t) const;
  void axis_value120(zwayland::client::Proxy&, std::uint32_t, std::int32_t) const;
  void axis_relative_direction(zwayland::client::Proxy&, std::uint32_t, std::uint32_t) const;
  void warp(zwayland::client::Proxy&, double, double) const;
};
struct NestedBackend::KeyboardObserver {
  NestedBackend* backend;
  void keymap(zwayland::client::Proxy&, std::uint32_t, int, std::uint32_t) const;
  void enter(zwayland::client::Proxy&, std::uint32_t, zwayland::client::Proxy*,
             std::span<const std::byte>) const;
  void leave(zwayland::client::Proxy&, std::uint32_t, zwayland::client::Proxy*) const;
  void key(zwayland::client::Proxy&, std::uint32_t, std::uint32_t, std::uint32_t,
           std::uint32_t) const;
  void modifiers(zwayland::client::Proxy&, std::uint32_t, std::uint32_t,
                 std::uint32_t, std::uint32_t, std::uint32_t) const;
  void repeat_info(zwayland::client::Proxy&, std::int32_t, std::int32_t) const;
};

namespace {

struct EmbeddedCursor {
  std::vector<std::uint32_t> pixels;
  std::int32_t width = 0, height = 0, hotspot_x = 0, hotspot_y = 0;
  std::int32_t x = 0, y = 0;
  bool visible = true;
};

std::unordered_map<const NestedBackend*, EmbeddedCursor> embedded_cursors;

using backend_scene::Surface;
using backend_scene::transform_frame;

struct WindowGeometry { int x; int y; int width; int height; };

WindowGeometry window_geometry(const Surface& surface) {
  const int left = std::clamp(surface.window_geometry_x, 0, surface.logical_width);
  const int top = std::clamp(surface.window_geometry_y, 0, surface.logical_height);
  const int right = static_cast<int>(std::clamp<std::int64_t>(
      static_cast<std::int64_t>(surface.window_geometry_x) + surface.window_geometry_width, left, surface.logical_width));
  const int bottom = static_cast<int>(std::clamp<std::int64_t>(
      static_cast<std::int64_t>(surface.window_geometry_y) + surface.window_geometry_height, top, surface.logical_height));
  if (right == left || bottom == top) return {0, 0, surface.logical_width, surface.logical_height};
  return {left, top, right - left, bottom - top};
}

renderer::Rect overlap(renderer::Rect a, renderer::Rect b) {
  const auto left = std::max(a.origin.x, b.origin.x), top = std::max(a.origin.y, b.origin.y);
  const auto right = std::min(static_cast<std::int64_t>(a.origin.x) + a.size.width, static_cast<std::int64_t>(b.origin.x) + b.size.width);
  const auto bottom = std::min(static_cast<std::int64_t>(a.origin.y) + a.size.height, static_cast<std::int64_t>(b.origin.y) + b.size.height);
  return {{left, top}, {static_cast<unsigned>(std::max<std::int64_t>(0, right - left)), static_cast<unsigned>(std::max<std::int64_t>(0, bottom - top))}};
}

std::uint64_t monotonic_ms() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool inside_rounded_rect(int x, int y, int left, int top, int width, int height, int radius) {
  if (width <= 0 || height <= 0) return false;
  const int effective_radius = std::clamp(radius, 0, std::min(width, height) / 2);
  if (effective_radius == 0) return x >= left && y >= top && x < left + width && y < top + height;
  if (x < left || y < top || x >= left + width || y >= top + height) return false;
  const int inner_left = left + effective_radius;
  const int inner_right = left + width - effective_radius - 1;
  const int inner_top = top + effective_radius;
  const int inner_bottom = top + height - effective_radius - 1;
  if (x >= inner_left && x <= inner_right) return true;
  if (y >= inner_top && y <= inner_bottom) return true;
  const int center_x = x < inner_left ? inner_left : inner_right;
  const int center_y = y < inner_top ? inner_top : inner_bottom;
  const int dx = x - center_x;
  const int dy = y - center_y;
  return dx * dx + dy * dy <= effective_radius * effective_radius;
}

std::uint32_t source_over(std::uint32_t destination, std::uint32_t source) {
  const std::uint32_t source_alpha = source >> 24U;
  const std::uint32_t inverse_alpha = 255U - source_alpha;
  const std::uint32_t destination_alpha = destination >> 24U;
  const auto blend = [inverse_alpha](std::uint32_t source_channel, std::uint32_t destination_channel) {
    return std::min(255U, source_channel + (destination_channel * inverse_alpha + 127U) / 255U);
  };
  return blend(source_alpha, destination_alpha) << 24U |
         blend((source >> 16U) & 0xffU, (destination >> 16U) & 0xffU) << 16U |
         blend((source >> 8U) & 0xffU, (destination >> 8U) & 0xffU) << 8U |
         blend(source & 0xffU, destination & 0xffU);
}

std::uint32_t apply_opacity(std::uint32_t source, float opacity) {
  const auto alpha = static_cast<std::uint32_t>(std::lround((source >> 24U) * opacity));
  const auto channel = [opacity](std::uint32_t value) { return static_cast<std::uint32_t>(std::lround(value * opacity)); };
  return alpha << 24U | channel((source >> 16U) & 0xffU) << 16U |
         channel((source >> 8U) & 0xffU) << 8U | channel(source & 0xffU);
}

std::uint32_t premultiplied(const Color& color) {
  const std::uint32_t alpha = color.alpha;
  const auto channel = [alpha](std::uint8_t value) { return (static_cast<std::uint32_t>(value) * alpha + 127U) / 255U; };
  return alpha << 24U | channel(color.red) << 16U | channel(color.green) << 8U | channel(color.blue);
}

int create_anonymous_file() {
#ifdef SYS_memfd_create
  const int fd = static_cast<int>(syscall(SYS_memfd_create, "zwwm-nested", MFD_CLOEXEC));
  if (fd >= 0) {
    return fd;
  }
#endif

  char path[] = "/tmp/zwwm-nested-XXXXXX";
  const int fallback_fd = mkostemp(path, O_CLOEXEC);
  if (fallback_fd < 0) {
    return -1;
  }
  (void)unlink(path);
  return fallback_fd;
}

}  // namespace

NestedBackend::NestedBackend(zwayland::server::EventLoop* event_loop,
                             std::shared_ptr<const RuntimeConfig> config)
    : event_loop_(event_loop), config_(std::move(config)), scene_(std::make_unique<backend_scene::Scene>(config_ == nullptr ? AnimationConfig{} : config_->animations)) {
  if (config_ == nullptr) throw std::invalid_argument("runtime configuration is required");
  const auto& output_config = config_->output_for(kNestedConnector);
  if (!output_config.mode.preferred) {
    physical_width_ = output_config.mode.width;
    physical_height_ = output_config.mode.height;
  }
  const auto logical = output_config.logical_size({physical_width_, physical_height_});
  logical_width_ = logical.width;
  logical_height_ = logical.height;
  if (const char* theme = std::getenv("XCURSOR_THEME"); theme != nullptr && *theme != '\0')
    cursor_theme_ = theme;
  if (const char* size = std::getenv("XCURSOR_SIZE"); size != nullptr)
    cursor_size_ = static_cast<std::uint32_t>(std::max(1, std::atoi(size)));
}
NestedBackend::~NestedBackend() { stop(); }

bool NestedBackend::start() {
  if (event_loop_ == nullptr) {
    last_error_ = "Wayland event loop is unavailable";
    return false;
  }
  parent_display_ = zwayland::client::Display::connect();
  if (parent_display_ == nullptr) {
    last_error_ = "no parent Wayland compositor is available";
    return false;
  }
  registry_ = client_core::get_registry(*parent_display_);
  if (registry_ != nullptr)
    registry_->set_observer(protocol::wl_registry_observer(RegistryObserver{this}));
  if (registry_ == nullptr || !parent_display_->roundtrip()) {
    last_error_ = "could not discover parent Wayland globals";
    stop();
    return false;
  }
  if (compositor_ == nullptr || shm_ == nullptr || wm_base_ == nullptr || !create_surface()) {
    if (last_error_.empty()) {
      last_error_ = "parent Wayland compositor lacks required globals";
    }
    stop();
    return false;
  }
  parent_source_ = event_loop_->add_fd(
      parent_display_->fd(), EPOLLIN | EPOLLHUP | EPOLLERR,
      [this](int, int mask) {
        if ((mask & (EPOLLHUP | EPOLLERR)) != 0 ||
            ((mask & EPOLLOUT) != 0 && !parent_display_->flush()) ||
            ((mask & EPOLLIN) != 0 && !parent_display_->dispatch_pending())) {
          last_error_ = "parent Wayland compositor disconnected";
          return false;
        }
        event_loop_->update_fd(parent_display_->fd(),
            EPOLLIN | EPOLLHUP | EPOLLERR |
            (parent_display_->wants_write() ? static_cast<std::uint32_t>(EPOLLOUT) : 0U));
        return true;
      });
  if (parent_source_ < 0) {
    last_error_ = "could not register parent Wayland display event source";
    stop();
    return false;
  }
  return true;
}

void NestedBackend::stop() {
  embedded_cursors.erase(this);
  if (dmabuf_target_ != nullptr) dmabuf_target_->set_dmabuf_feedback({}, std::nullopt);
  dmabuf_target_ = nullptr;
  disarm_parent_display();
  if (parent_source_ >= 0) {
    event_loop_->remove(parent_source_);
    parent_source_ = -1;
  }
  release_wayland_objects();
  parent_display_.reset();
}

bool NestedBackend::connected() const { return parent_display_ != nullptr; }
const std::string& NestedBackend::last_error() const { return last_error_; }
void NestedBackend::set_presentation_observer(PresentationObserver observer, void* data) { presentation_observer_ = observer; presentation_observer_data_ = data; }
void NestedBackend::set_config(std::shared_ptr<const RuntimeConfig> config) {
  if (config == nullptr) return;
  config_ = std::move(config);
  const auto logical = config_->output_for(kNestedConnector).logical_size({physical_width_, physical_height_});
  logical_width_ = logical.width;
  logical_height_ = logical.height;
  if (input_target_ != nullptr) input_target_->set_output_size(physical_width_, physical_height_);
  scene_->animations.set_config(config_->animations, monotonic_us());
  scene_->damage_all();
  repaint_pending_ = true;
  if (renderer_ != nullptr) repaint_gpu(); else repaint();
}
bool NestedBackend::shaders_available() const { return renderer_ != nullptr && vk_window_ != nullptr; }
bool NestedBackend::rebuild_switch_shaders(std::string* error) {
  if (!prepare_config_shaders(*config_, error)) return false;
  commit_config_shaders();
  return true;
}
bool NestedBackend::prepare_config_shaders(const RuntimeConfig& config, std::string* error) {
  if (!shaders_available()) {
    if (error != nullptr) *error = "nested Vulkan renderer is unavailable";
    return false;
  }
  renderer::ShaderSources sources;
  if (!load_shader_sources(config, &sources, error)) return false;
  if (!renderer_->renderer.prepare_shaders(sources)) {
    if (error != nullptr) *error = renderer_->renderer.last_error();
    return false;
  }
  return true;
}
void NestedBackend::commit_config_shaders() {
  if (renderer_ == nullptr || vk_window_ == nullptr) return;
  renderer_->renderer.commit_shaders();
  startup_shader_error_.clear();
  repaint_pending_ = true;
  repaint_gpu();
}
void NestedBackend::discard_config_shaders() {
  if (renderer_ != nullptr) renderer_->renderer.discard_shaders();
}
void NestedBackend::set_input_target(CompositorServer* compositor) {
  input_target_ = compositor;
  if (input_target_ != nullptr) input_target_->set_output_size(physical_width_, physical_height_);
}
void NestedBackend::set_dmabuf_target(CompositorServer* compositor) {
  if (dmabuf_target_ != nullptr && dmabuf_target_ != compositor) {
    dmabuf_target_->set_dmabuf_feedback({}, std::nullopt);
  }
  dmabuf_target_ = compositor;
  publish_dmabuf_importer();
}
void NestedBackend::set_cursor_shape(const char* xcursor_name) {
  auto& embedded = embedded_cursors[this];
  if (xcursor_name == nullptr) {
    embedded.visible = false;
    return;
  }
  embedded.visible = true;
  cursor_shape_ = xcursor_name;
  XcursorImages* cursor = XcursorLibraryLoadImages(xcursor_name, cursor_theme_.c_str(), cursor_size_);
  if (cursor == nullptr || cursor->nimage == 0 || cursor->images[0] == nullptr) {
    if (cursor != nullptr) XcursorImagesDestroy(cursor);
    return;
  }
  const auto* image = cursor->images[0];
  embedded.width = static_cast<std::int32_t>(image->width);
  embedded.height = static_cast<std::int32_t>(image->height);
  embedded.hotspot_x = static_cast<std::int32_t>(image->xhot);
  embedded.hotspot_y = static_cast<std::int32_t>(image->yhot);
  embedded.pixels.assign(image->pixels, image->pixels + static_cast<std::size_t>(image->width) * image->height);
  XcursorImagesDestroy(cursor);
}
bool NestedBackend::set_cursor_theme(const std::string& theme, std::uint32_t size,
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
  if (embedded_cursors[this].visible) set_cursor_shape(cursor_shape_.c_str());
  return true;
}
void NestedBackend::set_cursor_position(std::int32_t x, std::int32_t y) {
  auto& cursor = embedded_cursors[this];
  cursor.x = x;
  cursor.y = y;
}

bool NestedBackend::capture_output(OutputCapture& capture, bool overlay_cursor) {
  const std::size_t pixels = static_cast<std::size_t>(physical_width_) * physical_height_;
  if (!capture_ready_ || capture_pixels_.size() != pixels || capture.target.dmabuf != nullptr) return false;
  capture.width = physical_width_;
  capture.height = physical_height_;
  if (capture.probe) return true;
  capture.pixels = capture_pixels_;
  if (overlay_cursor) {
    const auto found = embedded_cursors.find(this);
    if (found == embedded_cursors.end() || !found->second.visible) return true;
    if (found->second.pixels.empty()) return false;
    const auto& cursor = found->second;
    const int left = cursor.x - cursor.hotspot_x;
    const int top = cursor.y - cursor.hotspot_y;
    const auto physical = config_->output_for(kNestedConnector).physical_bounds(
        {{left, top}, {static_cast<std::uint32_t>(cursor.width), static_cast<std::uint32_t>(cursor.height)}},
        {physical_width_, physical_height_});
    const int x0 = std::clamp(physical.origin.x, 0, static_cast<int>(physical_width_));
    const int y0 = std::clamp(physical.origin.y, 0, static_cast<int>(physical_height_));
    const int x1 = std::clamp(physical.origin.x + static_cast<int>(physical.size.width), x0, static_cast<int>(physical_width_));
    const int y1 = std::clamp(physical.origin.y + static_cast<int>(physical.size.height), y0, static_cast<int>(physical_height_));
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) {
      const auto logical = config_->output_for(kNestedConnector).physical_to_logical({x, y}, {physical_width_, physical_height_});
      const int sx = logical.x - left, sy = logical.y - top;
      if (sx >= 0 && sy >= 0 && sx < cursor.width && sy < cursor.height) {
        auto& destination = capture.pixels[static_cast<std::size_t>(y) * physical_width_ + x];
        destination = source_over(destination, cursor.pixels[static_cast<std::size_t>(sy) * cursor.width + sx]);
        destination |= 0xff000000U;
      }
    }
  }
  return true;
}

bool NestedBackend::capture_toplevel(std::uint64_t id, OutputCapture& capture, bool overlay_cursor) {
  capture_requests_[id] = monotonic_ms();
  if (capture.target.dmabuf != nullptr) return false;
  const auto* source = &scene_->surfaces;
  const auto* captured_window = backend_scene::captured_root(*source, id);
  // Fall back to a window on a hidden tag; the cursor is not over it.
  if (captured_window == nullptr) {
    source = &capture_windows_;
    captured_window = backend_scene::captured_root(*source, id);
    if (captured_window == nullptr) { repaint(); return false; }
    overlay_cursor = false;
  }
  const auto& root = *captured_window;
  capture.width = static_cast<std::uint32_t>(root.logical_width);
  capture.height = static_cast<std::uint32_t>(root.logical_height);
  if (capture.probe) return true;
  bool captured = false;
  if (renderer_ != nullptr && root.texture != nullptr) {
    const auto frame = backend_scene::captured_contents(*source, root);
    captured = !frame.draws.empty() &&
               renderer_->renderer.render_pixels(frame, {capture.width, capture.height}, &capture.pixels);
  } else if (!root.copy.empty() && root.width > 0 && root.height > 0) {
    capture.pixels.resize(static_cast<std::size_t>(capture.width) * capture.height);
    const int source_x = std::clamp(static_cast<int>(std::floor(root.source_left * root.width)), 0, root.width - 1);
    const int source_y = std::clamp(static_cast<int>(std::floor(root.source_top * root.height)), 0, root.height - 1);
    const int source_width = std::max(1, static_cast<int>(std::ceil((root.source_right - root.source_left) * root.width)));
    const int source_height = std::max(1, static_cast<int>(std::ceil((root.source_bottom - root.source_top) * root.height)));
    for (std::uint32_t y = 0; y < capture.height; ++y) for (std::uint32_t x = 0; x < capture.width; ++x) {
      const int sx = std::min(root.width - 1, source_x + static_cast<int>(x * source_width / capture.width));
      const int sy = std::min(root.height - 1, source_y + static_cast<int>(y * source_height / capture.height));
      capture.pixels[static_cast<std::size_t>(y) * capture.width + x] =
          root.copy[static_cast<std::size_t>(sy) * root.width + sx] | 0xff000000U;
    }
    captured = true;
  }
  if (!captured) { capture = {}; return false; }

  if (overlay_cursor) {
    const auto found = embedded_cursors.find(this);
    if (found != embedded_cursors.end() && found->second.visible && !found->second.pixels.empty() &&
        root.assigned_content_width > 0 && root.assigned_content_height > 0) {
      const auto& cursor = found->second;
      const double scale_x = static_cast<double>(root.logical_width) / root.assigned_content_width;
      const double scale_y = static_cast<double>(root.logical_height) / root.assigned_content_height;
      const int left = static_cast<int>(std::lround((cursor.x - root.assigned_content_x) * scale_x)) - cursor.hotspot_x;
      const int top = static_cast<int>(std::lround((cursor.y - root.assigned_content_y) * scale_y)) - cursor.hotspot_y;
      for (int y = 0; y < cursor.height; ++y) for (int x = 0; x < cursor.width; ++x) {
        const int dx = left + x, dy = top + y;
        if (dx < 0 || dy < 0 || dx >= static_cast<int>(capture.width) || dy >= static_cast<int>(capture.height)) continue;
        auto& destination = capture.pixels[static_cast<std::size_t>(dy) * capture.width + dx];
        destination = source_over(destination, cursor.pixels[static_cast<std::size_t>(y) * cursor.width + x]);
        destination |= 0xff000000U;
      }
    }
  }
  return true;
}

void NestedBackend::publish_dmabuf_importer() {
  if (dmabuf_target_ == nullptr || renderer_ == nullptr) return;
  auto formats = renderer_->renderer.dmabuf_formats();
  if (formats.empty()) return;
  // Feedback v4 lets clients allocate on the GPU that composites them.
  dmabuf_target_->set_dmabuf_feedback(std::move(formats), renderer_->renderer.device()->render_node());
}

void NestedBackend::store_capture_window(const ShmBufferView& buffer) {
  const auto requested = capture_requests_.find(buffer.root_surface_id);
  if (requested == capture_requests_.end() || monotonic_ms() - requested->second > 5000U) return;
  if ((buffer.pixels == nullptr && buffer.dmabuf == nullptr) || buffer.width <= 0 || buffer.height <= 0) return;
  const auto entry = std::ranges::find(capture_windows_, buffer.surface_id, &Surface::surface_id);
  (entry == capture_windows_.end() ? capture_windows_.emplace_back() : *entry)
      .store_hidden(buffer, renderer_ == nullptr ? nullptr : &renderer_->renderer);
  if (capture_windows_.size() > 64) capture_windows_.erase(capture_windows_.begin());
  // Frames pace both the hidden window's frame callbacks and the portal's captures.
  repaint();
}

void NestedBackend::redraw() {
  repaint_pending_ = true;
  if (renderer_ != nullptr) repaint_gpu(); else repaint();
}

void NestedBackend::present(const ShmBufferView& buffer) {
  if (buffer.capture_only) {
    store_capture_window(buffer);
    return;
  }
  auto& scene = *scene_;
  const bool content = buffer.pixels != nullptr || buffer.dmabuf != nullptr;
  if (content) std::erase_if(capture_windows_, [&](const Surface& item) { return item.surface_id == buffer.surface_id; });
  if (buffer.overview_changed) {
    scene.set_overview(buffer);
    overview_dirty_ = true;
    return;
  }
  if (buffer.scene_reset) {
    scene.reset(buffer.root_surface_id);
    repaint_pending_ = true;
    if (!scene.camera_frame_preparing) redraw();
    return;
  }
  if (buffer.camera_frame) {
    scene.camera_frame_preparing = !buffer.camera_frame_ready;
    if (buffer.camera_frame_ready) redraw();
    return;
  }
  if (buffer.tag_transition) {
    if (buffer.tag_transition_ready) {
      scene.finish_tag_transition(buffer.tag_transition_direction, monotonic_us());
      redraw();
    } else {
      scene.begin_tag_transition();
      scene.damage_all();
    }
    return;
  }

  auto* surface = scene.find(buffer.surface_id);
  if (!content) {
    if (surface != nullptr && surface->removed) return;
    // Copies client buffers, so the window can close after its client is gone.
    const auto retire = [&] {
      for (auto& item : scene.surfaces) if (item.root_surface_id == buffer.surface_id) {
        if (renderer_ != nullptr && item.texture != nullptr && item.upload_texture == nullptr) {
          item.upload_texture = renderer_->renderer.snapshot(item.texture);
          if (item.upload_texture != nullptr) item.texture = item.upload_texture;
        }
        item.removed = true;
      }
    };
    if (buffer.toplevel && buffer.assigned_content_width > 0 && buffer.assigned_content_height > 0) {
      const bool retain_content = surface != nullptr && (surface->texture != nullptr || !surface->copy.empty());
      auto& updated = surface != nullptr ? *surface : scene.surfaces.emplace_back();
      updated.place(buffer, retain_content);
      if (retain_content && buffer.unmapped) {
        updated.removed = true;
        retire();
        for (auto& item : scene.surfaces) if (item.root_surface_id == buffer.surface_id) item.content_ready = true;
      }
      scene.damage_all();
      if (!scene.preparing()) redraw();
      return;
    }
    if (surface == nullptr) return;
    const auto* retained_root = scene.find(surface->root_surface_id);
    // A window that is sliding or fading out stays whole until it is gone.
    if (!surface->tag_outgoing && (retained_root == nullptr || !retained_root->removed)) {
      if (surface->toplevel && config_->animations.enabled && config_->animations.close) retire();
      else scene.surfaces.erase(scene.surfaces.begin() + (surface - scene.surfaces.data()));
    }
    scene.damage_all();
    repaint_pending_ = true;
    if (!scene.camera_frame_preparing) redraw();
    return;
  }

  const bool shm = buffer.pixels != nullptr;
  const bool supported_format = !shm || buffer.format == protocol::WL_SHM_FORMAT_ARGB8888 ||
                                buffer.format == protocol::WL_SHM_FORMAT_XRGB8888;
  if (buffer.width <= 0 || buffer.height <= 0 || !supported_format ||
      (shm && (buffer.width > std::numeric_limits<std::int32_t>::max() / 4 ||
               buffer.stride < buffer.width * 4))) {
    return;
  }
  const bool moved = surface == nullptr || surface->x != buffer.x || surface->y != buffer.y ||
                     surface->window_geometry_x != buffer.window_geometry_x ||
                     surface->window_geometry_y != buffer.window_geometry_y ||
                     surface->window_geometry_width != buffer.window_geometry_width ||
                     surface->window_geometry_height != buffer.window_geometry_height;
  auto& window = surface != nullptr ? *surface : scene.surfaces.emplace_back();
  const bool resized = window.width != buffer.width || window.height != buffer.height;
  const bool allocate_texture = resized || window.upload_texture == nullptr;
  const bool imported = window.texture != nullptr && window.texture != window.upload_texture;
  const bool full_upload = resized || window.copy.empty() || window.generation != buffer.buffer_generation || imported ||
      (renderer_ != nullptr && allocate_texture);
  window.describe(buffer);
  const auto damage = window.copy_pixels(buffer, full_upload);
  window.damage_x = damage.origin.x;
  window.damage_y = damage.origin.y;
  window.damage_width = static_cast<std::int32_t>(damage.size.width);
  window.damage_height = static_cast<std::int32_t>(damage.size.height);
  window.damaged = true;
  if (shm) {
    window.generation = buffer.buffer_generation;
    if (renderer_ != nullptr) {
      if (allocate_texture || !damage.empty()) {
        window.upload_texture = renderer_->renderer.upload(window.upload_texture, window.copy.data(),
                                                           static_cast<std::uint32_t>(buffer.width),
                                                           static_cast<std::uint32_t>(buffer.height),
                                                           static_cast<std::uint32_t>(buffer.width),
                                                           allocate_texture ? std::nullopt : std::optional<renderer::Rect>{damage});
        if (window.upload_texture == nullptr)
          std::fprintf(stderr, "zwwm: nested Vulkan: shm upload failed for surface %llu: %s\n",
                       static_cast<unsigned long long>(buffer.surface_id), renderer_->renderer.last_error().c_str());
      }
      window.texture = window.upload_texture;
    }
  } else if (renderer_ != nullptr && window.generation != buffer.buffer_generation) {
    window.texture = renderer_->renderer.import_dmabuf(*buffer.dmabuf);
    window.generation = buffer.buffer_generation;
    if (window.texture == nullptr)
      std::fprintf(stderr, "zwwm: nested Vulkan: DMA-BUF import failed for surface %llu generation %llu: %s; skipping it\n",
                   static_cast<unsigned long long>(buffer.surface_id),
                   static_cast<unsigned long long>(buffer.buffer_generation),
                   renderer_->renderer.last_error().c_str());
  }
  scene.sort();
  if (moved) scene.damage_all();
  repaint_pending_ = true;
  if (!scene.preparing()) redraw();
}

void NestedBackend::repaint_gpu() {
  if (scene_->preparing()) return;
  if (renderer_ == nullptr || vk_window_ == nullptr || frame_pending_) return;
  const std::uint64_t now = monotonic_us();
  const auto& output_config = config_->output_for(kNestedConnector);
  renderer::ZwwmOutput output;
  output.scale = output_config.scale_per_mille / 1000.0;
  const renderer::Rect area{{0, 0}, {logical_width_, logical_height_}};
  const auto tag = scene_->advance(area, now);
  auto frame = scene_->frame(*config_, output, area, tag, now);
  transform_frame(frame, output_config, {physical_width_, physical_height_});
  if (!renderer_->renderer.render(frame, vk_window_->target(), std::array<float, 4>{0.125F, 0.141F, 0.169F, 1.0F}) ||
      !request_parent_frame()) {
    last_error_ = "could not render nested Vulkan frame: " + renderer_->renderer.last_error();
    std::fprintf(stderr, "zwwm: %s\n", last_error_.c_str());
    return;
  }
  if (!vk_window_->present()) {
    last_error_ = "could not present nested Vulkan frame: " + vk_window_->last_error();
    protocol::wl_surface_commit(*parent_display_, surface_->id);
    (void)parent_display_->flush();
    return;
  }
  const auto snapshot = vk_window_->pixels();
  capture_pixels_.assign(snapshot.begin(), snapshot.end());
  capture_pending_ = !capture_pixels_.empty();
  for (auto& window : scene_->surfaces) window.damaged = false;
  repaint_pending_ = scene_->animations.active(now);
}

void NestedBackend::repaint() {
  auto& scene = *scene_;
  if (scene.preparing()) return;
  if (buffer_data_ == nullptr || !buffer_attached_ || buffer_in_flight_ || frame_pending_ || surface_ == nullptr ||
      !repaint_pending_) {
    return;
  }
  software_logical_.resize(static_cast<std::size_t>(logical_width_) * logical_height_);
  auto* destination = software_logical_.data();
  const std::uint64_t now = monotonic_us();
  const renderer::Rect area{{0, 0}, {logical_width_, logical_height_}};
  const auto tag = scene.overview ? std::nullopt : scene.animations.tag_transition(now);
  const bool tag_cleanup = !tag && std::ranges::any_of(scene.surfaces, &Surface::tag_outgoing);
  if (tag_cleanup) {
    for (const auto& window : scene.surfaces)
      if (window.tag_outgoing) scene.animations.remove(window.root_surface_id);
    std::erase_if(scene.surfaces, [](const Surface& window) { return window.tag_outgoing; });
    scene.damage_all();
  }
  const bool camera_moved = std::ranges::any_of(scene.surfaces, &Surface::camera_motion);
  scene.animate(area, tag, now, true);
  std::erase_if(scene.surfaces, [&](const Surface& window) {
    return window.removed && !scene.animations.retains(window.root_surface_id);
  });
  const bool animation_active = scene.animations.active(now);
  if (animation_active) scene.damage_all();
  const auto placement_of = [&](const Surface& root) -> std::optional<renderer::ZwwmPlacement> {
    const auto sample = scene.animations.sample(root.surface_id, now);
    if (!sample) return std::nullopt;
    const renderer::FloatRect bounds(sample->bounds);
    const auto moved = tag ? transform_tag_root(bounds, logical_width_, logical_height_, *tag, root.tag_outgoing)
                           : TagRootSample{sample->bounds, bounds, 1.0F};
    auto placement = backend_scene::placement_at(root, renderer::FloatRect(moved.bounds));
    placement.opacity = sample->opacity * moved.opacity;
    return placement;
  };
  int dirty_left = static_cast<int>(logical_width_), dirty_top = static_cast<int>(logical_height_), dirty_right = 0, dirty_bottom = 0;
  for (const auto& window : scene.surfaces) {
    if (!window.damaged) continue;
    const auto* root_it = scene.find(window.root_surface_id);
    if (root_it == nullptr || root_it->logical_width == 0 || root_it->logical_height == 0) continue;
    if (!root_it->toplevel) {
      dirty_left = std::min(dirty_left, window.x + window.damage_x); dirty_top = std::min(dirty_top, window.y + window.damage_y);
      dirty_right = std::max(dirty_right, window.x + window.damage_x + window.damage_width + 1); dirty_bottom = std::max(dirty_bottom, window.y + window.damage_y + window.damage_height + 1);
      continue;
    }
    const auto placement = placement_of(*root_it);
    if (!placement) continue;
    const auto bounds = placement->bounds(), content = placement->shown_content();
    const int content_x = content.origin.x;
    const int content_y = content.origin.y;
    const int content_w = static_cast<int>(content.size.width);
    const int content_h = static_cast<int>(content.size.height);
    if (content_w <= 0 || content_h <= 0) continue;
    if (window.toplevel) {
      dirty_left = std::min(dirty_left, bounds.origin.x);
      dirty_top = std::min(dirty_top, bounds.origin.y);
      dirty_right = std::max(dirty_right, bounds.origin.x + static_cast<int>(bounds.size.width));
      dirty_bottom = std::max(dirty_bottom, bounds.origin.y + static_cast<int>(bounds.size.height));
    } else {
      const auto geometry = window_geometry(*root_it);
      const int goal_w = root_it->assigned_content_width > 0 ? root_it->assigned_content_width : geometry.width;
      const int goal_h = root_it->assigned_content_height > 0 ? root_it->assigned_content_height : geometry.height;
      const int relative_x = window.x - root_it->x - geometry.x;
      const int relative_y = window.y - root_it->y - geometry.y;
      dirty_left = std::min(dirty_left, content_x + (relative_x + window.damage_x) * content_w / goal_w);
      dirty_top = std::min(dirty_top, content_y + (relative_y + window.damage_y) * content_h / goal_h);
      dirty_right = std::max(dirty_right, content_x + (relative_x + window.damage_x + window.damage_width + 1) * content_w / goal_w);
      dirty_bottom = std::max(dirty_bottom, content_y + (relative_y + window.damage_y + window.damage_height + 1) * content_h / goal_h);
    }
  }
  if (animation_active || tag_cleanup || camera_moved || scene.overview || overview_dirty_) {
    dirty_left = 0;
    dirty_top = 0;
    dirty_right = static_cast<int>(logical_width_);
    dirty_bottom = static_cast<int>(logical_height_);
  }
  dirty_left = std::clamp(dirty_left, 0, static_cast<int>(logical_width_)); dirty_top = std::clamp(dirty_top, 0, static_cast<int>(logical_height_));
  dirty_right = std::clamp(dirty_right, dirty_left, static_cast<int>(logical_width_)); dirty_bottom = std::clamp(dirty_bottom, dirty_top, static_cast<int>(logical_height_));
  for (int y = dirty_top; y < dirty_bottom; ++y) std::fill_n(destination + static_cast<std::size_t>(y) * logical_width_ + dirty_left, dirty_right - dirty_left, 0xff20242bU);
  overview_dirty_ = false;
  if (scene.overview) {
    renderer::FramePlan cards;
    scene.draw_overview_cards(cards, area, *config_);
    for (const auto& draw : cards.draws) {
      const int left = draw.bounds.origin.x, top = draw.bounds.origin.y;
      const int right = left + static_cast<int>(draw.bounds.size.width), bottom = top + static_cast<int>(draw.bounds.size.height);
      const auto color = 0xff000000U | (static_cast<unsigned>(draw.color[0] * 255) << 16) |
          (static_cast<unsigned>(draw.color[1] * 255) << 8) | static_cast<unsigned>(draw.color[2] * 255);
      const auto inside = [](double x, double y, double l, double t, double r, double b, double radius) {
        if (x < l || y < t || x >= r || y >= b) return false;
        radius = std::max(0.0, std::min({radius, (r - l) / 2, (b - t) / 2}));
        const double dx = std::max({l + radius - x, x - (r - radius), 0.0});
        const double dy = std::max({t + radius - y, y - (b - radius), 0.0});
        return dx * dx + dy * dy <= radius * radius;
      };
      const double opacity = std::clamp(static_cast<double>(draw.opacity), 0.0, 1.0);
      for (int y = std::max(dirty_top, top); y < std::min(dirty_bottom, bottom); ++y)
        for (int x = std::max(dirty_left, left); x < std::min(dirty_right, right); ++x) {
          if (!inside(x + 0.5, y + 0.5, left, top, right, bottom, draw.corner_radius)) continue;
          if (draw.border_width > 0 && inside(x + 0.5, y + 0.5, left + 2, top + 2, right - 2, bottom - 2, draw.corner_radius - 2)) continue;
          auto& pixel = destination[static_cast<std::size_t>(y) * logical_width_ + x];
          unsigned blended = 0xff000000U;
          for (const unsigned shift : {0U, 8U, 16U}) {
            const auto component = std::lround(((pixel >> shift) & 255U) * (1 - opacity) + ((color >> shift) & 255U) * opacity);
            blended |= static_cast<unsigned>(component) << shift;
          }
          pixel = blended;
        }
    }
  }
  for (const auto& window : scene.surfaces) {
    const auto* root_it = scene.find(window.root_surface_id);
    if (root_it == nullptr || !root_it->content_ready || root_it->logical_width == 0 || root_it->logical_height == 0) continue;
    if (!root_it->toplevel) {
      const auto paint = [&](OverviewTransform transform, renderer::Rect clip, int radius = 0) {
        const auto card = clip;
        const auto projected = overview_project({{window.x, window.y}, {static_cast<unsigned>(window.logical_width), static_cast<unsigned>(window.logical_height)}}, transform);
        clip = overlap(clip, projected);
        const int right = clip.origin.x + static_cast<int>(clip.size.width), bottom = clip.origin.y + static_cast<int>(clip.size.height);
        for (int y = std::max(dirty_top, clip.origin.y); y < std::min(dirty_bottom, bottom); ++y)
          for (int x = std::max(dirty_left, clip.origin.x); x < std::min(dirty_right, right); ++x) {
            if (radius > 0 && !inside_rounded_rect(x, y, card.origin.x, card.origin.y, card.size.width, card.size.height, radius)) continue;
            const double local_x = (x + 0.5 - transform.x) / transform.scale - window.x;
            const double local_y = (y + 0.5 - transform.y) / transform.scale - window.y;
            const int sx = static_cast<int>((window.source_left + (window.source_right - window.source_left) * local_x / window.logical_width) * window.width);
            const int sy = static_cast<int>((window.source_top + (window.source_bottom - window.source_top) * local_y / window.logical_height) * window.height);
            if (sx < 0 || sy < 0 || sx >= window.width || sy >= window.height) continue;
            const auto pixel = window.copy[static_cast<std::size_t>(sy) * window.width + sx] | (window.format == protocol::WL_SHM_FORMAT_XRGB8888 ? 0xff000000U : 0U);
            destination[static_cast<std::size_t>(y) * logical_width_ + x] = source_over(destination[static_cast<std::size_t>(y) * logical_width_ + x], apply_opacity(pixel, window.compositor_opacity));
          }
      };
      if (scene.overview && root_it->layer_surface) {
        const int radius = static_cast<int>(std::lround(config_->overview_scene_radius * scene.overview_progress));
        for (int card = 1; card <= 9; ++card)
          paint(scene.overview_view(area, card, *config_), scene.overview_card(area, card, *config_), radius);
      } else paint({}, area);
      continue;
    }
    const auto placement = placement_of(*root_it);
    if (!placement) continue;
    const auto bounds = placement->bounds(), content = placement->shown_content();
    const int content_x = content.origin.x, content_y = content.origin.y;
    const int content_w = static_cast<int>(content.size.width), content_h = static_cast<int>(content.size.height);
    if (content_w <= 0 || content_h <= 0) continue;
    const float opacity = placement->opacity * window.compositor_opacity;
    const float decoration_scale = placement->scale();
    const int border_width = std::max(0, static_cast<int>(std::lround(config_->border_width() * decoration_scale)));
    const int inner_radius = std::max(0, static_cast<int>(std::lround(config_->radius() * decoration_scale)));
    const int outer_radius = inner_radius + border_width;
    const auto geometry = window.toplevel ? window_geometry(window) : window_geometry(*root_it);
    const int goal_w = root_it->assigned_content_width > 0 ? root_it->assigned_content_width : geometry.width;
    const int goal_h = root_it->assigned_content_height > 0 ? root_it->assigned_content_height : geometry.height;
    const int relative_x = window.x - root_it->x;
    const int relative_y = window.y - root_it->y;
    const int draw_x = window.toplevel ? content_x : content_x + (relative_x - geometry.x) * content_w / goal_w;
    const int draw_y = window.toplevel ? content_y : content_y + (relative_y - geometry.y) * content_h / goal_h;
    const int draw_width = window.toplevel ? std::max(1, geometry.width * content_w / goal_w) : std::max(1, window.logical_width * content_w / goal_w);
    const int draw_height = window.toplevel ? std::max(1, geometry.height * content_h / goal_h) : std::max(1, window.logical_height * content_h / goal_h);
    renderer::Rect scene_clip{{dirty_left, dirty_top}, {static_cast<unsigned>(dirty_right - dirty_left), static_cast<unsigned>(dirty_bottom - dirty_top)}};
    const int scene_right = scene_clip.origin.x + static_cast<int>(scene_clip.size.width), scene_bottom = scene_clip.origin.y + static_cast<int>(scene_clip.size.height);
    const int clip_left = window.popup ? scene_clip.origin.x : std::max(scene_clip.origin.x, content_x);
    const int clip_top = window.popup ? scene_clip.origin.y : std::max(scene_clip.origin.y, content_y);
    const int clip_right = window.popup ? scene_right : std::min(scene_right, content_x + content_w);
    const int clip_bottom = window.popup ? scene_bottom : std::min(scene_bottom, content_y + content_h);
    for (int y = std::max(clip_top, draw_y); y < std::min(clip_bottom, draw_y + draw_height); ++y) for (int x = std::max(clip_left, draw_x); x < std::min(clip_right, draw_x + draw_width); ++x) {
       const int logical_x = window.toplevel ? geometry.x + (x - content_x) * goal_w / content_w :
                                                 (x - content_x) * goal_w / content_w + geometry.x - relative_x;
       const int logical_y = window.toplevel ? geometry.y + (y - content_y) * goal_h / content_h :
                                                 (y - content_y) * goal_h / content_h + geometry.y - relative_y;
       const int sx = static_cast<int>((window.source_left + (window.source_right - window.source_left) * logical_x / window.logical_width) * window.width);
       const int sy = static_cast<int>((window.source_top + (window.source_bottom - window.source_top) * logical_y / window.logical_height) * window.height);
      const int content_radius = root_it->fullscreen ? 0 : window.toplevel ? std::max(0, inner_radius - 1) : inner_radius;
      const bool inside_shape = window.popup ||
          (inside_rounded_rect(x, y, bounds.origin.x, bounds.origin.y,
                               static_cast<int>(bounds.size.width), static_cast<int>(bounds.size.height), outer_radius) &&
           inside_rounded_rect(x, y, content_x, content_y, content_w, content_h, content_radius));
      if (sx >= 0 && sy >= 0 && sx < window.width && sy < window.height && inside_shape)
        destination[static_cast<std::size_t>(y) * logical_width_ + x] =
            source_over(destination[static_cast<std::size_t>(y) * logical_width_ + x],
                        apply_opacity(window.copy[static_cast<std::size_t>(sy) * window.width + sx] |
                                          (window.format == protocol::WL_SHM_FORMAT_XRGB8888 ? 0xff000000U : 0U),
                                      opacity));
    }
    if (window.toplevel && !root_it->fullscreen && border_width > 0) {
      const auto border = apply_opacity(premultiplied(window.focused ? config_->decoration.focused_border_color
                                                                     : config_->decoration.border_color),
                                        placement->opacity);
      for (int y = std::max(scene_clip.origin.y, bounds.origin.y); y < std::min(scene_bottom, bounds.origin.y + static_cast<int>(bounds.size.height)); ++y) {
        for (int x = std::max(scene_clip.origin.x, bounds.origin.x); x < std::min(scene_right, bounds.origin.x + static_cast<int>(bounds.size.width)); ++x) {
          if (inside_rounded_rect(x, y, bounds.origin.x, bounds.origin.y,
                                  static_cast<int>(bounds.size.width), static_cast<int>(bounds.size.height), outer_radius) &&
              !inside_rounded_rect(x, y, content_x, content_y, content_w, content_h, inner_radius)) {
            destination[static_cast<std::size_t>(y) * logical_width_ + x] =
                source_over(destination[static_cast<std::size_t>(y) * logical_width_ + x], border);
          }
        }
      }
    }
  }
  for (auto& window : scene.surfaces) window.damaged = false;
  auto* output = static_cast<std::uint32_t*>(buffer_data_);
  for (std::uint32_t y = 0; y < physical_height_; ++y) {
    for (std::uint32_t x = 0; x < physical_width_; ++x) {
      auto logical = config_->output_for(kNestedConnector).physical_to_logical({static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)},
                                                          {physical_width_, physical_height_});
      logical.x = std::clamp(logical.x, 0, static_cast<std::int32_t>(logical_width_) - 1);
      logical.y = std::clamp(logical.y, 0, static_cast<std::int32_t>(logical_height_) - 1);
      output[static_cast<std::size_t>(y) * physical_width_ + x] =
          destination[static_cast<std::size_t>(logical.y) * logical_width_ + logical.x];
    }
  }
  if (compositor_version_ >= 4) {
    protocol::wl_surface_damage_buffer(*parent_display_, surface_->id, 0, 0,
                                       physical_width_, physical_height_);
  } else {
    protocol::wl_surface_damage(*parent_display_, surface_->id, 0, 0,
                                physical_width_, physical_height_);
  }
  if (!request_parent_frame()) return;
  buffer_in_flight_ = true;
  protocol::wl_surface_commit(*parent_display_, surface_->id);
  capture_pixels_.assign(output, output + static_cast<std::size_t>(physical_width_) * physical_height_);
  capture_pending_ = true;
  repaint_pending_ = scene.animations.active(now);
  (void)parent_display_->flush();
}

bool NestedBackend::request_parent_frame() {
  if (surface_ == nullptr || frame_callback_ != nullptr) return false;
  const std::uint32_t callback_id =
      protocol::wl_surface_frame(*parent_display_, surface_->id);
  frame_callback_ = parent_display_->find_proxy(callback_id);
  if (frame_callback_ == nullptr) return false;
  frame_callback_->set_observer(protocol::wl_callback_observer(FrameObserver{this}));
  frame_pending_ = true;
  return true;
}

void NestedBackend::RegistryObserver::global(zwayland::client::Proxy&, std::uint32_t name,
                                              std::string interface,
                                              std::uint32_t version) const {
  if (interface == protocol::wl_compositor_interface.name && backend->compositor_ == nullptr) {
    backend->compositor_version_ = std::min(version, 4U);
    backend->compositor_ = client_core::bind(
        *backend->parent_display_, *backend->registry_, name,
        protocol::wl_compositor_interface, backend->compositor_version_);
  } else if (interface == protocol::wl_shm_interface.name && backend->shm_ == nullptr) {
    backend->shm_ = client_core::bind(*backend->parent_display_, *backend->registry_,
                                      name, protocol::wl_shm_interface, 1);
  } else if (interface == protocol::xdg_wm_base_interface.name && backend->wm_base_ == nullptr) {
    backend->wm_base_ = client_core::bind(*backend->parent_display_, *backend->registry_,
                                          name, protocol::xdg_wm_base_interface, 1);
    if (backend->wm_base_ != nullptr)
      backend->wm_base_->set_observer(protocol::xdg_wm_base_observer(WmBaseObserver{backend}));
  } else if (interface == protocol::wl_seat_interface.name && backend->seat_ == nullptr) {
    backend->seat_ = client_core::bind(*backend->parent_display_, *backend->registry_,
                                       name, protocol::wl_seat_interface,
                                       std::min(version, 5U));
    if (backend->seat_ != nullptr)
      backend->seat_->set_observer(protocol::wl_seat_observer(SeatObserver{backend}));
  }
}

void NestedBackend::RegistryObserver::global_remove(zwayland::client::Proxy&,
                                                     std::uint32_t) const {}

void NestedBackend::WmBaseObserver::ping(zwayland::client::Proxy& wm_base,
                                         std::uint32_t serial) const {
  protocol::xdg_wm_base_pong(*backend->parent_display_, wm_base.id, serial);
}

void NestedBackend::XdgSurfaceObserver::configure(zwayland::client::Proxy& surface,
                                                  std::uint32_t serial) const {
  protocol::xdg_surface_ack_configure(*backend->parent_display_, surface.id, serial);
  if (!backend->gpu_initialization_attempted_) {
    backend->gpu_initialization_attempted_ = true;
    const char* requested_renderer = std::getenv("ZWWM_RENDERER");
    const bool force_shm = requested_renderer != nullptr && std::strcmp(requested_renderer, "shm") == 0;
    if (!force_shm && backend->create_gpu_surface()) {
      std::fprintf(stderr, "zwwm: nested renderer=Vulkan (%s)\n",
                   backend->vk_window_->device()->name().c_str());
      backend->buffer_attached_ = true;
      backend->publish_dmabuf_importer();
      backend->repaint_pending_ = true;
      backend->repaint_gpu();
      return;
    }
  }
  if (!backend->buffer_attached_ && backend->create_buffer()) {
    std::fputs("zwwm: nested renderer=SHM\n", stderr);
    protocol::wl_surface_attach(*backend->parent_display_, backend->surface_->id,
                                backend->buffer_, 0, 0);
    if (backend->compositor_version_ >= 4) {
       protocol::wl_surface_damage_buffer(*backend->parent_display_, backend->surface_->id,
                                          0, 0, backend->physical_width_, backend->physical_height_);
    } else {
       protocol::wl_surface_damage(*backend->parent_display_, backend->surface_->id,
                                   0, 0, backend->physical_width_, backend->physical_height_);
    }
    backend->buffer_attached_ = true;
    backend->repaint_pending_ = true;
    backend->repaint();
  }
}

void NestedBackend::BufferObserver::release(zwayland::client::Proxy&) const {
  backend->buffer_in_flight_ = false;
  backend->repaint();
}

void NestedBackend::FrameObserver::done(zwayland::client::Proxy& callback,
                                        std::uint32_t) const {
  if (backend->frame_callback_ == &callback) backend->frame_callback_ = nullptr;
  backend->frame_pending_ = false;
  if (backend->capture_pending_) {
    backend->capture_ready_ = true;
    backend->capture_pending_ = false;
  }
  if (backend->presentation_observer_ != nullptr) {
    backend->presentation_observer_(backend->presentation_observer_data_);
  }
  if (backend->repaint_pending_) {
    if (backend->renderer_ != nullptr) backend->repaint_gpu(); else backend->repaint();
  }
}

void NestedBackend::SeatObserver::capabilities(zwayland::client::Proxy& seat,
                                                 std::uint32_t capabilities) const {
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_TOUCH) != 0 && backend->touch_ == nullptr) {
    const auto id = protocol::wl_seat_get_touch(*backend->parent_display_, seat.id);
    backend->touch_ = backend->parent_display_->find_proxy(id);
    if (backend->touch_ != nullptr)
      backend->touch_->set_observer(protocol::wl_touch_observer(TouchObserver{backend}));
  }
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_TOUCH) == 0 && backend->touch_ != nullptr) {
    protocol::wl_touch_release(*backend->parent_display_, backend->touch_->id);
    backend->touch_ = nullptr;
    if (backend->input_target_ != nullptr) backend->input_target_->touch_cancel();
  }
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_POINTER) != 0 && backend->pointer_ == nullptr) {
    const auto id = protocol::wl_seat_get_pointer(*backend->parent_display_, seat.id);
    backend->pointer_ = backend->parent_display_->find_proxy(id);
    if (backend->pointer_ != nullptr)
      backend->pointer_->set_observer(protocol::wl_pointer_observer(PointerObserver{backend}));
  }
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_POINTER) == 0 && backend->pointer_ != nullptr) {
    protocol::wl_pointer_release(*backend->parent_display_, backend->pointer_->id);
    backend->pointer_ = nullptr;
    backend->pending_axes_.clear();
    if (backend->input_target_ != nullptr) backend->input_target_->pointer_leave();
  }
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_KEYBOARD) != 0 && backend->keyboard_ == nullptr) {
    const auto id = protocol::wl_seat_get_keyboard(*backend->parent_display_, seat.id);
    backend->keyboard_ = backend->parent_display_->find_proxy(id);
    if (backend->keyboard_ != nullptr)
      backend->keyboard_->set_observer(protocol::wl_keyboard_observer(KeyboardObserver{backend}));
  }
  if ((capabilities & protocol::WL_SEAT_CAPABILITY_KEYBOARD) == 0 && backend->keyboard_ != nullptr) {
    protocol::wl_keyboard_release(*backend->parent_display_, backend->keyboard_->id);
    backend->keyboard_ = nullptr;
    if (backend->input_target_ != nullptr) backend->input_target_->input_reset();
  }
}

void NestedBackend::SeatObserver::name(zwayland::client::Proxy&, std::string) const {}

void NestedBackend::PointerObserver::enter(zwayland::client::Proxy&, std::uint32_t,
                                            zwayland::client::Proxy*, double x,
                                            double y) const {
  backend->deliver_pointer_motion(0, static_cast<std::int32_t>(std::lround(x)),
                                  static_cast<std::int32_t>(std::lround(y)));
}
void NestedBackend::PointerObserver::leave(zwayland::client::Proxy&, std::uint32_t,
                                            zwayland::client::Proxy*) const {
  if (backend->input_target_ != nullptr) backend->input_target_->pointer_leave();
}
void NestedBackend::PointerObserver::motion(zwayland::client::Proxy&, std::uint32_t time,
                                             double x, double y) const {
  backend->deliver_pointer_motion(time, static_cast<std::int32_t>(std::lround(x)),
                                  static_cast<std::int32_t>(std::lround(y)));
}
void NestedBackend::PointerObserver::button(zwayland::client::Proxy&, std::uint32_t,
                                             std::uint32_t time, std::uint32_t button,
                                             std::uint32_t state) const {
  if (backend->input_target_ != nullptr) backend->input_target_->pointer_button(time, button, state);
}
void NestedBackend::PointerObserver::axis(zwayland::client::Proxy&, std::uint32_t time,
                                           std::uint32_t axis, double value) const {
  backend->pending_axes_.push_back({time, axis, backend->axis_source_,
      protocol::WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL, value});
}
void NestedBackend::PointerObserver::frame(zwayland::client::Proxy&) const {
  if (backend->input_target_ != nullptr)
    for (const auto& axis : backend->pending_axes_)
      backend->input_target_->pointer_axis(axis.time, axis.axis, axis.value, axis.source,
          axis.discrete, axis.value120, axis.stop, axis.relative_direction);
  backend->pending_axes_.clear();
}
void NestedBackend::PointerObserver::axis_source(zwayland::client::Proxy&,
                                                  std::uint32_t source) const { backend->axis_source_ = source; }
void NestedBackend::PointerObserver::axis_stop(zwayland::client::Proxy&, std::uint32_t time,
                                                std::uint32_t axis) const {
  backend->pending_axes_.push_back({time, axis, backend->axis_source_,
      protocol::WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL, 0, 0, 0, true});
}
void NestedBackend::PointerObserver::axis_discrete(zwayland::client::Proxy&, std::uint32_t axis,
                                                    std::int32_t discrete) const {
  for (auto it = backend->pending_axes_.rbegin(); it != backend->pending_axes_.rend(); ++it)
    if (it->axis == axis) { it->discrete = discrete; break; }
}
void NestedBackend::PointerObserver::axis_value120(zwayland::client::Proxy&, std::uint32_t axis,
                                                    std::int32_t value120) const {
  for (auto it = backend->pending_axes_.rbegin(); it != backend->pending_axes_.rend(); ++it)
    if (it->axis == axis) { it->value120 = value120; break; }
}
void NestedBackend::PointerObserver::axis_relative_direction(zwayland::client::Proxy&,
    std::uint32_t axis, std::uint32_t direction) const {
  for (auto it = backend->pending_axes_.rbegin(); it != backend->pending_axes_.rend(); ++it)
    if (it->axis == axis) { it->relative_direction = direction; break; }
}
void NestedBackend::PointerObserver::warp(zwayland::client::Proxy&, double x,
                                           double y) const {
  backend->deliver_pointer_motion(0, static_cast<std::int32_t>(std::lround(x)),
                                  static_cast<std::int32_t>(std::lround(y)));
}
void NestedBackend::KeyboardObserver::enter(zwayland::client::Proxy&, std::uint32_t,
    zwayland::client::Proxy*, std::span<const std::byte>) const {}
void NestedBackend::KeyboardObserver::keymap(zwayland::client::Proxy&, std::uint32_t,
                                              int fd, std::uint32_t) const { close(fd); }
void NestedBackend::KeyboardObserver::leave(zwayland::client::Proxy&, std::uint32_t,
                                             zwayland::client::Proxy*) const {
  if (backend->input_target_ != nullptr) backend->input_target_->input_reset(true);
}
void NestedBackend::KeyboardObserver::key(zwayland::client::Proxy&, std::uint32_t,
    std::uint32_t time, std::uint32_t key, std::uint32_t state) const {
  if (backend->input_target_ != nullptr) backend->input_target_->keyboard_key(time, key, state);
}
void NestedBackend::KeyboardObserver::modifiers(zwayland::client::Proxy&, std::uint32_t,
    std::uint32_t depressed, std::uint32_t latched, std::uint32_t locked,
    std::uint32_t group) const {
  if (backend->input_target_ != nullptr)
    backend->input_target_->keyboard_modifiers(depressed, latched, locked, group);
}
void NestedBackend::KeyboardObserver::repeat_info(zwayland::client::Proxy&, std::int32_t rate,
                                                   std::int32_t delay) const {
  if (backend->input_target_ != nullptr) backend->input_target_->keyboard_repeat_info(rate, delay);
}

void NestedBackend::deliver_pointer_motion(std::uint32_t time, std::int32_t x, std::int32_t y) {
  const auto logical_point = config_->output_for(kNestedConnector).physical_to_logical({x, y}, {physical_width_, physical_height_});
  const int px = std::clamp(logical_point.x, 0, static_cast<int>(logical_width_) - 1), py = std::clamp(logical_point.y, 0, static_cast<int>(logical_height_) - 1);
  auto& cursor = embedded_cursors[this];
  cursor.x = px;
  cursor.y = py;
  if (input_target_ == nullptr) return;
  input_target_->pointer_motion_global(time, px, py);
}

bool NestedBackend::create_surface() {
  const auto surface_id = protocol::wl_compositor_create_surface(
      *parent_display_, compositor_->id);
  surface_ = parent_display_->find_proxy(surface_id);
  if (surface_ == nullptr) {
    last_error_ = "could not create parent Wayland surface";
    return false;
  }
  const auto region_id = protocol::wl_compositor_create_region(
      *parent_display_, compositor_->id);
  auto* opaque = parent_display_->find_proxy(region_id);
  if (opaque == nullptr) {
    last_error_ = "could not create parent opaque region";
    return false;
  }
  protocol::wl_region_add(*parent_display_, opaque->id, 0, 0,
                          static_cast<std::int32_t>(physical_width_),
                          static_cast<std::int32_t>(physical_height_));
  protocol::wl_surface_set_opaque_region(*parent_display_, surface_->id, opaque);
  protocol::wl_region_destroy(*parent_display_, opaque->id);
  const auto xdg_surface_id = protocol::xdg_wm_base_get_xdg_surface(
      *parent_display_, wm_base_->id, surface_);
  xdg_surface_ = parent_display_->find_proxy(xdg_surface_id);
  if (xdg_surface_ == nullptr) {
    last_error_ = "could not create parent xdg surface";
    return false;
  }
  xdg_surface_->set_observer(protocol::xdg_surface_observer(XdgSurfaceObserver{this}));
  const auto toplevel_id = protocol::xdg_surface_get_toplevel(
      *parent_display_, xdg_surface_->id);
  toplevel_ = parent_display_->find_proxy(toplevel_id);
  if (toplevel_ == nullptr) {
    last_error_ = "could not create parent xdg toplevel";
    return false;
  }
  protocol::xdg_toplevel_set_title(*parent_display_, toplevel_->id, "zwwm nested");
  protocol::xdg_toplevel_set_app_id(*parent_display_, toplevel_->id,
                                    "org.zwwm.Compositor");
  protocol::wl_surface_commit(*parent_display_, surface_->id);
  (void)parent_display_->flush();
  return true;
}

bool NestedBackend::create_buffer() {
  const int stride = static_cast<int>(physical_width_) * 4;
  buffer_size_ = static_cast<std::size_t>(stride) * physical_height_;
  buffer_fd_.reset(create_anonymous_file());
  if (!buffer_fd_ || ftruncate(buffer_fd_.get(), static_cast<off_t>(buffer_size_)) < 0) {
    last_error_ = "could not allocate parent Wayland buffer";
    release_buffer();
    return false;
  }
  buffer_data_ = mmap(nullptr, buffer_size_, PROT_READ | PROT_WRITE, MAP_SHARED, buffer_fd_.get(), 0);
  if (buffer_data_ == MAP_FAILED) {
    buffer_data_ = nullptr;
    last_error_ = "could not map parent Wayland buffer";
    release_buffer();
    return false;
  }
  auto* pixels = static_cast<std::uint32_t*>(buffer_data_);
  for (std::uint32_t y = 0; y < physical_height_; ++y) {
    for (std::uint32_t x = 0; x < physical_width_; ++x) {
      const bool border = x < 12 || x >= physical_width_ - std::min(12U, physical_width_) || y < 12 || y >= physical_height_ - std::min(12U, physical_height_);
      const bool stripe = ((x / 48) + (y / 48)) % 2 == 0;
      pixels[static_cast<std::size_t>(y) * physical_width_ + x] = border ? 0xffe8a317U : (stripe ? 0xff243b53U : 0xff355c7dU);
    }
  }
  UniqueFd transferred_fd(fcntl(buffer_fd_.get(), F_DUPFD_CLOEXEC, 0));
  if (!transferred_fd) {
    last_error_ = "could not duplicate parent Wayland buffer descriptor";
    release_buffer();
    return false;
  }
  const auto pool_id = protocol::wl_shm_create_pool(
      *parent_display_, shm_->id, transferred_fd.get(), static_cast<int>(buffer_size_));
  buffer_pool_ = parent_display_->find_proxy(pool_id);
  if (buffer_pool_ != nullptr) {
    const auto buffer_id = protocol::wl_shm_pool_create_buffer(
        *parent_display_, buffer_pool_->id, 0, physical_width_, physical_height_,
        stride, protocol::WL_SHM_FORMAT_ARGB8888);
    buffer_ = parent_display_->find_proxy(buffer_id);
  }
  if (buffer_ == nullptr) {
    last_error_ = "could not create parent Wayland buffer";
    release_buffer();
    return false;
  }
  buffer_->set_observer(protocol::wl_buffer_observer(BufferObserver{this}));
  return true;
}

bool NestedBackend::create_gpu_surface() {
  std::string error;
  auto device = vlk::Device::create({}, &error);
  if (device != nullptr)
    vk_window_ = vlk::Window::create(device, *parent_display_, *surface_, *shm_, physical_width_, physical_height_,
                                     &error);
  if (vk_window_ == nullptr) {
    last_error_ = "Vulkan presentation initialization failed: " + error;
    std::fprintf(stderr, "zwwm: nested Vulkan: %s\n", last_error_.c_str());
    return false;
  }
  renderer_ = std::make_unique<renderer_holder>();
  if (!renderer_->renderer.initialize(std::move(device))) {
    last_error_ = "Vulkan renderer initialization failed: " + renderer_->renderer.last_error();
    std::fprintf(stderr, "zwwm: nested Vulkan: %s\n", last_error_.c_str());
    release_gpu_surface();
    return false;
  }
  {
    renderer::ShaderSources sources;
    std::string shader_error;
    if (load_shader_sources(*config_, &sources, &shader_error) &&
        renderer_->renderer.prepare_shaders(sources))
      renderer_->renderer.commit_shaders();
    else
      startup_shader_error_ = shader_error.empty() ? renderer_->renderer.last_error() : shader_error;
  }
  if (renderer_->renderer.dmabuf_formats().empty())
    std::fputs("zwwm: nested Vulkan: DMA-BUF import is unavailable; clients fall back to wl_shm\n", stderr);
  publish_dmabuf_importer();
  return true;
}

void NestedBackend::release_gpu_surface() {
  capture_ready_ = false;
  capture_pending_ = false;
  capture_pixels_.clear();
  for (auto& window : scene_->surfaces) {
    window.texture.reset();
    window.upload_texture.reset();
  }
  if (renderer_ != nullptr) renderer_->renderer.shutdown();
  renderer_.reset();
  vk_window_.reset();
}

bool NestedBackend::arm_parent_display() {
  if (parent_display_ == nullptr) return false;
  (void)parent_display_->flush();
  event_loop_->update_fd(parent_display_->fd(),
      EPOLLIN | EPOLLHUP | EPOLLERR |
      (parent_display_->wants_write() ? static_cast<std::uint32_t>(EPOLLOUT) : 0U));
  return true;
}

void NestedBackend::disarm_parent_display() {
  parent_read_prepared_ = false;
}

void NestedBackend::release_buffer() {
  capture_ready_ = false;
  capture_pending_ = false;
  capture_pixels_.clear();
  if (buffer_ != nullptr) {
    protocol::wl_buffer_destroy(*parent_display_, buffer_->id);
    buffer_ = nullptr;
  }
  if (buffer_pool_ != nullptr) {
    protocol::wl_shm_pool_destroy(*parent_display_, buffer_pool_->id);
    buffer_pool_ = nullptr;
  }
  if (buffer_data_ != nullptr) {
    (void)munmap(buffer_data_, buffer_size_);
    buffer_data_ = nullptr;
  }
  buffer_fd_.reset();
  buffer_size_ = 0;
  buffer_attached_ = false;
  buffer_in_flight_ = false;
  repaint_pending_ = false;
  scene_->surfaces.clear();
}

void NestedBackend::release_wayland_objects() {
  if (touch_ != nullptr && parent_display_ != nullptr) {
    protocol::wl_touch_release(*parent_display_, touch_->id);
    touch_ = nullptr;
    if (input_target_ != nullptr) input_target_->touch_cancel();
  }
  release_gpu_surface();
  if (frame_callback_ != nullptr) {
    parent_display_->destroy_proxy(frame_callback_->id);
    frame_callback_ = nullptr;
  }
  frame_pending_ = false;
  if (keyboard_ != nullptr) {
    protocol::wl_keyboard_release(*parent_display_, keyboard_->id);
    keyboard_ = nullptr;
  }
  if (pointer_ != nullptr) {
    protocol::wl_pointer_release(*parent_display_, pointer_->id);
    pointer_ = nullptr;
  }
  if (seat_ != nullptr) {
    protocol::wl_seat_release(*parent_display_, seat_->id);
    seat_ = nullptr;
  }
  if (toplevel_ != nullptr) {
    protocol::xdg_toplevel_destroy(*parent_display_, toplevel_->id);
    toplevel_ = nullptr;
  }
  if (xdg_surface_ != nullptr) {
    protocol::xdg_surface_destroy(*parent_display_, xdg_surface_->id);
    xdg_surface_ = nullptr;
  }
  if (surface_ != nullptr) {
    protocol::wl_surface_destroy(*parent_display_, surface_->id);
    surface_ = nullptr;
  }
  release_buffer();
  if (wm_base_ != nullptr) {
    protocol::xdg_wm_base_destroy(*parent_display_, wm_base_->id);
    wm_base_ = nullptr;
  }
  if (shm_ != nullptr) {
    parent_display_->destroy_proxy(shm_->id);
    shm_ = nullptr;
  }
  if (compositor_ != nullptr) {
    parent_display_->destroy_proxy(compositor_->id);
    compositor_ = nullptr;
  }
  if (registry_ != nullptr) {
    parent_display_->destroy_proxy(registry_->id);
    registry_ = nullptr;
  }
}

}  // namespace zwwm
