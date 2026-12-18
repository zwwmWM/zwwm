#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "pipewire_stream.hpp"

#include <drm_fourcc.h>
#include <gbm.h>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/iter.h>
#include <spa/utils/result.h>
#include <xf86drm.h>
#include <zwayland/wire/message.hpp>
#include <zwwm-ui/pixels.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t kLinear = DRM_FORMAT_MOD_LINEAR;
// Buffer keys are unique across streams: they name wl_buffers on the shared capture connection.
std::atomic<std::uint64_t> nextKey{1};

// PipeWire video formats with their DRM fourcc; ARGB64 has none and stays in shared memory.
struct VideoFormat {
  std::uint32_t spa;
  std::uint32_t drm;
  std::uint32_t bytes;
};
constexpr std::array<VideoFormat, 4> kFormats{{
    {SPA_VIDEO_FORMAT_RGBA_F16, DRM_FORMAT_ABGR16161616F, 8},
    {SPA_VIDEO_FORMAT_xBGR_210LE, DRM_FORMAT_XBGR2101010, 4},
    {SPA_VIDEO_FORMAT_BGRx, DRM_FORMAT_XRGB8888, 4},
    {SPA_VIDEO_FORMAT_ARGB64, 0, 8},
}};

const VideoFormat* videoFormat(std::uint32_t spa) {
  const auto found = std::find_if(kFormats.begin(), kFormats.end(), [spa](const auto& item) { return item.spa == spa; });
  return found == kFormats.end() ? nullptr : &*found;
}

// What each format carries; see zwwm_screencopy_frame_v1.linux_dmabuf and .hdr. pq: the source
// pixels arrive as PQ, which ARGB64 keeps.
std::pair<std::uint32_t, std::uint32_t> colorimetry(std::uint32_t format, bool hdr, bool pq) {
  if (format == SPA_VIDEO_FORMAT_RGBA_F16) return {SPA_VIDEO_TRANSFER_GAMMA10, SPA_VIDEO_COLOR_PRIMARIES_BT709};
  if ((format == SPA_VIDEO_FORMAT_xBGR_210LE && hdr) || (format == SPA_VIDEO_FORMAT_ARGB64 && pq))
    return {SPA_VIDEO_TRANSFER_SMPTE2084, SPA_VIDEO_COLOR_PRIMARIES_BT2020};
  return {SPA_VIDEO_TRANSFER_SRGB, SPA_VIDEO_COLOR_PRIMARIES_BT709};
}

void addIdProperty(spa_pod_builder& builder, std::uint32_t key, std::uint32_t value) {
  spa_pod_builder_prop(&builder, key, 0);
  spa_pod_builder_id(&builder, value);
}

void addIntProperty(spa_pod_builder& builder, std::uint32_t key, std::int32_t value) {
  spa_pod_builder_prop(&builder, key, 0);
  spa_pod_builder_int(&builder, value);
}

void addIntChoiceProperty(spa_pod_builder& builder, std::uint32_t key, std::uint32_t choiceType,
                          std::span<const std::int32_t> values) {
  spa_pod_builder_prop(&builder, key, 0);
  spa_pod_frame choice{};
  spa_pod_builder_push_choice(&builder, &choice, choiceType, 0);
  for (const auto value : values) spa_pod_builder_int(&builder, value);
  spa_pod_builder_pop(&builder, &choice);
}

const spa_pod* buildBufferParams(spa_pod_builder& builder, std::int32_t bytes, std::int32_t stride,
                                  std::int32_t planes, bool dmaBuf) {
  spa_pod_frame object{};
  spa_pod_builder_push_object(&builder, &object, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
  const std::array<std::int32_t, 3> bufferCounts{4, 2, 8};
  addIntChoiceProperty(builder, SPA_PARAM_BUFFERS_buffers, SPA_CHOICE_Range, bufferCounts);
  addIntProperty(builder, SPA_PARAM_BUFFERS_blocks, planes);
  addIntProperty(builder, SPA_PARAM_BUFFERS_size, bytes);
  addIntProperty(builder, SPA_PARAM_BUFFERS_stride, stride);
  addIntProperty(builder, SPA_PARAM_BUFFERS_align, 16);
  const std::array<std::int32_t, 1> dataTypes{1 << (dmaBuf ? SPA_DATA_DmaBuf : SPA_DATA_MemFd)};
  addIntChoiceProperty(builder, SPA_PARAM_BUFFERS_dataType, SPA_CHOICE_Flags, dataTypes);
  return static_cast<const spa_pod*>(spa_pod_builder_pop(&builder, &object));
}

const spa_pod* buildMetaParams(spa_pod_builder& builder) {
  spa_pod_frame object{};
  spa_pod_builder_push_object(&builder, &object, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
  addIdProperty(builder, SPA_PARAM_META_type, SPA_META_Header);
  addIntProperty(builder, SPA_PARAM_META_size, static_cast<std::int32_t>(sizeof(spa_meta_header)));
  return static_cast<const spa_pod*>(spa_pod_builder_pop(&builder, &object));
}

// modifiers empty: shared memory. One modifier is fixed; several are left for the consumer to choose from.
const spa_pod* buildFormatParams(spa_pod_builder& builder, const spa_rectangle& frameSize, std::uint32_t format,
                                 std::span<const std::uint64_t> modifiers, bool hdr, bool pq) {
  spa_pod_frame object{};
  spa_pod_builder_push_object(&builder, &object, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
  addIdProperty(builder, SPA_FORMAT_mediaType, SPA_MEDIA_TYPE_video);
  addIdProperty(builder, SPA_FORMAT_mediaSubtype, SPA_MEDIA_SUBTYPE_raw);
  addIdProperty(builder, SPA_FORMAT_VIDEO_format, format);
  if (modifiers.size() == 1) {
    spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
    spa_pod_builder_long(&builder, static_cast<std::int64_t>(modifiers.front()));
  } else if (!modifiers.empty()) {
    spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_modifier,
                         SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
    spa_pod_frame choice{};
    spa_pod_builder_push_choice(&builder, &choice, SPA_CHOICE_Enum, 0);
    spa_pod_builder_long(&builder, static_cast<std::int64_t>(modifiers.front()));
    for (const std::uint64_t modifier : modifiers) spa_pod_builder_long(&builder, static_cast<std::int64_t>(modifier));
    spa_pod_builder_pop(&builder, &choice);
  }
  const auto [transfer, primaries] = colorimetry(format, hdr, pq);
  addIdProperty(builder, SPA_FORMAT_VIDEO_transferFunction, transfer);
  addIdProperty(builder, SPA_FORMAT_VIDEO_colorPrimaries, primaries);
  spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_size, 0);
  spa_pod_builder_rectangle(&builder, frameSize.width, frameSize.height);
  spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_framerate, 0);
  spa_pod_frame choice{};
  spa_pod_builder_push_choice(&builder, &choice, SPA_CHOICE_Range, 0);
  constexpr std::array<spa_fraction, 3> rates{{{60, 1}, {1, 1}, {60, 1}}};
  for (const auto& rate : rates) spa_pod_builder_fraction(&builder, rate.num, rate.denom);
  spa_pod_builder_pop(&builder, &choice);
  return static_cast<const spa_pod*>(spa_pod_builder_pop(&builder, &object));
}

// One row of XBGR2101010 (tenBit) or XRGB8888 pixels in a shared-memory format. PQ pixels
// from an HDR source stay PQ in ARGB64 and are tone-mapped for BGRx.
void writeRow(std::uint8_t* out, const std::uint32_t* in, std::uint32_t width, bool tenBit, std::uint32_t format,
              const zwui::PqToSdr* pq) {
  if (format == SPA_VIDEO_FORMAT_ARGB64) {
    auto* words = reinterpret_cast<std::uint16_t*>(out);
    for (std::uint32_t x = 0; x < width; ++x, words += 4) {
      words[0] = 0xffffU;
      for (unsigned index = 0; index < 3; ++index) {
        const std::uint32_t v = tenBit ? (in[x] >> (10U * index)) & 0x3ffU : (in[x] >> (16U - 8U * index)) & 0xffU;
        words[1 + index] = static_cast<std::uint16_t>(tenBit ? (v << 6U) | (v >> 4U) : v * 257U);
      }
    }
    return;
  }
  if (!tenBit) {
    std::memcpy(out, in, static_cast<std::size_t>(width) * 4U);
    return;
  }
  for (std::uint32_t x = 0; x < width; ++x) {
    std::uint32_t word = 0xff000000U;
    if (pq != nullptr) {
      const auto rgb = pq->rgb16(in[x]);
      for (unsigned index = 0; index < 3; ++index)
        word |= ((static_cast<std::uint32_t>(rgb[index]) * 255U + 32767U) / 65535U) << (16U - 8U * index);
    } else {
      for (unsigned index = 0; index < 3; ++index)
        word |= ((((in[x] >> (10U * index)) & 0x3ffU) * 255U + 511U) / 1023U) << (16U - 8U * index);
    }
    std::memcpy(out + static_cast<std::size_t>(x) * 4U, &word, sizeof(word));
  }
}

}  // namespace

struct PipeWireStream::Impl {
  struct Allocation {
    std::vector<zwayland::wire::FileDescriptor> fds;
    std::vector<DmabufPlane> planes;
    void* mapping = nullptr;
    std::size_t size = 0;
    gbm_bo* bo = nullptr;
    std::uint32_t stride = 0;
    std::uint32_t drmFormat = 0;
    std::uint64_t modifier = kLinear;
    std::uint64_t key = 0;

    Allocation() = default;
    Allocation(const Allocation&) = delete;
    Allocation& operator=(const Allocation&) = delete;
    Allocation(Allocation&& other) noexcept { *this = std::move(other); }
    Allocation& operator=(Allocation&& other) noexcept {
      if (this == &other) return *this;
      release();
      fds = std::move(other.fds);
      planes = std::move(other.planes);
      mapping = std::exchange(other.mapping, nullptr);
      size = std::exchange(other.size, 0);
      bo = std::exchange(other.bo, nullptr);
      stride = std::exchange(other.stride, 0);
      drmFormat = std::exchange(other.drmFormat, 0);
      modifier = std::exchange(other.modifier, kLinear);
      key = std::exchange(other.key, 0);
      return *this;
    }
    ~Allocation() { release(); }

    void release() {
      if (mapping != nullptr) munmap(mapping, size);
      if (bo != nullptr) gbm_bo_destroy(bo);
      mapping = nullptr;
      bo = nullptr;
      size = 0;
      stride = 0;
      fds.clear();
      planes.clear();
    }
  };
  PipeWireStream* q = nullptr;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  Options options;
  std::function<void(std::function<void()>)> post;
  pw_thread_loop* loop = nullptr;
  pw_context* context = nullptr;
  pw_core* core = nullptr;
  pw_stream* stream = nullptr;
  struct GbmDevice {
    zwayland::wire::FileDescriptor fd;
    gbm_device* gbm = nullptr;
    std::optional<dev_t> id;
  };
  // Kept until the stream ends: buffers from a previous source GPU may still be alive.
  std::vector<GbmDevice> gbmDevices;
  // The compositor's capture GPU, or null to try every device.
  gbm_device* source = nullptr;
  // Per DRM format, the compositor's modifiers that GBM can allocate here.
  std::unordered_map<std::uint32_t, std::vector<std::uint64_t>> modifiers;
  spa_hook listener{};
  std::atomic<std::uint32_t> node{PW_ID_ANY};
  std::atomic<std::uint64_t> sequence{0};
  std::atomic<bool> dmaBufFormat{false};
  std::atomic<std::uint32_t> format{SPA_VIDEO_FORMAT_BGRx};
  // Fixed by negotiation; guarded by the thread loop lock like everything below.
  std::uint64_t modifier = kLinear;
  std::uint32_t planes = 1;
  gbm_device* gbm = nullptr;
  pw_buffer* held = nullptr;
  // Tone-maps PQ pixels for BGRx shared memory.
  std::optional<zwui::PqToSdr> pq;
  std::string error;
  std::unordered_map<pw_buffer*, Allocation> allocations;

  // Callbacks run on the portal loop, never on PipeWire's thread.
  void emit(std::function<void()> PipeWireStream::* member) {
    if (post) post([stream = q, member, alive = std::weak_ptr<bool>(q->alive_)] {
      if (alive.expired()) return;
      if (const auto& callback = stream->*member) callback();
    });
  }

  bool pqPixels() const { return options.hdr && options.ten_bit; }

  std::uint32_t bytesPerPixel() const {
    const auto* found = videoFormat(format.load());
    return found == nullptr ? 4U : found->bytes;
  }

  gbm_device* addDevice(const char* path, std::optional<dev_t> id) {
    zwayland::wire::FileDescriptor fd(open(path, O_RDWR | O_CLOEXEC));
    if (fd.get() < 0) return nullptr;
    gbm_device* device = gbm_create_device(fd.get());
    if (device != nullptr) gbmDevices.push_back({std::move(fd), device, id});
    return device;
  }

  std::vector<gbm_device*> candidates() const {
    if (source != nullptr) return {source};
    std::vector<gbm_device*> all;
    for (const auto& entry : gbmDevices) all.push_back(entry.gbm);
    return all;
  }

  // The compositor's capture GPU when it named one, so buffers never cross devices.
  void initializeDmaBuf() {
    source = nullptr;
    if (options.device) {
      for (const auto& entry : gbmDevices)
        if (entry.id == options.device) source = entry.gbm;
      drmDevicePtr device = nullptr;
      if (source == nullptr && drmGetDeviceFromDevId(*options.device, 0, &device) == 0 && device != nullptr) {
        if ((device->available_nodes & (1 << DRM_NODE_RENDER)) != 0)
          source = addDevice(device->nodes[DRM_NODE_RENDER], options.device);
        else if ((device->available_nodes & (1 << DRM_NODE_PRIMARY)) != 0)
          source = addDevice(device->nodes[DRM_NODE_PRIMARY], options.device);
        drmFreeDevice(&device);
      }
      if (source != nullptr) return;
    }
    if (std::ranges::any_of(gbmDevices, [](const auto& entry) { return !entry.id; })) return;
    std::array<drmDevicePtr, 64> devices{};
    const int count = drmGetDevices2(0, devices.data(), static_cast<int>(devices.size()));
    if (count < 0) return;
    for (int index = 0; index < count; ++index) {
      const auto* device = devices[static_cast<std::size_t>(index)];
      if (device != nullptr && (device->available_nodes & (1 << DRM_NODE_RENDER)) != 0)
        (void)addDevice(device->nodes[DRM_NODE_RENDER], std::nullopt);
    }
    drmFreeDevices(devices.data(), count);
  }

  void probeModifiers() {
    modifiers.clear();
    for (const auto& [drm, candidate] : options.dmabuf_modifiers) {
      auto& list = modifiers[drm];
      if (std::ranges::contains(list, candidate)) continue;
      for (gbm_device* device : candidates()) {
        gbm_bo* bo = gbm_bo_create_with_modifiers2(device, 64, 64, drm, &candidate, 1, GBM_BO_USE_RENDERING);
        if (bo == nullptr) continue;
        const bool exact = gbm_bo_get_modifier(bo) == candidate;
        gbm_bo_destroy(bo);
        if (exact) { list.push_back(candidate); break; }
      }
    }
  }

  // DMA-BUFs the compositor renders into come first, deepest first; shared memory is the fallback.
  std::vector<const spa_pod*> formatParams(spa_pod_builder& builder, std::optional<std::pair<std::uint32_t, std::uint64_t>> fixed) {
    const spa_rectangle frameSize{width, height};
    std::vector<const spa_pod*> params;
    if (fixed) {
      const std::uint64_t chosen = fixed->second;
      params.push_back(buildFormatParams(builder, frameSize, fixed->first, std::span(&chosen, 1), options.hdr, pqPixels()));
    }
    for (const auto& video : kFormats) {
      if (video.drm == 0 || (!options.deep && video.drm != DRM_FORMAT_XRGB8888)) continue;
      const auto found = modifiers.find(video.drm);
      if (found == modifiers.end() || found->second.empty()) continue;
      params.push_back(buildFormatParams(builder, frameSize, video.spa, found->second, options.hdr, pqPixels()));
    }
    if (options.deep) params.push_back(buildFormatParams(builder, frameSize, SPA_VIDEO_FORMAT_ARGB64, {}, options.hdr, pqPixels()));
    params.push_back(buildFormatParams(builder, frameSize, SPA_VIDEO_FORMAT_BGRx, {}, options.hdr, pqPixels()));
    return params;
  }

  gbm_bo* createBo(gbm_device* device, std::uint32_t drm, std::span<const std::uint64_t> list) const {
    return gbm_bo_create_with_modifiers2(device, width, height, drm, list.data(), static_cast<unsigned>(list.size()),
                                         GBM_BO_USE_RENDERING);
  }

  bool allocateDmaBuf(pw_buffer* wrapper) {
    const auto* video = videoFormat(format.load());
    spa_buffer* buffer = wrapper->buffer;
    if (video == nullptr || video->drm == 0 || gbm == nullptr || buffer->n_datas < planes) return false;
    gbm_bo* bo = createBo(gbm, video->drm, std::span(&modifier, 1));
    if (bo == nullptr) return false;
    Allocation allocation;
    allocation.bo = bo;
    allocation.drmFormat = video->drm;
    allocation.modifier = gbm_bo_get_modifier(bo);
    allocation.stride = gbm_bo_get_stride_for_plane(bo, 0);
    const auto count = static_cast<std::uint32_t>(gbm_bo_get_plane_count(bo));
    if (count != planes || allocation.modifier != modifier) return false;
    for (std::uint32_t plane = 0; plane < count; ++plane) {
      allocation.fds.emplace_back(gbm_bo_get_fd_for_plane(bo, static_cast<int>(plane)));
      if (allocation.fds.back().get() < 0) return false;
      allocation.planes.push_back({allocation.fds.back().get(), gbm_bo_get_offset(bo, static_cast<int>(plane)),
                                   gbm_bo_get_stride_for_plane(bo, static_cast<int>(plane))});
    }
    allocation.key = nextKey.fetch_add(1);
    const auto [stored, inserted] = allocations.try_emplace(wrapper, std::move(allocation));
    if (!inserted) return false;
    for (std::uint32_t index = 0; index < count; ++index) {
      const DmabufPlane& plane = stored->second.planes[index];
      spa_data& data = buffer->datas[index];
      const off_t end = lseek(plane.fd, 0, SEEK_END);
      data.type = SPA_DATA_DmaBuf;
      data.flags = SPA_DATA_FLAG_READABLE | SPA_DATA_FLAG_WRITABLE | SPA_DATA_FLAG_MAPPABLE;
      data.fd = plane.fd;
      data.mapoffset = 0;
      data.maxsize = end > 0 ? static_cast<std::uint32_t>(std::min<off_t>(end, UINT32_MAX)) : plane.stride * height;
      data.data = nullptr;
      if (data.chunk != nullptr) {
        data.chunk->offset = plane.offset;
        data.chunk->size = 0;
        data.chunk->stride = static_cast<std::int32_t>(plane.stride);
        data.chunk->flags = SPA_CHUNK_FLAG_NONE;
      }
    }
    return true;
  }

  bool allocateMemFd(pw_buffer* wrapper) {
    spa_data& plane = wrapper->buffer->datas[0];
    const std::uint32_t stride = width * bytesPerPixel();
    const std::size_t bytes = static_cast<std::size_t>(stride) * height;
    Allocation allocation;
    allocation.fds.emplace_back(memfd_create("zwwm-pipewire-frame", MFD_CLOEXEC));
    const int fd = allocation.fds.back().get();
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(bytes)) != 0) return false;
    allocation.mapping = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (allocation.mapping == MAP_FAILED) { allocation.mapping = nullptr; return false; }
    allocation.size = bytes;
    allocation.stride = stride;
    allocation.planes.push_back({fd, 0, stride});
    allocation.key = nextKey.fetch_add(1);
    const auto [stored, inserted] = allocations.try_emplace(wrapper, std::move(allocation));
    if (!inserted) return false;
    plane.type = SPA_DATA_MemFd;
    plane.flags = SPA_DATA_FLAG_READABLE | SPA_DATA_FLAG_WRITABLE | SPA_DATA_FLAG_MAPPABLE;
    plane.fd = fd;
    plane.mapoffset = 0;
    plane.maxsize = static_cast<std::uint32_t>(bytes);
    plane.data = stored->second.mapping;
    if (plane.chunk != nullptr) {
      plane.chunk->offset = 0;
      plane.chunk->size = 0;
      plane.chunk->stride = static_cast<std::int32_t>(stride);
      plane.chunk->flags = SPA_CHUNK_FLAG_NONE;
    }
    return true;
  }

  // Under the thread loop lock: fills the chunks and header, then hands the buffer to PipeWire.
  void queue(pw_buffer* wrapper, const Allocation& allocation, std::uint64_t seconds, std::uint32_t nanoseconds) {
    spa_buffer* buffer = wrapper->buffer;
    for (std::uint32_t index = 0; index < allocation.planes.size() && index < buffer->n_datas; ++index) {
      spa_chunk* chunk = buffer->datas[index].chunk;
      if (chunk == nullptr) continue;
      chunk->offset = allocation.planes[index].offset;
      chunk->stride = static_cast<std::int32_t>(allocation.planes[index].stride);
      chunk->size = buffer->datas[index].maxsize - std::min(buffer->datas[index].maxsize, chunk->offset);
      chunk->flags = SPA_CHUNK_FLAG_NONE;
    }
    if (auto* header = static_cast<spa_meta_header*>(spa_buffer_find_meta_data(buffer, SPA_META_Header,
                                                                               sizeof(spa_meta_header)));
        header != nullptr) {
      header->flags = 0;
      header->seq = static_cast<std::uint32_t>(sequence.fetch_add(1));
      header->pts = static_cast<std::int64_t>(seconds * 1000000000ULL + nanoseconds);
      header->dts_offset = 0;
    }
    if (wrapper == held) held = nullptr;
    pw_stream_queue_buffer(stream, wrapper);
  }

  void updateFormats(std::optional<std::pair<std::uint32_t, std::uint64_t>> fixed) {
    std::uint8_t storage[8192];
    spa_pod_builder builder{};
    spa_pod_builder_init(&builder, storage, sizeof(storage));
    auto params = formatParams(builder, fixed);
    pw_stream_update_params(stream, params.data(), static_cast<std::uint32_t>(params.size()));
  }

  // The consumer left several modifiers open: GBM picks one, and the format is offered again with it fixed.
  bool fixate(std::uint32_t drm, const spa_pod_prop& property, std::uint32_t spaFormat) {
    std::uint32_t count = 0, choice = 0;
    const spa_pod* values = spa_pod_get_values(&property.value, &count, &choice);
    if (values == nullptr || SPA_POD_TYPE(values) != SPA_TYPE_Long || count == 0) return false;
    const auto* listed = static_cast<const std::uint64_t*>(SPA_POD_BODY_CONST(values));
    std::vector<std::uint64_t> candidates;
    for (std::uint32_t index = choice == SPA_CHOICE_None || count == 1 ? 0 : 1; index < count; ++index)
      if (!std::ranges::contains(candidates, listed[index])) candidates.push_back(listed[index]);
    if (candidates.empty()) candidates.push_back(listed[0]);
    for (gbm_device* device : this->candidates()) {
      gbm_bo* bo = createBo(device, drm, candidates);
      if (bo == nullptr) continue;
      const std::uint64_t chosen = gbm_bo_get_modifier(bo);
      gbm_bo_destroy(bo);
      updateFormats(std::pair{spaFormat, chosen});
      return true;
    }
    return false;
  }

  static void stateChanged(void* data, pw_stream_state, pw_stream_state state, const char* message) {
    auto* self = static_cast<Impl*>(data);
    if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
      const std::uint32_t id = pw_stream_get_node_id(self->stream);
      const bool first = id != PW_ID_ANY && self->node.exchange(id) == PW_ID_ANY;
      if (first) self->emit(&PipeWireStream::on_ready);
      if (first || state == PW_STREAM_STATE_STREAMING) self->emit(&PipeWireStream::on_frame_needed);
    } else if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
      if (message != nullptr) self->error = message;
      self->emit(&PipeWireStream::on_failed);
    }
  }
  static void paramChanged(void* data, std::uint32_t id, const spa_pod* param) {
    auto* self = static_cast<Impl*>(data);
    if (id != SPA_PARAM_Format || param == nullptr) return;
    spa_video_info_raw info{};
    const bool parsed = spa_format_video_raw_parse(param, &info) >= 0 && videoFormat(info.format) != nullptr;
    const std::uint32_t spaFormat = parsed ? info.format : SPA_VIDEO_FORMAT_BGRx;
    const auto* video = videoFormat(spaFormat);
    const spa_pod_prop* property = spa_pod_find_prop(param, nullptr, SPA_FORMAT_VIDEO_modifier);
    const bool dmaBuf = property != nullptr && video->drm != 0;
    if (dmaBuf && (property->flags & SPA_POD_PROP_FLAG_DONT_FIXATE) != 0) {
      if (!self->fixate(video->drm, *property, spaFormat)) self->emit(&PipeWireStream::on_failed);
      return;
    }
    self->format.store(spaFormat);
    self->dmaBufFormat.store(dmaBuf);
    self->planes = 1;
    self->gbm = nullptr;
    if (dmaBuf) {
      self->modifier = info.modifier;
      for (gbm_device* device : self->candidates()) {
        gbm_bo* bo = self->createBo(device, video->drm, std::span(&self->modifier, 1));
        if (bo == nullptr) continue;
        self->planes = static_cast<std::uint32_t>(gbm_bo_get_plane_count(bo));
        self->gbm = device;
        gbm_bo_destroy(bo);
        break;
      }
      if (self->gbm == nullptr) {
        self->emit(&PipeWireStream::on_failed);
        return;
      }
    }
    std::uint8_t storage[512];
    spa_pod_builder builder{};
    spa_pod_builder_init(&builder, storage, sizeof(storage));
    const int stride = static_cast<int>(self->width * self->bytesPerPixel());
    const int bytes = stride * static_cast<int>(self->height);
    const spa_pod* params[2];
    params[0] = buildBufferParams(builder, bytes, stride, static_cast<std::int32_t>(self->planes), dmaBuf);
    params[1] = buildMetaParams(builder);
    pw_stream_update_params(self->stream, params, 2);
  }
  static void process(void* data) {
    auto* self = static_cast<Impl*>(data);
    self->emit(&PipeWireStream::on_frame_needed);
  }
  static void addBuffer(void* data, pw_buffer* wrapper) {
    auto* self = static_cast<Impl*>(data);
    if (wrapper == nullptr || wrapper->buffer == nullptr || wrapper->buffer->n_datas == 0) return;
    const bool allocated = self->dmaBufFormat.load() ? self->allocateDmaBuf(wrapper) : self->allocateMemFd(wrapper);
    if (!allocated) self->emit(&PipeWireStream::on_failed);
  }
  static void removeBuffer(void* data, pw_buffer* wrapper) {
    auto* self = static_cast<Impl*>(data);
    const auto found = self->allocations.find(wrapper);
    if (found == self->allocations.end()) return;
    if (wrapper == self->held) self->held = nullptr;
    if (wrapper != nullptr && wrapper->buffer != nullptr)
      for (std::uint32_t index = 0; index < wrapper->buffer->n_datas; ++index) {
        wrapper->buffer->datas[index].fd = -1;
        wrapper->buffer->datas[index].data = nullptr;
      }
    const std::uint64_t key = found->second.key;
    if (found->second.bo != nullptr && self->post)
      self->post([stream = self->q, key, alive = std::weak_ptr<bool>(self->q->alive_)] {
        if (!alive.expired() && stream->on_buffer_removed) stream->on_buffer_removed(key);
      });
    self->allocations.erase(found);
  }
};

PipeWireStream::PipeWireStream(std::uint32_t width, std::uint32_t height, Options options,
                               std::function<void(std::function<void()>)> post)
    : impl_(std::make_unique<Impl>()) {
  impl_->q = this;
  impl_->width = width;
  impl_->height = height;
  impl_->options = std::move(options);
  impl_->post = std::move(post);
  if (impl_->options.hdr) impl_->pq.emplace(impl_->options.reference_luminance);
}

PipeWireStream::~PipeWireStream() {
  if (impl_->loop != nullptr) pw_thread_loop_stop(impl_->loop);
  if (impl_->stream != nullptr) pw_stream_destroy(impl_->stream);
  if (impl_->core != nullptr) pw_core_disconnect(impl_->core);
  if (impl_->context != nullptr) pw_context_destroy(impl_->context);
  if (impl_->loop != nullptr) pw_thread_loop_destroy(impl_->loop);
  impl_->allocations.clear();
  for (const auto& entry : impl_->gbmDevices) gbm_device_destroy(entry.gbm);
  impl_->gbmDevices.clear();
}

bool PipeWireStream::start() {
  if (impl_->width == 0 || impl_->height == 0 || impl_->width > INT32_MAX / 8) return false;
  static std::once_flag initialized;
  std::call_once(initialized, [] { pw_init(nullptr, nullptr); });
  impl_->initializeDmaBuf();
  impl_->probeModifiers();
  impl_->loop = pw_thread_loop_new("zwwm-screencast", nullptr);
  impl_->context = impl_->loop == nullptr ? nullptr : pw_context_new(pw_thread_loop_get_loop(impl_->loop), nullptr, 0);
  impl_->core = impl_->context == nullptr ? nullptr : pw_context_connect(impl_->context, nullptr, 0);
  if (impl_->core == nullptr) {
    impl_->error = "could not connect to the PipeWire daemon";
    return false;
  }
  pw_properties* properties = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen",
      PW_KEY_NODE_NAME, "zwwm-screencast", PW_KEY_NODE_DESCRIPTION, "zwwm screen cast", nullptr);
  impl_->stream = pw_stream_new(impl_->core, "zwwm screen cast", properties);
  if (impl_->stream == nullptr) return false;
  static const pw_stream_events events = [] {
    pw_stream_events value{};
    value.version = PW_VERSION_STREAM_EVENTS;
    value.state_changed = Impl::stateChanged;
    value.param_changed = Impl::paramChanged;
    value.add_buffer = Impl::addBuffer;
    value.remove_buffer = Impl::removeBuffer;
    value.process = Impl::process;
    return value;
  }();
  pw_stream_add_listener(impl_->stream, &impl_->listener, &events, impl_.get());

  std::uint8_t storage[8192];
  spa_pod_builder builder{};
  spa_pod_builder_init(&builder, storage, sizeof(storage));
  auto params = impl_->formatParams(builder, std::nullopt);
  if (pw_thread_loop_start(impl_->loop) < 0) return false;
  pw_thread_loop_lock(impl_->loop);
  const int result = pw_stream_connect(impl_->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
       static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS), params.data(),
       static_cast<std::uint32_t>(params.size()));
  pw_thread_loop_unlock(impl_->loop);
  if (result < 0) {
    impl_->error = spa_strerror(result);
    return false;
  }
  return true;
}

void PipeWireStream::set_hdr(bool hdr, std::uint32_t reference_luminance) {
  if (impl_->stream == nullptr || impl_->loop == nullptr) return;
  pw_thread_loop_lock(impl_->loop);
  if (hdr != impl_->options.hdr || (hdr && reference_luminance != impl_->options.reference_luminance)) {
    impl_->options.hdr = hdr;
    impl_->options.reference_luminance = reference_luminance;
    if (hdr) impl_->pq.emplace(reference_luminance);
    impl_->updateFormats(std::nullopt);
  }
  pw_thread_loop_unlock(impl_->loop);
}

bool PipeWireStream::hdr() const { return impl_->options.hdr; }
bool PipeWireStream::dmabuf() const { return impl_->dmaBufFormat.load(); }

void PipeWireStream::set_source(std::optional<dev_t> device,
                                std::vector<std::pair<std::uint32_t, std::uint64_t>> dmabuf_modifiers) {
  if (impl_->stream == nullptr || impl_->loop == nullptr) return;
  pw_thread_loop_lock(impl_->loop);
  if (device != impl_->options.device || dmabuf_modifiers != impl_->options.dmabuf_modifiers) {
    impl_->options.device = device;
    impl_->options.dmabuf_modifiers = std::move(dmabuf_modifiers);
    impl_->initializeDmaBuf();
    impl_->probeModifiers();
    impl_->updateFormats(std::nullopt);
  }
  pw_thread_loop_unlock(impl_->loop);
}

std::optional<dev_t> PipeWireStream::source() const { return impl_->options.device; }

std::optional<DmabufTarget> PipeWireStream::acquire() {
  if (impl_->stream == nullptr || impl_->loop == nullptr || !impl_->dmaBufFormat.load()) return std::nullopt;
  pw_thread_loop_lock(impl_->loop);
  if (impl_->held == nullptr) impl_->held = pw_stream_dequeue_buffer(impl_->stream);
  std::optional<DmabufTarget> target;
  if (impl_->held != nullptr && impl_->held->buffer != nullptr && impl_->held->buffer->n_datas != 0)
    if (const auto found = impl_->allocations.find(impl_->held);
        found != impl_->allocations.end() && found->second.bo != nullptr)
      target = DmabufTarget{.key = found->second.key, .format = found->second.drmFormat, .width = impl_->width,
                            .height = impl_->height, .modifier = found->second.modifier,
                            .planes = found->second.planes};
  pw_thread_loop_unlock(impl_->loop);
  return target;
}

bool PipeWireStream::present(std::uint64_t key, std::uint64_t seconds, std::uint32_t nanoseconds) {
  if (impl_->stream == nullptr || impl_->loop == nullptr) return false;
  pw_thread_loop_lock(impl_->loop);
  const auto found = impl_->held == nullptr ? impl_->allocations.end() : impl_->allocations.find(impl_->held);
  const bool matches = found != impl_->allocations.end() && found->second.key == key;
  if (matches) impl_->queue(impl_->held, found->second, seconds, nanoseconds);
  pw_thread_loop_unlock(impl_->loop);
  return matches;
}

// Shared memory only: DMA-BUFs are written by the compositor's GPU, never from the CPU.
bool PipeWireStream::submit(const std::vector<std::uint32_t>& pixels, bool tenBit, std::uint64_t seconds,
                            std::uint32_t nanoseconds) {
  if (impl_->stream == nullptr || impl_->loop == nullptr || impl_->dmaBufFormat.load() ||
      pixels.size() != static_cast<std::size_t>(impl_->width) * impl_->height) return false;
  pw_thread_loop_lock(impl_->loop);
  pw_buffer* wrapper = impl_->held != nullptr ? impl_->held : pw_stream_dequeue_buffer(impl_->stream);
  if (wrapper == nullptr || wrapper->buffer == nullptr || wrapper->buffer->n_datas == 0) {
    pw_thread_loop_unlock(impl_->loop);
    return false;
  }
  const auto allocation = impl_->allocations.find(wrapper);
  const auto release = [&] {
    if (wrapper != impl_->held) pw_stream_queue_buffer(impl_->stream, wrapper);
    pw_thread_loop_unlock(impl_->loop);
    return false;
  };
  if (allocation == impl_->allocations.end() || allocation->second.mapping == nullptr ||
      allocation->second.size < static_cast<std::size_t>(allocation->second.stride) * impl_->height)
    return release();
  const std::uint32_t format = impl_->format.load();
  const zwui::PqToSdr* pq = tenBit && impl_->options.hdr && impl_->pq ? &*impl_->pq : nullptr;
  for (std::uint32_t row = 0; row < impl_->height; ++row)
    writeRow(static_cast<std::uint8_t*>(allocation->second.mapping) + static_cast<std::size_t>(row) * allocation->second.stride,
             pixels.data() + static_cast<std::size_t>(row) * impl_->width, impl_->width, tenBit, format, pq);
  impl_->queue(wrapper, allocation->second, seconds, nanoseconds);
  pw_thread_loop_unlock(impl_->loop);
  return true;
}

std::uint32_t PipeWireStream::node_id() const { return impl_->node.load(); }
const std::string& PipeWireStream::error() const { return impl_->error; }
