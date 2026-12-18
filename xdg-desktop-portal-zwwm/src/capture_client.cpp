#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "capture_client.hpp"

#include <ext-zwwm-toplevels-unstable-v1-zwayland-client.hpp>
#include <linux-dmabuf-zwayland-client.hpp>
#include <zwwm-screencopy-view-unstable-v1-zwayland-client.hpp>
#include <zwayland/client/core.hpp>
#include <zwayland/wire/message.hpp>

#include "loop.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

namespace protocol = zwayland::generated;

constexpr std::uint32_t kMagic = 0x5a574350U;
enum class BootstrapType : std::uint32_t { attach = 1, ready = 2 };
struct BootstrapMessage {
  std::uint32_t magic = kMagic;
  BootstrapType type = BootstrapType::attach;
};

bool sendBootstrap(int socket, const BootstrapMessage& message, int fd) {
  iovec io{.iov_base = const_cast<BootstrapMessage*>(&message), .iov_len = sizeof(message)};
  msghdr header{};
  header.msg_iov = &io;
  header.msg_iovlen = 1;
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
  header.msg_control = control;
  header.msg_controllen = sizeof(control);
  auto* cmsg = CMSG_FIRSTHDR(&header);
  cmsg->cmsg_level = SOL_SOCKET;
  cmsg->cmsg_type = SCM_RIGHTS;
  cmsg->cmsg_len = CMSG_LEN(sizeof(int));
  std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
  return sendmsg(socket, &header, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(message));
}

bool receiveBootstrap(int socket, BootstrapMessage& message) {
  return recv(socket, &message, sizeof(message), 0) == static_cast<ssize_t>(sizeof(message)) &&
         message.magic == kMagic;
}

}  // namespace

struct CaptureClient::Impl {
  struct Frame {
    Impl* owner = nullptr;
    std::uint64_t id = 0;
    zwayland::client::Proxy* frame = nullptr;
    zwayland::client::Proxy* buffer = nullptr;
    void* mapping = nullptr;
    std::size_t size = 0;
    std::uint32_t width = 0, height = 0, stride = 0, format = 0, flags = 0;
    std::optional<DmabufTarget> target;
    std::vector<std::uint32_t> dmabufFormats;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabufModifiers;
    std::optional<dev_t> dmabufDevice;
    std::uint32_t referenceLuminance = 0, maximumLuminance = 0;
    bool hdr = false;
    bool copySent = false, toTarget = false, unrendered = false;
  };
  struct Toplevel {
    Impl* owner = nullptr;
    zwayland::client::Proxy* handle = nullptr;
    ToplevelSource source;
    zwayland::client::Proxy* output = nullptr;
    bool closed = false;
  };
  struct Output {
    Impl* owner = nullptr;
    std::uint32_t registryName = 0;
    zwayland::client::Proxy* proxy = nullptr;
    std::string make;
    std::string model;
    std::string name;
    std::string description;
    int x = 0, y = 0, width = 0, height = 0, scale = 1,
        transform = static_cast<int>(protocol::WL_OUTPUT_TRANSFORM_NORMAL);
    std::uint32_t refresh = 0;
  };

  CaptureClient* q = nullptr;
  Loop* loop = nullptr;
  zwayland::wire::FileDescriptor capability;
  std::unique_ptr<zwayland::client::Display> display;
  zwayland::client::Proxy* registry = nullptr;
  zwayland::client::Proxy* shm = nullptr;
  zwayland::client::Proxy* screencopy = nullptr;
  zwayland::client::Proxy* toplevelManager = nullptr;
  zwayland::client::Proxy* dmabuf = nullptr;
  std::unordered_map<std::uint64_t, zwayland::client::Proxy*> targets;
  std::uint32_t screencopyName = 0, toplevelName = 0;
  std::string error;
  bool unavailable = false;
  bool flushQueued = false;
  std::uint64_t nextToplevelId = 1;
  std::uint32_t cursorModes = protocol::ZWWM_SCREENCOPY_VIEW_MANAGER_V1_CURSOR_MODE_HIDDEN;
  std::unordered_map<std::uint64_t, std::unique_ptr<Frame>> frames;
  std::vector<std::unique_ptr<Output>> outputs;
  std::vector<std::unique_ptr<Toplevel>> toplevels;

  Output* output(std::uint64_t id = 0) const {
    const auto found = std::find_if(outputs.begin(), outputs.end(), [id](const auto& item) {
      return id == 0 || item->registryName == id;
    });
    return found == outputs.end() ? nullptr : found->get();
  }

  static std::pair<int, int> logicalSize(const Output& output) {
    int width = output.width;
    int height = output.height;
    if (output.transform == static_cast<int>(protocol::WL_OUTPUT_TRANSFORM_90) ||
        output.transform == static_cast<int>(protocol::WL_OUTPUT_TRANSFORM_270))
      std::swap(width, height);
    return {std::max(1, width / std::max(1, output.scale)), std::max(1, height / std::max(1, output.scale))};
  }

  void cleanupFrame(Frame& frame) {
    if (frame.frame != nullptr)
      protocol::zwwm_screencopy_frame_v1_destroy(*display, frame.frame->id);
    if (frame.buffer != nullptr) protocol::wl_buffer_destroy(*display, frame.buffer->id);
    if (frame.mapping != nullptr) munmap(frame.mapping, frame.size);
    frame.frame = nullptr;
    frame.buffer = nullptr;
    frame.mapping = nullptr;
  }

  void finishFrame(Frame* frame, bool ready, std::uint64_t seconds = 0, std::uint32_t nanoseconds = 0) {
    if (frame == nullptr) return;
    const auto found = frames.find(frame->id);
    if (found == frames.end() || found->second.get() != frame) return;
    auto owned = std::move(found->second);
    frames.erase(found);
    CaptureFrame image;
    image.dmabuf_device = owned->dmabufDevice;
    image.dmabuf_modifiers = owned->dmabufModifiers;
    image.hdr = owned->hdr;
    image.reference_luminance = owned->referenceLuminance;
    image.maximum_luminance = owned->maximumLuminance;
    if (ready && owned->unrendered) {
      image.width = owned->width;
      image.height = owned->height;
      image.unrendered = true;
    } else if (ready && owned->toTarget) {
      image.width = owned->width;
      image.height = owned->height;
      image.ten_bit = owned->format == protocol::WL_SHM_FORMAT_XBGR2101010;
      image.dmabuf = true;
      image.seconds = seconds;
      image.nanoseconds = nanoseconds;
    } else if (ready && owned->mapping != nullptr) {
      const bool invert = (owned->flags & protocol::ZWWM_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
      image.width = owned->width;
      image.ten_bit = owned->format == protocol::WL_SHM_FORMAT_XBGR2101010;
      image.height = owned->height;
      image.seconds = seconds;
      image.nanoseconds = nanoseconds;
      image.xrgb.resize(static_cast<std::size_t>(owned->width) * owned->height);
      for (std::uint32_t row = 0; row < owned->height; ++row) {
        const std::uint32_t source = invert ? owned->height - 1 - row : row;
        std::memcpy(image.xrgb.data() + static_cast<std::size_t>(row) * owned->width,
                    static_cast<const char*>(owned->mapping) + static_cast<std::size_t>(source) * owned->stride,
                    static_cast<std::size_t>(owned->width) * 4U);
      }
    }
    const std::uint64_t id = owned->id;
    cleanupFrame(*owned);
    if (!ready || (image.xrgb.empty() && !image.dmabuf && !image.unrendered)) { if (q->on_failed) q->on_failed(id); }
    else if (q->on_captured) q->on_captured(id, std::move(image));
  }

  zwayland::client::Proxy* targetBuffer(const DmabufTarget& target) {
    if (const auto found = targets.find(target.key); found != targets.end()) return found->second;
    if (dmabuf == nullptr || target.planes.empty() ||
        std::ranges::any_of(target.planes, [](const DmabufPlane& plane) { return plane.fd < 0; }))
      return nullptr;
    const std::uint32_t params = protocol::zwp_linux_dmabuf_v1_create_params(*display, dmabuf->id);
    for (std::uint32_t index = 0; index < target.planes.size(); ++index) {
      const DmabufPlane& plane = target.planes[index];
      protocol::zwp_linux_buffer_params_v1_add(*display, params, plane.fd, index, plane.offset, plane.stride,
                                               static_cast<std::uint32_t>(target.modifier >> 32U),
                                               static_cast<std::uint32_t>(target.modifier));
    }
    const std::uint32_t id = protocol::zwp_linux_buffer_params_v1_create_immed(
        *display, params, static_cast<std::int32_t>(target.width), static_cast<std::int32_t>(target.height),
        target.format, 0);
    protocol::zwp_linux_buffer_params_v1_destroy(*display, params);
    auto* buffer = display->find_proxy(id);
    if (buffer != nullptr) targets.emplace(target.key, buffer);
    return buffer;
  }

  bool addFrame(std::uint64_t id, zwayland::client::Proxy* proxy, const DmabufTarget* target) {
    if (id == 0 || proxy == nullptr || frames.contains(id)) {
      if (proxy != nullptr) protocol::zwwm_screencopy_frame_v1_destroy(*display, proxy->id);
      return false;
    }
    auto frame = std::make_unique<Frame>();
    frame->owner = this;
    frame->id = id;
    frame->frame = proxy;
    if (target != nullptr) frame->target = *target;
    proxy->set_data(frame.get());
    frames.emplace(id, std::move(frame));
    flush();
    return true;
  }

  bool flush() {
    if (display == nullptr || !display->flush()) return false;
    // vw's loop only polls for input, so a full socket is retried shortly.
    if (display->wants_write() && !flushQueued) {
      flushQueued = true;
      loop->after(std::chrono::milliseconds(4), [this] {
        flushQueued = false;
        if (!unavailable && !flush()) disconnect();
      });
    }
    return true;
  }

  void releaseOutput(Output& output) {
    if (output.proxy == nullptr || display == nullptr) return;
    if (output.proxy->version >= 3) protocol::wl_output_release(*display, output.proxy->id);
    else display->destroy_proxy(output.proxy->id);
    output.proxy = nullptr;
  }

  void disconnect() {
    if (unavailable) return;
    unavailable = true;
    while (!frames.empty()) finishFrame(frames.begin()->second.get(), false);
    if (q->on_disconnected) q->on_disconnected();
  }
};

namespace {

struct FrameHandler {
  void buffer(zwayland::client::Proxy& proxy, std::uint32_t format, std::uint32_t width,
              std::uint32_t height, std::uint32_t stride) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame == nullptr) return;
    frame->format = format; frame->width = width; frame->height = height; frame->stride = stride;
    // Version 2 lists DMA-BUF formats before buffer_done; the choice waits for it.
    if (proxy.version >= 2) return;
    if (!frame->target) return copyShm(*frame);
    std::fprintf(stderr, "xdg-desktop-portal-zwwm: frame not captured: the compositor cannot render into DMA-BUFs\n");
    frame->unrendered = true;
    frame->owner->finishFrame(frame, true);
  }
  void dmabuf_device(zwayland::client::Proxy& proxy, std::span<const std::byte> device) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame == nullptr || device.size() != sizeof(dev_t)) return;
    dev_t value{};
    std::memcpy(&value, device.data(), sizeof(value));
    frame->dmabufDevice = value;
  }
  void linux_dmabuf(zwayland::client::Proxy& proxy, std::uint32_t format, std::uint32_t width,
                    std::uint32_t height) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame != nullptr && width == frame->width && height == frame->height) frame->dmabufFormats.push_back(format);
  }
  void dmabuf_modifier(zwayland::client::Proxy& proxy, std::uint32_t format, std::uint32_t hi, std::uint32_t lo) const {
    if (auto* frame = proxy.data<CaptureClient::Impl::Frame>(); frame != nullptr)
      frame->dmabufModifiers.emplace_back(format, (static_cast<std::uint64_t>(hi) << 32U) | lo);
  }
  void hdr(zwayland::client::Proxy& proxy, std::uint32_t reference, std::uint32_t maximum) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame == nullptr) return;
    frame->hdr = true;
    frame->referenceLuminance = reference;
    frame->maximumLuminance = maximum;
  }
  void buffer_done(zwayland::client::Proxy& proxy) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame == nullptr || frame->copySent) return;
    const auto& target = frame->target;
    const bool direct = target && target->width == frame->width && target->height == frame->height &&
        std::ranges::contains(frame->dmabufFormats, target->format) &&
        std::ranges::contains(frame->dmabufModifiers, std::pair{target->format, target->modifier});
    if (!target) return copyShm(*frame);
    auto* buffer = direct ? frame->owner->targetBuffer(*target) : nullptr;
    if (buffer == nullptr) {
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: frame not captured: %s\n",
                   direct ? "could not create a wl_buffer for the PipeWire DMA-BUF"
                          : "the compositor does not render this frame into the PipeWire DMA-BUF's format and modifier");
      frame->unrendered = true;
      return frame->owner->finishFrame(frame, true);
    }
    frame->copySent = true;
    frame->toTarget = true;
    protocol::zwwm_screencopy_frame_v1_copy(*frame->owner->display, frame->frame->id, buffer);
    if (!frame->owner->flush()) frame->owner->disconnect();
  }
  static void copyShm(CaptureClient::Impl::Frame& frameRef) {
    auto* frame = &frameRef;
    const std::uint32_t format = frame->format, width = frame->width, height = frame->height, stride = frame->stride;
    const bool known = format == protocol::WL_SHM_FORMAT_XRGB8888 || format == protocol::WL_SHM_FORMAT_XBGR2101010;
    if (frame->copySent || !known || width == 0 || height == 0 ||
        width > static_cast<std::uint32_t>(INT32_MAX / 4) || stride != width * 4U ||
        height > SIZE_MAX / stride || static_cast<std::size_t>(stride) * height > INT32_MAX) {
      frame->owner->finishFrame(frame, false);
      return;
    }
    frame->size = static_cast<std::size_t>(stride) * height;
    zwayland::wire::FileDescriptor fd(
        memfd_create("zwwm-screencopy-client", MFD_CLOEXEC));
    if (fd.get() < 0 || ftruncate(fd.get(), static_cast<off_t>(frame->size)) != 0) {
      frame->owner->finishFrame(frame, false);
      return;
    }
    frame->mapping = mmap(nullptr, frame->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0);
    if (frame->mapping == MAP_FAILED) {
      frame->mapping = nullptr;
      frame->owner->finishFrame(frame, false);
      return;
    }
    auto& display = *frame->owner->display;
    const std::uint32_t poolId = protocol::wl_shm_create_pool(
        display, frame->owner->shm->id, fd.get(), static_cast<int>(frame->size));
    const std::uint32_t bufferId = protocol::wl_shm_pool_create_buffer(
        display, poolId, 0, static_cast<int>(width), static_cast<int>(height),
        static_cast<int>(stride), format);
    frame->buffer = display.find_proxy(bufferId);
    protocol::wl_shm_pool_destroy(display, poolId);
    if (frame->buffer == nullptr) {
      frame->owner->finishFrame(frame, false);
      return;
    }
    frame->copySent = true;
    protocol::zwwm_screencopy_frame_v1_copy(display, frame->frame->id, frame->buffer);
    if (!frame->owner->flush()) frame->owner->disconnect();
  }
  void flags(zwayland::client::Proxy& proxy, std::uint32_t flags) const {
    if (auto* frame = proxy.data<CaptureClient::Impl::Frame>(); frame != nullptr) frame->flags = flags;
  }
  void ready(zwayland::client::Proxy& proxy, std::uint32_t hi, std::uint32_t lo,
             std::uint32_t nanoseconds) const {
    if (auto* frame = proxy.data<CaptureClient::Impl::Frame>(); frame != nullptr)
      frame->owner->finishFrame(frame, true, (static_cast<std::uint64_t>(hi) << 32U) | lo, nanoseconds);
  }
  void failed(zwayland::client::Proxy& proxy, std::uint32_t reason) const {
    auto* frame = proxy.data<CaptureClient::Impl::Frame>();
    if (frame == nullptr) return;
    if (frame->toTarget)
      std::fprintf(stderr, "xdg-desktop-portal-zwwm: the compositor could not render into the PipeWire DMA-BUF "
                           "(failure %u; its log says why)\n", reason);
    frame->owner->finishFrame(frame, false);
  }
};

struct ShmHandler { void format(zwayland::client::Proxy&, std::uint32_t) const {} };

// Buffers are made for the layouts each frame announces; the global's list is not needed.
struct DmabufHandler {
  void format(zwayland::client::Proxy&, std::uint32_t) const {}
  void modifier(zwayland::client::Proxy&, std::uint32_t, std::uint32_t, std::uint32_t) const {}
};

struct OutputHandler {
  void geometry(zwayland::client::Proxy& proxy, std::int32_t x, std::int32_t y,
                std::int32_t, std::int32_t, std::int32_t, const std::string& make,
                const std::string& model, std::int32_t transform) const {
    auto* output = proxy.data<CaptureClient::Impl::Output>();
    if (output == nullptr) return;
    output->x = x; output->y = y; output->make = make;
    output->model = model; output->transform = transform;
  }
  void mode(zwayland::client::Proxy& proxy, std::uint32_t flags, std::int32_t width,
            std::int32_t height, std::int32_t refresh) const {
    if ((flags & protocol::WL_OUTPUT_MODE_CURRENT) == 0) return;
    auto* output = proxy.data<CaptureClient::Impl::Output>();
    if (output == nullptr) return;
    output->width = width; output->height = height;
    output->refresh = static_cast<std::uint32_t>(std::max(0, refresh));
  }
  void done(zwayland::client::Proxy&) const {}
  void scale(zwayland::client::Proxy& proxy, std::int32_t scale) const {
    if (auto* output = proxy.data<CaptureClient::Impl::Output>(); output != nullptr)
      output->scale = std::max(1, scale);
  }
  void name(zwayland::client::Proxy& proxy, const std::string& value) const {
    if (auto* output = proxy.data<CaptureClient::Impl::Output>(); output != nullptr)
      output->name = value;
  }
  void description(zwayland::client::Proxy& proxy, const std::string& value) const {
    if (auto* output = proxy.data<CaptureClient::Impl::Output>(); output != nullptr)
      output->description = value;
  }
};

struct ScreencopyHandler {
  CaptureClient::Impl* owner;
  void cursor_modes(zwayland::client::Proxy&, std::uint32_t modes) const { owner->cursorModes = modes; }
  void presented(zwayland::client::Proxy&, zwayland::client::Proxy*, std::uint32_t hi,
                 std::uint32_t lo, std::uint32_t nanoseconds) const {
    if (owner->q->on_presented) owner->q->on_presented((static_cast<std::uint64_t>(hi) << 32U) | lo, nanoseconds);
  }
};

struct ToplevelHandler {
  void title(zwayland::client::Proxy& proxy, const std::string& value) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr)
      item->source.title = value;
  }
  void app_id(zwayland::client::Proxy& proxy, const std::string& value) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr)
      item->source.app_id = value;
  }
  void geometry(zwayland::client::Proxy& proxy, std::int32_t x, std::int32_t y,
                std::int32_t width, std::int32_t height) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr)
      { item->source.x = x; item->source.y = y; item->source.width = width; item->source.height = height; }
  }
  void state(zwayland::client::Proxy& proxy, std::uint32_t state) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr)
      item->source.state = state;
  }
  void output(zwayland::client::Proxy& proxy, zwayland::client::Proxy* output) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr)
      item->output = output;
  }
  void closed(zwayland::client::Proxy& proxy) const {
    if (auto* item = proxy.data<CaptureClient::Impl::Toplevel>(); item != nullptr) item->closed = true;
  }
};

struct ToplevelManagerHandler {
  CaptureClient::Impl* owner;
  void toplevel(zwayland::client::Proxy&, zwayland::client::Proxy* proxy) const {
    auto source = std::make_unique<CaptureClient::Impl::Toplevel>();
    source->owner = owner; source->handle = proxy; source->source.id = owner->nextToplevelId++;
    proxy->set_data(source.get());
    owner->toplevels.push_back(std::move(source));
  }
  void done(zwayland::client::Proxy&) const {
    std::erase_if(owner->toplevels, [this](const auto& item) {
      if (!item->closed) return false;
      protocol::ext_zwwm_toplevel_handle_v1_destroy(*owner->display, item->handle->id);
      return true;
    });
    if (owner->q->on_toplevels_changed) owner->q->on_toplevels_changed();
  }
  void finished(zwayland::client::Proxy&) const {
    for (auto& item : owner->toplevels) item->closed = true;
    if (owner->q->on_toplevels_changed) owner->q->on_toplevels_changed();
  }
};

struct RegistryHandler {
  CaptureClient::Impl* owner;
  void global(zwayland::client::Proxy& registry, std::uint32_t name,
              std::string_view interface, std::uint32_t version) const {
    if (interface == protocol::wl_shm_interface.name) {
      owner->shm = zwayland::client::core::bind(
          *owner->display, registry, name, protocol::wl_shm_interface, 1);
    } else if (interface == protocol::wl_output_interface.name) {
      auto output = std::make_unique<CaptureClient::Impl::Output>();
      output->owner = owner; output->registryName = name;
      output->proxy = zwayland::client::core::bind(
          *owner->display, registry, name, protocol::wl_output_interface, std::min(version, 4U));
      output->proxy->set_data(output.get());
      owner->outputs.push_back(std::move(output));
    } else if (interface == protocol::zwwm_screencopy_view_manager_v1_interface.name) {
      owner->screencopyName = name;
      owner->screencopy = zwayland::client::core::bind(
          *owner->display, registry, name, protocol::zwwm_screencopy_view_manager_v1_interface, std::min(version, 2U));
    } else if (interface == protocol::ext_zwwm_toplevels_v1_interface.name) {
      owner->toplevelName = name;
      owner->toplevelManager = zwayland::client::core::bind(
          *owner->display, registry, name, protocol::ext_zwwm_toplevels_v1_interface, std::min(version, 2U));
    } else if (interface == protocol::zwp_linux_dmabuf_v1_interface.name && version >= 3) {
      owner->dmabuf = zwayland::client::core::bind(
          *owner->display, registry, name, protocol::zwp_linux_dmabuf_v1_interface, 3);
    }
  }
  void global_remove(zwayland::client::Proxy&, std::uint32_t name) const {
    const auto output = std::find_if(owner->outputs.begin(), owner->outputs.end(),
        [name](const auto& item) { return item->registryName == name; });
    if (output != owner->outputs.end()) {
      for (auto& item : owner->toplevels)
        if (item->output == (*output)->proxy) item->output = nullptr;
      owner->releaseOutput(**output);
      owner->outputs.erase(output);
      while (!owner->frames.empty()) owner->finishFrame(owner->frames.begin()->second.get(), false);
    } else if (name == owner->screencopyName || name == owner->toplevelName) {
      owner->disconnect();
    }
  }
};

}  // namespace

CaptureClient::CaptureClient(int capability_fd, Loop& loop) : impl_(std::make_unique<Impl>()) {
  impl_->q = this;
  impl_->loop = &loop;
  impl_->capability = zwayland::wire::FileDescriptor(capability_fd);
}

CaptureClient::~CaptureClient() {
  on_captured = {};
  on_failed = {};
  on_disconnected = {};
  while (!impl_->frames.empty()) impl_->finishFrame(impl_->frames.begin()->second.get(), false);
  if (impl_->display != nullptr) {
    for (auto& item : impl_->toplevels) if (item->handle != nullptr)
      protocol::ext_zwwm_toplevel_handle_v1_destroy(*impl_->display, item->handle->id);
    if (impl_->toplevelManager != nullptr)
      protocol::ext_zwwm_toplevels_v1_destroy(*impl_->display, impl_->toplevelManager->id);
    if (impl_->screencopy != nullptr)
      protocol::zwwm_screencopy_view_manager_v1_destroy(*impl_->display, impl_->screencopy->id);
    for (const auto& [_, buffer] : impl_->targets) protocol::wl_buffer_destroy(*impl_->display, buffer->id);
    if (impl_->dmabuf != nullptr) protocol::zwp_linux_dmabuf_v1_destroy(*impl_->display, impl_->dmabuf->id);
    for (auto& output : impl_->outputs) impl_->releaseOutput(*output);
    if (impl_->shm != nullptr) impl_->display->destroy_proxy(impl_->shm->id);
    if (impl_->registry != nullptr) impl_->display->destroy_proxy(impl_->registry->id);
  }
}

bool CaptureClient::start() {
  int wayland[2];
  if (impl_->capability.get() < 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wayland) != 0) {
    impl_->error = "could not create private Wayland connection";
    return false;
  }
  if (!sendBootstrap(impl_->capability.get(), BootstrapMessage{.type = BootstrapType::attach}, wayland[0])) {
    close(wayland[0]); close(wayland[1]);
    impl_->error = "compositor rejected capability attachment";
    return false;
  }
  close(wayland[0]);
  BootstrapMessage response;
  if (!receiveBootstrap(impl_->capability.get(), response) || response.type != BootstrapType::ready) {
    close(wayland[1]);
    impl_->error = "compositor did not authorize the portal client";
    return false;
  }
  impl_->display = zwayland::client::Display::adopt(
      std::make_unique<zwayland::wire::Connection>(wayland[1]));
  zwayland::client::core::observe_registry(*impl_->display, RegistryHandler{impl_.get()});
  protocol::wl_shm_observe(*impl_->display, ShmHandler{});
  protocol::zwp_linux_dmabuf_v1_observe(*impl_->display, DmabufHandler{});
  protocol::wl_output_observe(*impl_->display, OutputHandler{});
  protocol::zwwm_screencopy_view_manager_v1_observe(
      *impl_->display, ScreencopyHandler{impl_.get()});
  protocol::zwwm_screencopy_frame_v1_observe(*impl_->display, FrameHandler{});
  protocol::ext_zwwm_toplevels_v1_observe(
      *impl_->display, ToplevelManagerHandler{impl_.get()});
  protocol::ext_zwwm_toplevel_handle_v1_observe(*impl_->display, ToplevelHandler{});
  impl_->registry = zwayland::client::core::get_registry(*impl_->display);
  if (impl_->registry == nullptr || !impl_->display->roundtrip() || !impl_->display->roundtrip() ||
      impl_->shm == nullptr || impl_->outputs.empty() || impl_->screencopy == nullptr ||
      impl_->toplevelManager == nullptr) {
    impl_->error = "required privileged Wayland globals are unavailable";
    return false;
  }
  return true;
}

int CaptureClient::fd() const { return impl_->display == nullptr ? -1 : impl_->display->fd(); }
int CaptureClient::capability_fd() const { return impl_->capability.get(); }

bool CaptureClient::drain() {
  if (impl_->unavailable) return false;
  if (!impl_->display->dispatch_pending() || !impl_->flush()) impl_->disconnect();
  return true;
}

// The compositor never writes to the capability socket; readable means it hung up.
bool CaptureClient::drain_capability() {
  impl_->disconnect();
  return true;
}

bool CaptureClient::request_output(std::uint64_t request, std::uint64_t output_id, bool cursor,
                                   const DmabufTarget* target) {
  auto* output = impl_->output(output_id);
  if (impl_->unavailable || impl_->screencopy == nullptr || output == nullptr) return false;
  const std::uint32_t id = protocol::zwwm_screencopy_view_manager_v1_capture_output(
      *impl_->display, impl_->screencopy->id, output->proxy, cursor ? 1 : 0);
  return impl_->addFrame(request, impl_->display->find_proxy(id), target);
}

bool CaptureClient::request_toplevel(std::uint64_t request, std::uint64_t toplevel, bool cursor,
                                     const DmabufTarget* target) {
  const auto found = std::find_if(impl_->toplevels.begin(), impl_->toplevels.end(),
      [toplevel](const auto& item) { return !item->closed && item->source.id == toplevel; });
  if (impl_->unavailable || found == impl_->toplevels.end()) return false;
  const std::uint32_t id = protocol::ext_zwwm_toplevel_handle_v1_capture(
      *impl_->display, (*found)->handle->id, cursor ? 1 : 0);
  return impl_->addFrame(request, impl_->display->find_proxy(id), target);
}

void CaptureClient::forget_target(std::uint64_t key) {
  const auto found = impl_->targets.find(key);
  if (found == impl_->targets.end()) return;
  if (impl_->display != nullptr && !impl_->unavailable) protocol::wl_buffer_destroy(*impl_->display, found->second->id);
  impl_->targets.erase(found);
  if (!impl_->unavailable && !impl_->flush()) impl_->disconnect();
}

void CaptureClient::cancel(std::uint64_t request) {
  const auto found = impl_->frames.find(request);
  if (found == impl_->frames.end()) return;
  auto frame = std::move(found->second);
  impl_->frames.erase(found);
  impl_->cleanupFrame(*frame);
}

std::vector<ToplevelSource> CaptureClient::toplevels() const {
  std::vector<ToplevelSource> result;
  for (const auto& item : impl_->toplevels) {
    if (item->closed) continue;
    ToplevelSource source = item->source;
    if (item->output != nullptr)
      if (const auto* output = item->output->data<Impl::Output>(); output != nullptr) source.output = output->name;
    result.push_back(std::move(source));
  }
  return result;
}

std::vector<MonitorSource> CaptureClient::monitors() const {
  std::vector<MonitorSource> result;
  for (const auto& output : impl_->outputs) {
    std::string name = output->name;
    if (name.empty()) name = output->model;
    if (name.empty()) name = "Monitor " + std::to_string(result.size() + 1);
    const auto [width, height] = Impl::logicalSize(*output);
    result.push_back({output->registryName, name, output->description, output->x, output->y, width, height,
                      output->transform});
  }
  return result;
}

const MonitorSource* CaptureClient::monitor(std::uint64_t id) const {
  monitor_cache_ = monitors();
  for (const MonitorSource& source : monitor_cache_)
    if (id == 0 || source.id == id) return &source;
  return nullptr;
}

std::uint32_t CaptureClient::cursor_modes() const { return impl_->cursorModes; }
const std::string& CaptureClient::error() const { return impl_->error; }
