#include "compositor_server_internal.hpp"

#include <zwayland/server/display.hpp>
#include <linux-drm-syncobj-zwayland-server.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#if defined(__linux__) && __has_include(<linux/dma-buf.h>) && __has_include(<linux/sync_file.h>) && __has_include(<sys/eventfd.h>)
#include <libdrm/drm.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <dirent.h>
#include <cerrno>
#include <cstring>
#include <string>
#define ZWWM_SYNCOBJ 1
#endif

namespace protocol = zwayland::generated;

namespace zwwm::detail {

struct SyncDevice {
  UniqueFd fd;
};

struct SyncTimeline {
  std::shared_ptr<SyncDevice> device;
  std::uint32_t handle = 0;
  ~SyncTimeline();
};

struct SyncobjSurface {
  zwayland::server::Resource* resource = nullptr;
  SurfaceState* surface = nullptr;
  std::optional<SyncPoint> acquire, release;
  std::vector<int> waits;
};

#ifdef ZWWM_SYNCOBJ
namespace {

int sync_ioctl(int fd, unsigned long request, void* argument) {
  int result = 0;
  do result = ioctl(fd, request, argument); while (result != 0 && (errno == EINTR || errno == EAGAIN));
  return result;
}

std::uint32_t create_binary(const SyncDevice& device) {
  drm_syncobj_create request{};
  return sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_CREATE, &request) == 0 ? request.handle : 0;
}

void destroy_handle(const SyncDevice& device, std::uint32_t handle) {
  drm_syncobj_destroy request{.handle = handle, .pad = 0};
  (void)sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_DESTROY, &request);
}

bool point_available(const SyncPoint& point) {
  drm_syncobj_timeline_wait request{};
  request.handles = reinterpret_cast<std::uintptr_t>(&point.timeline->handle);
  request.points = reinterpret_cast<std::uintptr_t>(&point.point);
  request.count_handles = 1;
  request.timeout_nsec = 0;
  request.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE;
  return sync_ioctl(point.timeline->device->fd.get(), DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &request) == 0;
}

UniqueFd export_point(const SyncPoint& point) {
  const auto& device = *point.timeline->device;
  const auto binary = create_binary(device);
  if (binary == 0) return {};
  drm_syncobj_transfer transfer{.src_handle = point.timeline->handle, .dst_handle = binary,
                                .src_point = point.point, .dst_point = 0, .flags = 0, .pad = 0};
  drm_syncobj_handle exported{.handle = binary, .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
                              .fd = -1, .pad = 0, .point = 0};
  UniqueFd result;
  if (sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_TRANSFER, &transfer) == 0 &&
      sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &exported) == 0)
    result.reset(exported.fd);
  destroy_handle(device, binary);
  return result;
}

std::vector<int> dmabuf_fds(const Buffer& buffer) {
  std::vector<int> fds;
  if (!buffer.dmabuf) return fds;
  for (const auto& plane : buffer.dmabuf->planes) {
    if (plane.fd < 0) continue;
    struct stat info {};
    if (fstat(plane.fd, &info) != 0) continue;
    bool seen = false;
    for (const int fd : fds) {
      struct stat other {};
      seen = seen || (fstat(fd, &other) == 0 && other.st_ino == info.st_ino && other.st_dev == info.st_dev);
    }
    if (!seen) fds.push_back(plane.fd);
  }
  return fds;
}

bool attach_acquire(const Buffer& buffer, const SyncPoint& point) {
  const auto fence = export_point(point);
  if (!fence) return false;
  bool attached = true;
  for (const int fd : dmabuf_fds(buffer)) {
    dma_buf_import_sync_file request{.flags = DMA_BUF_SYNC_WRITE, .fd = fence.get()};
    attached = sync_ioctl(fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request) == 0 && attached;
  }
  return attached;
}

UniqueFd buffer_fence(const Buffer& buffer) {
  UniqueFd merged;
  for (const int fd : dmabuf_fds(buffer)) {
    dma_buf_export_sync_file request{.flags = DMA_BUF_SYNC_WRITE, .fd = -1};
    if (sync_ioctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) != 0) return {};
    UniqueFd fence(request.fd);
    if (!merged) { merged = std::move(fence); continue; }
    sync_merge_data merge{};
    std::strncpy(merge.name, "zwwm-release", sizeof(merge.name) - 1);
    merge.fd2 = fence.get();
    if (sync_ioctl(merged.get(), SYNC_IOC_MERGE, &merge) != 0) return {};
    merged.reset(merge.fence);
  }
  return merged;
}

void signal_point(const SyncPoint& point) {
  const auto& device = *point.timeline->device;
  drm_syncobj_timeline_array request{};
  request.handles = reinterpret_cast<std::uintptr_t>(&point.timeline->handle);
  request.points = reinterpret_cast<std::uintptr_t>(&point.point);
  request.count_handles = 1;
  (void)sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &request);
}

void release_point(const Buffer& buffer, const SyncPoint& point) {
  const auto& device = *point.timeline->device;
  auto fence = buffer_fence(buffer);
  const auto binary = fence ? create_binary(device) : 0;
  drm_syncobj_handle imported{.handle = binary, .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
                              .fd = fence.get(), .pad = 0, .point = 0};
  drm_syncobj_transfer transfer{.src_handle = binary, .dst_handle = point.timeline->handle,
                                .src_point = 0, .dst_point = point.point, .flags = 0, .pad = 0};
  const bool transferred = binary != 0 &&
      sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &imported) == 0 &&
      sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_TRANSFER, &transfer) == 0;
  if (binary != 0) destroy_handle(device, binary);
  if (!transferred) signal_point(point);
}

void cancel_waits(SyncobjSurface* syncobj) {
  for (const int fd : syncobj->waits) (void)eventfd_write(fd, 1);
  syncobj->waits.clear();
}

std::optional<SyncPoint> point_from(zwayland::server::Resource* timeline, std::uint32_t high, std::uint32_t low) {
  auto* holder = timeline == nullptr ? nullptr : timeline->data<std::shared_ptr<SyncTimeline>>();
  if (holder == nullptr || *holder == nullptr) return std::nullopt;
  return SyncPoint{*holder, (static_cast<std::uint64_t>(high) << 32U) | low};
}

struct TimelineHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
};

void syncobj_surface_resource_destroyed(zwayland::server::Resource* resource) {
  auto* syncobj = resource->data<SyncobjSurface>();
  if (syncobj == nullptr) return;
  cancel_waits(syncobj);
  if (syncobj->surface != nullptr) syncobj->surface->syncobj = nullptr;
  delete syncobj;
}

struct SurfaceHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void set_acquire_point(zwayland::server::Client&, zwayland::server::Resource& resource,
                         zwayland::server::Resource* timeline, std::uint32_t high, std::uint32_t low) {
    auto* syncobj = resource.data<SyncobjSurface>();
    if (syncobj->surface == nullptr) {
      resource.post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE, "the surface was destroyed");
      return;
    }
    syncobj->acquire = point_from(timeline, high, low);
  }
  void set_release_point(zwayland::server::Client&, zwayland::server::Resource& resource,
                         zwayland::server::Resource* timeline, std::uint32_t high, std::uint32_t low) {
    auto* syncobj = resource.data<SyncobjSurface>();
    if (syncobj->surface == nullptr) {
      resource.post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE, "the surface was destroyed");
      return;
    }
    syncobj->release = point_from(timeline, high, low);
  }
};

struct ManagerHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void get_surface(zwayland::server::Client& client, zwayland::server::Resource& resource, std::uint32_t id,
                   zwayland::server::Resource* surface_resource) {
    auto* surface = compositor_surface_from_resource(surface_resource);
    if (surface == nullptr) {
      resource.post_error(protocol::WL_DISPLAY_ERROR_INVALID_OBJECT, "not a zwwm wl_surface for this client");
      return;
    }
    if (surface->syncobj != nullptr) {
      resource.post_error(protocol::WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_SURFACE_EXISTS,
                          "the surface already has a synchronization object");
      return;
    }
    auto* created = client.create_resource(&protocol::wp_linux_drm_syncobj_surface_v1_interface, id, 1);
    auto* syncobj = new SyncobjSurface{created, surface, std::nullopt, std::nullopt, {}};
    surface->syncobj = syncobj;
    created->set_data(syncobj);
    created->set_handler(protocol::wp_linux_drm_syncobj_surface_v1_handler(SurfaceHandler{}));
    created->set_destroy_handler([](zwayland::server::Resource& destroyed) {
      syncobj_surface_resource_destroyed(&destroyed);
    });
  }
  void import_timeline(zwayland::server::Client& client, zwayland::server::Resource& resource, std::uint32_t id, int fd) {
    UniqueFd owned(fd);
    auto* device = resource.data<std::shared_ptr<SyncDevice>>();
    drm_syncobj_handle request{.handle = 0, .flags = 0, .fd = owned.get(), .pad = 0, .point = 0};
    if (device == nullptr || *device == nullptr) {
      std::fprintf(stderr, "zwwm: syncobj timeline import failed: no sync device\n");
      resource.post_error(protocol::WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_INVALID_TIMELINE,
                          "the timeline could not be imported");
      return;
    }
    if (sync_ioctl((*device)->fd.get(), DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &request) != 0) {
      const int error = errno;
      std::fprintf(stderr, "zwwm: syncobj timeline import failed: %s\n", std::strerror(error));
      resource.post_error(protocol::WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_INVALID_TIMELINE,
                          "the timeline could not be imported");
      return;
    }
    auto* timeline = new std::shared_ptr<SyncTimeline>(std::make_shared<SyncTimeline>());
    (*timeline)->device = *device;
    (*timeline)->handle = request.handle;
    auto* created = client.create_resource(&protocol::wp_linux_drm_syncobj_timeline_v1_interface, id, 1);
    created->set_data(timeline);
    created->set_handler(protocol::wp_linux_drm_syncobj_timeline_v1_handler(TimelineHandler{}));
    created->set_destroy_handler([](zwayland::server::Resource& destroyed) {
      delete destroyed.data<std::shared_ptr<SyncTimeline>>();
    });
  }
};

std::string render_node(dev_t device) {
  const auto directory = "/sys/dev/char/" + std::to_string(major(device)) + ":" + std::to_string(minor(device)) +
                         "/device/drm";
  std::string found;
  if (DIR* entries = opendir(directory.c_str()); entries != nullptr) {
    while (const dirent* entry = readdir(entries))
      if (std::strncmp(entry->d_name, "renderD", 7) == 0) found = std::string("/dev/dri/") + entry->d_name;
    closedir(entries);
  }
  return found;
}

int syncobj_roundtrip(const SyncDevice& device) {
  const auto handle = create_binary(device);
  if (handle == 0) return errno;
  int error = 0;
  drm_syncobj_handle exported{.handle = handle, .flags = 0, .fd = -1, .pad = 0, .point = 0};
  if (sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &exported) != 0) {
    error = errno;
  } else {
    UniqueFd fd(exported.fd);
    drm_syncobj_handle imported{.handle = 0, .flags = 0, .fd = fd.get(), .pad = 0, .point = 0};
    if (sync_ioctl(device.fd.get(), DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &imported) != 0) error = errno;
    else destroy_handle(device, imported.handle);
  }
  destroy_handle(device, handle);
  return error;
}

}  // namespace

SyncTimeline::~SyncTimeline() {
  if (device != nullptr && handle != 0) destroy_handle(*device, handle);
}

std::shared_ptr<SyncDevice> open_sync_device(dev_t device) {
  const auto path = render_node(device);
  if (path.empty()) return nullptr;
  auto result = std::make_shared<SyncDevice>();
  result->fd.reset(open(path.c_str(), O_RDWR | O_CLOEXEC));
  if (!result->fd) return nullptr;
  drm_get_cap timeline{.capability = DRM_CAP_SYNCOBJ_TIMELINE, .value = 0};
  if (sync_ioctl(result->fd.get(), DRM_IOCTL_GET_CAP, &timeline) != 0 || timeline.value == 0) {
    std::fprintf(stderr, "zwwm: %s has no timeline syncobjs; explicit sync is off\n", path.c_str());
    return nullptr;
  }
  if (const int error = syncobj_roundtrip(*result); error != 0) {
    std::fprintf(stderr, "zwwm: %s cannot import syncobjs (%s); explicit sync is off\n", path.c_str(),
                 std::strerror(error));
    return nullptr;
  }
  return result;
}

void bind_syncobj_manager(zwayland::server::Client* client, void* data, std::uint32_t version, std::uint32_t id) {
  auto* resource = client->create_resource(&protocol::wp_linux_drm_syncobj_manager_v1_interface, id, version);
  resource->set_data(static_cast<std::shared_ptr<SyncDevice>*>(data));
  resource->set_handler(protocol::wp_linux_drm_syncobj_manager_v1_handler(ManagerHandler{}));
}

bool syncobj_commit(SurfaceState* surface) {
  auto* syncobj = surface->syncobj;
  if (syncobj == nullptr) return true;
  auto* resource = syncobj->resource;
  const bool attached = surface->buffer_changed && surface->pending_buffer != nullptr;
  if (!attached) {
    if (syncobj->acquire || syncobj->release) {
      resource->post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_BUFFER,
                           "a timeline point was set without attaching a buffer");
      return false;
    }
    return true;
  }
  if (!syncobj->acquire) {
    resource->post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_ACQUIRE_POINT, "no acquire point was set");
    return false;
  }
  if (!syncobj->release) {
    resource->post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_RELEASE_POINT, "no release point was set");
    return false;
  }
  if (syncobj->acquire->timeline == syncobj->release->timeline && syncobj->acquire->point >= syncobj->release->point) {
    resource->post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_CONFLICTING_POINTS,
                         "the acquire point must come before the release point");
    return false;
  }
  auto* buffer = surface->pending_buffer;
  if (!buffer->dmabuf) {
    resource->post_error(protocol::WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_UNSUPPORTED_BUFFER,
                         "explicit sync needs a DMA-BUF buffer");
    return false;
  }
  const auto acquire = *syncobj->acquire;
  buffer->release_points.push_back(*syncobj->release);
  syncobj->acquire.reset();
  syncobj->release.reset();
  (void)attach_acquire(*buffer, acquire);
  return true;
}

bool syncobj_hold(SurfaceState* surface) {
  auto* syncobj = surface->syncobj;
  if (syncobj == nullptr || !syncobj->acquire || !surface->buffer_changed || surface->pending_buffer == nullptr ||
      point_available(*syncobj->acquire))
    return false;
  if (surface->observer == nullptr || surface->observer->seat == nullptr || surface->observer->seat->display == nullptr)
    return false;
  const auto& point = *syncobj->acquire;
  UniqueFd event(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  if (!event) return false;
  drm_syncobj_eventfd request{.handle = point.timeline->handle, .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE,
                              .point = point.point, .fd = event.get(), .pad = 0};
  if (sync_ioctl(point.timeline->device->fd.get(), DRM_IOCTL_SYNCOBJ_EVENTFD, &request) != 0) return false;
  auto* client = surface->resource->get_client();
  auto& loop = surface->observer->seat->display->event_loop();
  const int fd = event.release();
  syncobj->waits.push_back(fd);
  client->hold();
  (void)loop.add_fd(fd, zwayland::server::kEventReadable,
      [surface, client, alive = surface->alive](int ready, int) {
        if (*alive && surface->syncobj != nullptr) std::erase(surface->syncobj->waits, ready);
        (void)close(ready);
        if (!*alive) return false;
        commit_held_surface(surface);
        if (!client->resume()) client->destroy();
        return false;
      });
  return true;
}

void syncobj_surface_destroyed(SurfaceState* surface) {
  if (surface->syncobj == nullptr) return;
  cancel_waits(surface->syncobj);
  surface->syncobj->surface = nullptr;
  surface->syncobj = nullptr;
}

void signal_release_points(Buffer* buffer) {
  if (buffer == nullptr) return;
  for (const auto& point : buffer->release_points) release_point(*buffer, point);
  buffer->release_points.clear();
}

#else

SyncTimeline::~SyncTimeline() = default;
std::shared_ptr<SyncDevice> open_sync_device(dev_t) { return nullptr; }
void bind_syncobj_manager(zwayland::server::Client*, void*, std::uint32_t, std::uint32_t) {}
bool syncobj_commit(SurfaceState*) { return true; }
bool syncobj_hold(SurfaceState*) { return false; }
void syncobj_surface_destroyed(SurfaceState*) {}
void signal_release_points(Buffer* buffer) { if (buffer != nullptr) buffer->release_points.clear(); }

#endif

}  // namespace zwwm::detail
