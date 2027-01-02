#include "zwwm-vlk/image.hpp"

#include <libdrm/drm_fourcc.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace zwwm::vlk {
namespace {

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

std::string result_text(const char* operation, vk::Result result) {
  return std::string(operation) + " failed (VkResult " + std::to_string(static_cast<int>(result)) + ")";
}

bool same_file(int left, int right) {
  if (left == right) return true;
  struct stat a {}, b {};
  return fstat(left, &a) == 0 && fstat(right, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

std::uint32_t bytes_per_pixel(vk::Format format) {
  switch (format) {
    case vk::Format::eR8Unorm:
      return 1;
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eA2R10G10B10UnormPack32:
    case vk::Format::eA2B10G10R10UnormPack32:
      return 4;
    default:
      return 0;
  }
}

void warn_sync_file_once(const char* operation) {
  static std::atomic_bool warned{false};
  if (!warned.exchange(true))
    std::fprintf(stderr, "zwwm: DMA-BUF %s is unavailable (%s); relying on driver implicit sync\n",
                 operation, std::strerror(errno));
}

constexpr vk::ImageSubresourceRange kColorRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, vk::RemainingArrayLayers};

}  // namespace

std::shared_ptr<Image> Image::create(std::shared_ptr<Device> device, std::uint32_t width, std::uint32_t height,
                                     vk::Format format, vk::ImageUsageFlags usage, std::string* error) {
  return allocate(std::move(device), width, height, 1, false, format, usage, error);
}

std::shared_ptr<Image> Image::create_array(std::shared_ptr<Device> device, std::uint32_t width,
                                           std::uint32_t height, std::uint32_t layers, vk::Format format,
                                           vk::ImageUsageFlags usage, std::string* error) {
  return allocate(std::move(device), width, height, layers, true, format, usage, error);
}

std::shared_ptr<Image> Image::allocate(std::shared_ptr<Device> device, std::uint32_t width, std::uint32_t height,
                                       std::uint32_t layers, bool array, vk::Format format,
                                       vk::ImageUsageFlags usage, std::string* error) {
  if (device == nullptr || width == 0 || height == 0 || layers == 0) {
    (void)fail(error, "Vulkan images need a device and positive dimensions");
    return nullptr;
  }
  const auto limit = device->limits().maxImageDimension2D;
  if (width > limit || height > limit || layers > device->limits().maxImageArrayLayers) {
    (void)fail(error, "image exceeds the GPU texture size limit");
    return nullptr;
  }
  std::shared_ptr<Image> image(new Image(std::move(device)));
  image->format_ = format;
  image->width_ = width;
  image->height_ = height;
  image->layers_ = layers;
  image->array_ = array;
  image->usage_ = usage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst |
                  vk::ImageUsageFlagBits::eTransferSrc;
  const vk::Device handle = image->device_->handle();
  const vk::ImageCreateInfo info{
      .imageType = vk::ImageType::e2D,
      .format = format,
      .extent = {width, height, 1},
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eOptimal,
      .usage = image->usage_,
      .sharingMode = vk::SharingMode::eExclusive,
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  if (const vk::Result result = handle.createImage(&info, nullptr, &image->image_); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkCreateImage", result));
    return nullptr;
  }
  vk::MemoryRequirements requirements{};
  handle.getImageMemoryRequirements(image->image_, &requirements);
  const auto type = image->device_->memory_type(requirements.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
  const auto any_type = type ? type : image->device_->memory_type(requirements.memoryTypeBits, {});
  if (!any_type) {
    (void)fail(error, "no Vulkan memory type can hold the image");
    return nullptr;
  }
  const vk::MemoryAllocateInfo allocate_info{
      .allocationSize = requirements.size,
      .memoryTypeIndex = *any_type,
  };
  vk::DeviceMemory memory = nullptr;
  if (const vk::Result result = handle.allocateMemory(&allocate_info, nullptr, &memory); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkAllocateMemory", result));
    return nullptr;
  }
  image->memory_.push_back(memory);
  if (const vk::Result result = handle.bindImageMemory(image->image_, memory, 0); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkBindImageMemory", result));
    return nullptr;
  }
  if (!image->create_view(false, error)) return nullptr;
  return image;
}

std::shared_ptr<Image> Image::import_dmabuf(std::shared_ptr<Device> device, const DmabufAttributes& attributes,
                                            vk::ImageUsageFlags usage, std::string* error) {
  if (device == nullptr || !device->dmabuf_import()) {
    (void)fail(error, "the Vulkan device cannot import DMA-BUFs");
    return nullptr;
  }
  std::string validation;
  if (!attributes.valid(&validation)) {
    (void)fail(error, validation);
    return nullptr;
  }
  const DmabufFormat* format = device->dmabuf_format(attributes.format);
  if (format == nullptr) {
    char name[5]{};
    std::memcpy(name, &attributes.format, 4);
    (void)fail(error, std::string("DRM format ") + name + " has no Vulkan import path");
    return nullptr;
  }
  // Implicit-modifier buffers are linear on every driver zwwm can import from.
  std::uint64_t modifier = attributes.planes.front().modifier;
  if (modifier == DRM_FORMAT_MOD_INVALID) modifier = DRM_FORMAT_MOD_LINEAR;
  const DmabufModifier* layout = format->find(modifier);
  const bool wants_sample = static_cast<bool>(usage & vk::ImageUsageFlagBits::eSampled);
  const bool wants_render = static_cast<bool>(usage & vk::ImageUsageFlagBits::eColorAttachment);
  if (layout == nullptr || (wants_sample && !layout->sampled) || (wants_render && !layout->render)) {
    char text[64]{};
    std::snprintf(text, sizeof(text), "modifier 0x%016llx", static_cast<unsigned long long>(modifier));
    (void)fail(error, std::string(text) + " is not importable for this use");
    return nullptr;
  }
  const vk::Extent2D limit = wants_render ? layout->render_extent : layout->sampled_extent;
  if (attributes.width > limit.width || attributes.height > limit.height) {
    (void)fail(error, "DMA-BUF exceeds the importable image size");
    return nullptr;
  }
  if (attributes.planes.size() < layout->planes) {
    (void)fail(error, "DMA-BUF provides fewer planes than its modifier requires");
    return nullptr;
  }
  const std::uint32_t plane_count = layout->planes;
  bool disjoint = false;
  for (std::uint32_t plane = 1; plane < plane_count; ++plane)
    if (!same_file(attributes.planes[0].fd, attributes.planes[plane].fd)) disjoint = true;
  if (disjoint && !layout->disjoint) {
    (void)fail(error, "DMA-BUF planes live in separate buffers but the modifier is not disjoint-capable");
    return nullptr;
  }

  std::shared_ptr<Image> image(new Image(std::move(device)));
  image->format_ = format->format;
  image->width_ = attributes.width;
  image->height_ = attributes.height;
  image->usage_ = usage;
  image->external_ = true;
  const vk::Device handle = image->device_->handle();

  std::vector<vk::SubresourceLayout> planes(plane_count);
  for (std::uint32_t plane = 0; plane < plane_count; ++plane)
    planes[plane] = vk::SubresourceLayout{.offset = attributes.planes[plane].offset,
                                          .rowPitch = attributes.planes[plane].stride};
  const vk::ImageDrmFormatModifierExplicitCreateInfoEXT explicit_modifier{
      .drmFormatModifier = modifier,
      .drmFormatModifierPlaneCount = plane_count,
      .pPlaneLayouts = planes.data(),
  };
  const vk::ExternalMemoryImageCreateInfo external{
      .pNext = &explicit_modifier,
      .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT,
  };
  const vk::ImageCreateInfo info{
      .pNext = &external,
      .flags = disjoint ? vk::ImageCreateFlags{vk::ImageCreateFlagBits::eDisjoint} : vk::ImageCreateFlags{},
      .imageType = vk::ImageType::e2D,
      .format = format->format,
      .extent = {attributes.width, attributes.height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eDrmFormatModifierEXT,
      .usage = usage,
      .sharingMode = vk::SharingMode::eExclusive,
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  if (const vk::Result result = handle.createImage(&info, nullptr, &image->image_); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkCreateImage(DMA-BUF)", result));
    return nullptr;
  }

  const std::uint32_t memory_count = disjoint ? plane_count : 1U;
  std::vector<vk::BindImageMemoryInfo> binds(memory_count);
  std::vector<vk::BindImagePlaneMemoryInfo> plane_binds(memory_count);
  for (std::uint32_t index = 0; index < memory_count; ++index) {
    const int fd = attributes.planes[index].fd;
    vk::MemoryFdPropertiesKHR fd_properties{};
    if (const vk::Result result = handle.getMemoryFdPropertiesKHR(
            vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, fd, &fd_properties, image->device_->extensions());
        result != vk::Result::eSuccess) {
      (void)fail(error, result_text("vkGetMemoryFdPropertiesKHR", result));
      return nullptr;
    }
    const auto aspect = static_cast<vk::ImageAspectFlagBits>(
        static_cast<std::uint32_t>(vk::ImageAspectFlagBits::eMemoryPlane0EXT) << index);
    const vk::ImagePlaneMemoryRequirementsInfo plane_requirements{
        .planeAspect = aspect,
    };
    const vk::ImageMemoryRequirementsInfo2 requirements_info{
        .pNext = disjoint ? &plane_requirements : nullptr,
        .image = image->image_,
    };
    vk::MemoryRequirements2 requirements{};
    handle.getImageMemoryRequirements2(&requirements_info, &requirements);
    const auto type = image->device_->memory_type(
        requirements.memoryRequirements.memoryTypeBits & fd_properties.memoryTypeBits, {});
    if (!type) {
      (void)fail(error, "no Vulkan memory type can import the DMA-BUF");
      return nullptr;
    }
    const int duplicated = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (duplicated < 0) {
      (void)fail(error, std::string("could not duplicate DMA-BUF fd: ") + std::strerror(errno));
      return nullptr;
    }
    const vk::MemoryDedicatedAllocateInfo dedicated{
        .image = image->image_,
    };
    const vk::ImportMemoryFdInfoKHR import{
        .pNext = disjoint ? nullptr : &dedicated,
        .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT,
        .fd = duplicated,
    };
    const vk::MemoryAllocateInfo allocate{
        .pNext = &import,
        .allocationSize = requirements.memoryRequirements.size,
        .memoryTypeIndex = *type,
    };
    vk::DeviceMemory memory = nullptr;
    if (const vk::Result result = handle.allocateMemory(&allocate, nullptr, &memory); result != vk::Result::eSuccess) {
      (void)close(duplicated);
      (void)fail(error, result_text("vkAllocateMemory(DMA-BUF)", result));
      return nullptr;
    }
    image->memory_.push_back(memory);
    plane_binds[index] = vk::BindImagePlaneMemoryInfo{.planeAspect = aspect};
    binds[index] = vk::BindImageMemoryInfo{
        .pNext = disjoint ? &plane_binds[index] : nullptr,
        .image = image->image_,
        .memory = memory,
    };
  }
  if (const vk::Result result = handle.bindImageMemory2(memory_count, binds.data()); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkBindImageMemory2(DMA-BUF)", result));
    return nullptr;
  }
  for (std::uint32_t plane = 0; plane < plane_count; ++plane) {
    const int fd = attributes.planes[plane].fd;
    const bool known = std::any_of(image->dmabuf_fds_.begin(), image->dmabuf_fds_.end(),
                                   [fd](int existing) { return same_file(existing, fd); });
    if (known) continue;
    const int duplicated = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (duplicated >= 0) image->dmabuf_fds_.push_back(duplicated);
  }
  // Color attachments require the identity swizzle.
  if (!image->create_view(!format->alpha && !wants_render, error)) return nullptr;
  return image;
}

Image::~Image() {
  const vk::Device handle = device_ != nullptr ? device_->handle() : nullptr;
  if (handle != nullptr) {
    if (view_ != nullptr) handle.destroyImageView(view_, nullptr);
    if (image_ != nullptr) handle.destroyImage(image_, nullptr);
    for (const auto memory : memory_) handle.freeMemory(memory, nullptr);
  }
  for (const int fd : dmabuf_fds_) (void)close(fd);
}

bool Image::create_view(bool opaque, std::string* error) {
  const vk::ImageViewCreateInfo info{
      .image = image_,
      .viewType = array_ ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D,
      .format = format_,
      .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                     opaque ? vk::ComponentSwizzle::eOne : vk::ComponentSwizzle::eIdentity},
      .subresourceRange = kColorRange,
  };
  if (const vk::Result result = device_->handle().createImageView(&info, nullptr, &view_); result != vk::Result::eSuccess)
    return fail(error, result_text("vkCreateImageView", result));
  return true;
}

void Image::transition(vk::CommandBuffer commands, vk::ImageLayout layout, bool discard) {
  vk::ImageMemoryBarrier2 barrier{
      .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
      .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
      .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
      .oldLayout = discard ? vk::ImageLayout::eUndefined : layout_,
      .newLayout = layout,
      .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
      .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
      .image = image_,
      .subresourceRange = kColorRange,
  };
  if (external_ && !owned_) {
    // Foreign contents stay in GENERAL; ALL_COMMANDS chains the acquire after the fence wait.
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
    barrier.srcAccessMask = vk::AccessFlagBits2::eNone;
    barrier.oldLayout = discard ? vk::ImageLayout::eUndefined : vk::ImageLayout::eGeneral;
    barrier.srcQueueFamilyIndex = device_->foreign_queue_family();
    barrier.dstQueueFamilyIndex = device_->queue_family();
    owned_ = true;
  }
  const vk::DependencyInfo dependency{
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &barrier,
  };
  commands.pipelineBarrier2(&dependency);
  layout_ = layout;
  transitioned_ = true;
}

void Image::release(vk::CommandBuffer commands) {
  if (!external_ || !owned_) return;
  const vk::ImageMemoryBarrier2 barrier{
      .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
      .dstStageMask = vk::PipelineStageFlagBits2::eNone,
      .dstAccessMask = vk::AccessFlagBits2::eNone,
      .oldLayout = layout_,
      .newLayout = vk::ImageLayout::eGeneral,
      .srcQueueFamilyIndex = device_->queue_family(),
      .dstQueueFamilyIndex = device_->foreign_queue_family(),
      .image = image_,
      .subresourceRange = kColorRange,
  };
  const vk::DependencyInfo dependency{
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &barrier,
  };
  commands.pipelineBarrier2(&dependency);
  layout_ = vk::ImageLayout::eGeneral;
  owned_ = false;
}

bool Image::upload(std::span<const Region> regions, std::string* error) {
  const std::uint32_t texel = bytes_per_pixel(format_);
  if (texel == 0 || external_) return fail(error, "image does not accept uploads");
  vk::DeviceSize total = 0;
  bool whole = false;
  for (const auto& region : regions) {
    if (region.width == 0 || region.height == 0) continue;
    if (region.data == nullptr || region.x > width_ || region.y > height_ || region.width > width_ - region.x ||
        region.height > height_ - region.y || region.layer >= layers_ || region.row_bytes < region.width * texel)
      return fail(error, "upload rectangle exceeds the image");
    total = (total + 3U) / 4U * 4U + static_cast<vk::DeviceSize>(region.width) * texel * region.height;
    whole = whole || (layers_ == 1 && region.x == 0 && region.y == 0 && region.width == width_ &&
                      region.height == height_);
  }
  if (total == 0) return true;
  auto staging = device_->staging(total, error);
  if (staging == nullptr) return false;
  std::vector<vk::BufferImageCopy> copies;
  copies.reserve(regions.size());
  auto* destination = static_cast<std::byte*>(staging->mapping);
  vk::DeviceSize offset = 0;
  for (const auto& region : regions) {
    if (region.width == 0 || region.height == 0) continue;
    // Buffer offsets must be multiples of the texel size and of 4.
    offset = (offset + 3U) / 4U * 4U;
    const vk::DeviceSize row_bytes = static_cast<vk::DeviceSize>(region.width) * texel;
    const auto* source = static_cast<const std::byte*>(region.data);
    for (std::uint32_t row = 0; row < region.height; ++row)
      std::memcpy(destination + offset + row * row_bytes, source + static_cast<std::size_t>(row) * region.row_bytes,
                  row_bytes);
    copies.push_back({
        .bufferOffset = offset,
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, region.layer, 1},
        .imageOffset = {static_cast<std::int32_t>(region.x), static_cast<std::int32_t>(region.y), 0},
        .imageExtent = {region.width, region.height, 1},
    });
    offset += row_bytes * region.height;
  }
  Commands commands = device_->begin(error);
  if (!commands) return false;
  transition(commands.get(), vk::ImageLayout::eTransferDstOptimal, whole || layout_ == vk::ImageLayout::eUndefined);
  commands.get().copyBufferToImage(staging->buffer, image_, vk::ImageLayout::eTransferDstOptimal,
                                   static_cast<std::uint32_t>(copies.size()), copies.data());
  transition(commands.get(), vk::ImageLayout::eShaderReadOnlyOptimal);
  commands.keep(std::move(staging));
  commands.keep(shared_from_this());
  return device_->submit(commands, nullptr, false, error);
}

bool Image::upload(const std::uint32_t* pixels, std::uint32_t row_pixels, std::uint32_t x, std::uint32_t y,
                   std::uint32_t width, std::uint32_t height, std::string* error) {
  if (pixels == nullptr || width == 0 || height == 0) return true;
  if (bytes_per_pixel(format_) != 4) return fail(error, "image does not accept 32-bit uploads");
  const Region region{pixels, row_pixels * 4U, x, y, width, height, 0};
  return upload(std::span<const Region>(&region, 1), error);
}

bool Image::read(std::span<std::uint32_t> pixels, std::string* error) {
  if (bytes_per_pixel(format_) != 4) return fail(error, "image is not a 32-bit format");
  const std::size_t count = static_cast<std::size_t>(width_) * height_;
  if (pixels.size() < count) return fail(error, "readback destination is too small");
  auto staging = device_->staging(count * 4U, error);
  if (staging == nullptr) return false;
  Commands commands = device_->begin(error);
  if (!commands) return false;
  const vk::ImageLayout previous = layout_ == vk::ImageLayout::eUndefined || layout_ == vk::ImageLayout::eGeneral
                                     ? vk::ImageLayout::eShaderReadOnlyOptimal : layout_;
  transition(commands.get(), vk::ImageLayout::eTransferSrcOptimal);
  const vk::BufferImageCopy region{
      .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
      .imageExtent = {width_, height_, 1},
  };
  commands.get().copyImageToBuffer(image_, vk::ImageLayout::eTransferSrcOptimal, staging->buffer, 1, &region);
  if (external_) release(commands.get());
  else transition(commands.get(), previous);
  const vk::BufferMemoryBarrier2 host{
      .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
      .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
      .dstStageMask = vk::PipelineStageFlagBits2::eHost,
      .dstAccessMask = vk::AccessFlagBits2::eHostRead,
      .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
      .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
      .buffer = staging->buffer,
      .size = vk::WholeSize,
  };
  const vk::DependencyInfo dependency{
      .bufferMemoryBarrierCount = 1,
      .pBufferMemoryBarriers = &host,
  };
  commands.get().pipelineBarrier2(&dependency);
  commands.keep(staging);
  commands.keep(shared_from_this());
  if (!device_->submit(commands, nullptr, true, error)) return false;
  std::memcpy(pixels.data(), staging->mapping, count * 4U);
  return true;
}

int Image::export_sync_file(bool write) const {
  int merged = -1;
  for (const int fd : dmabuf_fds_) {
    dma_buf_export_sync_file request{.flags = static_cast<__u32>(write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ), .fd = -1};
    if (ioctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) != 0) {
      warn_sync_file_once("sync_file export");
      if (merged >= 0) (void)close(merged);
      return -1;
    }
    if (merged < 0) {
      merged = request.fd;
      continue;
    }
    sync_merge_data merge{};
    std::strncpy(merge.name, "zwwm", sizeof(merge.name) - 1);
    merge.fd2 = request.fd;
    const int result = ioctl(merged, SYNC_IOC_MERGE, &merge);
    (void)close(request.fd);
    (void)close(merged);
    if (result != 0) return -1;
    merged = merge.fence;
  }
  return merged;
}

bool Image::import_sync_file(int fd, bool write) const {
  if (fd < 0 || dmabuf_fds_.empty()) return false;
  bool imported = true;
  for (const int dmabuf : dmabuf_fds_) {
    dma_buf_import_sync_file request{.flags = static_cast<__u32>(write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ), .fd = fd};
    if (ioctl(dmabuf, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request) != 0) {
      warn_sync_file_once("sync_file import");
      imported = false;
    }
  }
  return imported;
}

}  // namespace zwwm::vlk
