#include "zwwm-vlk/device.hpp"

#include <libdrm/drm_fourcc.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace zwwm::vlk {
namespace {

struct FormatEntry {
  std::uint32_t drm;
  vk::Format format;
  bool alpha;
};

// X variants sample alpha as one through the view swizzle.
constexpr std::array<FormatEntry, 14> kFormats{{
    {DRM_FORMAT_ARGB8888, vk::Format::eB8G8R8A8Unorm, true},
    {DRM_FORMAT_XRGB8888, vk::Format::eB8G8R8A8Unorm, false},
    {DRM_FORMAT_ABGR8888, vk::Format::eR8G8B8A8Unorm, true},
    {DRM_FORMAT_XBGR8888, vk::Format::eR8G8B8A8Unorm, false},
    {DRM_FORMAT_ARGB2101010, vk::Format::eA2R10G10B10UnormPack32, true},
    {DRM_FORMAT_XRGB2101010, vk::Format::eA2R10G10B10UnormPack32, false},
    {DRM_FORMAT_ABGR2101010, vk::Format::eA2B10G10R10UnormPack32, true},
    {DRM_FORMAT_XBGR2101010, vk::Format::eA2B10G10R10UnormPack32, false},
    {DRM_FORMAT_ABGR16161616F, vk::Format::eR16G16B16A16Sfloat, true},
    {DRM_FORMAT_XBGR16161616F, vk::Format::eR16G16B16A16Sfloat, false},
    {DRM_FORMAT_ABGR16161616, vk::Format::eR16G16B16A16Unorm, true},
    {DRM_FORMAT_XBGR16161616, vk::Format::eR16G16B16A16Unorm, false},
    {DRM_FORMAT_RGB565, vk::Format::eR5G6B5UnormPack16, false},
    {DRM_FORMAT_BGR565, vk::Format::eB5G6R5UnormPack16, false},
}};

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

std::string result_text(const char* operation, vk::Result result) {
  return std::string(operation) + " failed (VkResult " + std::to_string(static_cast<int>(result)) + ")";
}

bool has_extension(const std::vector<vk::ExtensionProperties>& extensions, const char* name) {
  return std::any_of(extensions.begin(), extensions.end(), [name](const vk::ExtensionProperties& extension) {
    return std::strcmp(extension.extensionName.data(), name) == 0;
  });
}

bool env_enabled(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && *value != '\0' && std::strcmp(value, "0") != 0;
}

VKAPI_ATTR vk::Bool32 VKAPI_CALL debug_message(vk::DebugUtilsMessageSeverityFlagBitsEXT severity,
                                               vk::DebugUtilsMessageTypeFlagsEXT,
                                               const vk::DebugUtilsMessengerCallbackDataEXT* data, void*) {
  // Compositor vertex stages write every varying; shaders may read a subset.
  if (data != nullptr && data->pMessage != nullptr && std::strstr(data->pMessage, "but there is no corresponding Input") != nullptr)
    return vk::False;
  const char* level = severity >= vk::DebugUtilsMessageSeverityFlagBitsEXT::eError ? "error" : "warning";
  std::fprintf(stderr, "zwwm: vulkan %s: %s\n", level, data != nullptr ? data->pMessage : "");
  return vk::False;
}

int device_rank(vk::PhysicalDeviceType type) {
  switch (type) {
    case vk::PhysicalDeviceType::eDiscreteGpu: return 4;
    case vk::PhysicalDeviceType::eIntegratedGpu: return 3;
    case vk::PhysicalDeviceType::eVirtualGpu: return 2;
    case vk::PhysicalDeviceType::eCpu: return 1;
    default: return 0;
  }
}

}  // namespace

const DmabufModifier* DmabufFormat::find(std::uint64_t modifier) const {
  const auto found = std::find_if(modifiers.begin(), modifiers.end(),
                                  [modifier](const DmabufModifier& item) { return item.modifier == modifier; });
  return found == modifiers.end() ? nullptr : &*found;
}

Commands::Commands(Commands&& other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      buffer_(std::exchange(other.buffer_, nullptr)),
      keep_(std::move(other.keep_)),
      waits_(std::move(other.waits_)) {}

Commands& Commands::operator=(Commands&& other) noexcept {
  if (this != &other) {
    abandon();
    device_ = std::exchange(other.device_, nullptr);
    buffer_ = std::exchange(other.buffer_, nullptr);
    keep_ = std::move(other.keep_);
    waits_ = std::move(other.waits_);
  }
  return *this;
}

Commands::~Commands() { abandon(); }

void Commands::abandon() {
  if (device_ == nullptr) return;
  if (buffer_ != nullptr) device_->device_.freeCommandBuffers(device_->pool_, 1, &buffer_);
  for (const auto& [semaphore, _] : waits_) device_->device_.destroySemaphore(semaphore, nullptr);
  buffer_ = nullptr;
  waits_.clear();
  keep_.clear();
  device_ = nullptr;
}

void Commands::keep(std::shared_ptr<const void> resource) {
  if (resource != nullptr) keep_.push_back(std::move(resource));
}

bool Commands::wait_sync_file(int fd, vk::PipelineStageFlags2 stages) {
  if (fd < 0) return true;
  if (device_ == nullptr || !device_->sync_file_import_) {
    (void)close(fd);
    return false;
  }
  const vk::SemaphoreCreateInfo create{};
  vk::Semaphore semaphore = nullptr;
  if (device_->device_.createSemaphore(&create, nullptr, &semaphore) != vk::Result::eSuccess) {
    (void)close(fd);
    return false;
  }
  const vk::ImportSemaphoreFdInfoKHR import{
      .semaphore = semaphore,
      .flags = vk::SemaphoreImportFlagBits::eTemporary,
      .handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd,
      .fd = fd,
  };
  // A successful import transfers fd ownership to the driver.
  if (device_->device_.importSemaphoreFdKHR(&import, device_->extensions_) != vk::Result::eSuccess) {
    (void)close(fd);
    device_->device_.destroySemaphore(semaphore, nullptr);
    return false;
  }
  waits_.emplace_back(semaphore, stages);
  return true;
}

std::shared_ptr<Device> Device::create(const DeviceOptions& options, std::string* error) {
  std::shared_ptr<Device> device(new Device());
  if (!device->initialize(options, error)) return nullptr;
  return device;
}

Device::~Device() {
  if (device_ != nullptr) {
    (void)device_.waitIdle();
    for (auto& pending : pending_) retire(pending);
    pending_.clear();
    for (auto* buffer : free_staging_) destroy_staging(buffer);
    free_staging_.clear();
    for (auto fence : free_fences_) device_.destroyFence(fence, nullptr);
    if (pool_ != nullptr) device_.destroyCommandPool(pool_, nullptr);
    device_.destroy(nullptr);
  }
  if (messenger_ != nullptr) instance_.destroyDebugUtilsMessengerEXT(messenger_, nullptr, extensions_);
  if (instance_ != nullptr) instance_.destroy(nullptr);
}

bool Device::initialize(const DeviceOptions& options, std::string* error) {
  std::uint32_t loader_version = vk::ApiVersion10;
  if (vk::enumerateInstanceVersion(&loader_version) != vk::Result::eSuccess || loader_version < vk::ApiVersion13)
    return fail(error, "the Vulkan loader does not support Vulkan 1.3");

  std::uint32_t layer_count = 0;
  (void)vk::enumerateInstanceLayerProperties(&layer_count, nullptr);
  std::vector<vk::LayerProperties> layers(layer_count);
  (void)vk::enumerateInstanceLayerProperties(&layer_count, layers.data());
  std::uint32_t instance_extension_count = 0;
  (void)vk::enumerateInstanceExtensionProperties(nullptr, &instance_extension_count, nullptr);
  std::vector<vk::ExtensionProperties> instance_extensions(instance_extension_count);
  (void)vk::enumerateInstanceExtensionProperties(nullptr, &instance_extension_count, instance_extensions.data());

  constexpr const char* kValidation = "VK_LAYER_KHRONOS_validation";
  std::vector<const char*> enabled_layers, enabled_instance_extensions;
  const bool debug = env_enabled("ZWWM_VULKAN_VALIDATION");
  if (debug) {
    if (std::any_of(layers.begin(), layers.end(), [&](const vk::LayerProperties& layer) {
          return std::strcmp(layer.layerName.data(), kValidation) == 0;
        }))
      enabled_layers.push_back(kValidation);
    else
      std::fputs("zwwm: ZWWM_VULKAN_VALIDATION is set but the validation layer is not installed\n", stderr);
    if (has_extension(instance_extensions, vk::EXTDebugUtilsExtensionName))
      enabled_instance_extensions.push_back(vk::EXTDebugUtilsExtensionName);
  }

  const vk::ApplicationInfo application{
      .pApplicationName = "zwwm",
      .applicationVersion = 1,
      .pEngineName = "zwwm-vlk",
      .engineVersion = 1,
      .apiVersion = vk::ApiVersion13,
  };
  const vk::InstanceCreateInfo instance_info{
      .pApplicationInfo = &application,
      .enabledLayerCount = static_cast<std::uint32_t>(enabled_layers.size()),
      .ppEnabledLayerNames = enabled_layers.data(),
      .enabledExtensionCount = static_cast<std::uint32_t>(enabled_instance_extensions.size()),
      .ppEnabledExtensionNames = enabled_instance_extensions.data(),
  };
  if (const vk::Result result = vk::createInstance(&instance_info, nullptr, &instance_); result != vk::Result::eSuccess)
    return fail(error, result_text("vkCreateInstance", result));
  extensions_.init(instance_, vkGetInstanceProcAddr);
  if (!enabled_instance_extensions.empty()) {
    const vk::DebugUtilsMessengerCreateInfoEXT messenger{
        .messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
                           vk::DebugUtilsMessageSeverityFlagBitsEXT::eError,
        .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance,
        .pfnUserCallback = debug_message,
    };
    if (extensions_.vkCreateDebugUtilsMessengerEXT != nullptr)
      (void)instance_.createDebugUtilsMessengerEXT(&messenger, nullptr, &messenger_, extensions_);
  }

  std::uint32_t physical_count = 0;
  (void)instance_.enumeratePhysicalDevices(&physical_count, nullptr);
  std::vector<vk::PhysicalDevice> physicals(physical_count);
  (void)instance_.enumeratePhysicalDevices(&physical_count, physicals.data());
  if (physicals.empty()) return fail(error, "no Vulkan physical devices are available");

  const char* requested_name = std::getenv("ZWWM_VULKAN_DEVICE");
  int best_score = -1;
  std::vector<vk::ExtensionProperties> best_extensions;
  std::string rejection = "no Vulkan 1.3 device with dynamic rendering and synchronization2";
  for (const auto candidate : physicals) {
    vk::PhysicalDeviceDrmPropertiesEXT drm{};
    vk::PhysicalDeviceProperties2 properties{};
    std::uint32_t extension_count = 0;
    (void)candidate.enumerateDeviceExtensionProperties(nullptr, &extension_count, nullptr);
    std::vector<vk::ExtensionProperties> extensions(extension_count);
    (void)candidate.enumerateDeviceExtensionProperties(nullptr, &extension_count, extensions.data());
    const bool has_drm = has_extension(extensions, vk::EXTPhysicalDeviceDrmExtensionName);
    if (has_drm) properties.pNext = &drm;
    candidate.getProperties2(&properties);
    if (properties.properties.apiVersion < vk::ApiVersion13) continue;

    vk::PhysicalDeviceVulkan13Features features13{};
    vk::PhysicalDeviceVulkan12Features features12{.pNext = &features13};
    vk::PhysicalDeviceFeatures2 features{.pNext = &features12};
    candidate.getFeatures2(&features);
    if (features13.dynamicRendering != vk::True || features13.synchronization2 != vk::True ||
        features13.shaderDemoteToHelperInvocation != vk::True) continue;
    if (features12.runtimeDescriptorArray != vk::True || features12.descriptorBindingPartiallyBound != vk::True ||
        features12.descriptorBindingVariableDescriptorCount != vk::True ||
        features.features.shaderSampledImageArrayDynamicIndexing != vk::True) {
      rejection = "no Vulkan device supports runtime sampled-image descriptor arrays";
      continue;
    }

    const bool dmabuf = has_extension(extensions, vk::KHRExternalMemoryFdExtensionName) &&
                        has_extension(extensions, vk::EXTExternalMemoryDmaBufExtensionName) &&
                        has_extension(extensions, vk::EXTImageDrmFormatModifierExtensionName);
    if (options.require_dmabuf && !dmabuf) {
      rejection = "no Vulkan device supports DMA-BUF import with DRM format modifiers";
      continue;
    }
    if (options.drm_device) {
      const auto major_number = static_cast<std::int64_t>(major(*options.drm_device));
      const auto minor_number = static_cast<std::int64_t>(minor(*options.drm_device));
      const bool matches = has_drm &&
          ((drm.hasPrimary && drm.primaryMajor == major_number && drm.primaryMinor == minor_number) ||
           (drm.hasRender && drm.renderMajor == major_number && drm.renderMinor == minor_number));
      if (!matches) {
        rejection = "no Vulkan device drives the requested DRM node";
        continue;
      }
    }
    int score = device_rank(properties.properties.deviceType) * 10;
    if (requested_name != nullptr && *requested_name != '\0' &&
        std::string_view(properties.properties.deviceName.data()).find(requested_name) != std::string_view::npos)
      score += 100;
    if (dmabuf) score += 5;
    // Equal candidates keep the first enumerated driver (duplicate ICDs).
    if (score <= best_score) continue;
    best_score = score;
    physical_ = candidate;
    best_extensions = std::move(extensions);
    name_ = properties.properties.deviceName.data();
    limits_ = properties.properties.limits;
    render_node_.reset();
    if (has_drm && drm.hasRender)
      render_node_ = makedev(static_cast<unsigned>(drm.renderMajor), static_cast<unsigned>(drm.renderMinor));
    else if (has_drm && drm.hasPrimary)
      render_node_ = makedev(static_cast<unsigned>(drm.primaryMajor), static_cast<unsigned>(drm.primaryMinor));
  }
  if (physical_ == nullptr) return fail(error, rejection);
  physical_.getMemoryProperties(&memory_);

  std::uint32_t family_count = 0;
  physical_.getQueueFamilyProperties(&family_count, nullptr);
  std::vector<vk::QueueFamilyProperties> families(family_count);
  physical_.getQueueFamilyProperties(&family_count, families.data());
  const auto graphics = std::find_if(families.begin(), families.end(), [](const vk::QueueFamilyProperties& family) {
    return static_cast<bool>(family.queueFlags & vk::QueueFlagBits::eGraphics);
  });
  if (graphics == families.end()) return fail(error, "the Vulkan device has no graphics queue");
  queue_family_ = static_cast<std::uint32_t>(graphics - families.begin());

  std::vector<const char*> device_extensions;
  const auto enable = [&](const char* name) {
    if (!has_extension(best_extensions, name)) return false;
    device_extensions.push_back(name);
    return true;
  };
  const bool memory_fd = enable(vk::KHRExternalMemoryFdExtensionName);
  const bool dma_buf = enable(vk::EXTExternalMemoryDmaBufExtensionName);
  const bool modifiers = enable(vk::EXTImageDrmFormatModifierExtensionName);
  if (enable(vk::EXTQueueFamilyForeignExtensionName)) foreign_queue_family_ = vk::QueueFamilyForeignEXT;
  const bool semaphore_fd = enable(vk::KHRExternalSemaphoreFdExtensionName);
  dmabuf_import_ = memory_fd && dma_buf && modifiers;

  constexpr float priority = 1.0F;
  const vk::DeviceQueueCreateInfo queue_info{
      .queueFamilyIndex = queue_family_,
      .queueCount = 1,
      .pQueuePriorities = &priority,
  };
  vk::PhysicalDeviceVulkan13Features enabled13{
      // SPIR-V 1.6 lowers GLSL discard to OpDemoteToHelperInvocation.
      .shaderDemoteToHelperInvocation = vk::True,
      .synchronization2 = vk::True,
      .dynamicRendering = vk::True,
  };
  vk::PhysicalDeviceVulkan12Features enabled12{
      .pNext = &enabled13,
      .descriptorBindingPartiallyBound = vk::True,
      .descriptorBindingVariableDescriptorCount = vk::True,
      .runtimeDescriptorArray = vk::True,
  };
  const vk::PhysicalDeviceFeatures2 enabled{
      .pNext = &enabled12,
      .features = {.shaderSampledImageArrayDynamicIndexing = vk::True},
  };
  const vk::DeviceCreateInfo device_info{
      .pNext = &enabled,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queue_info,
      .enabledExtensionCount = static_cast<std::uint32_t>(device_extensions.size()),
      .ppEnabledExtensionNames = device_extensions.data(),
  };
  if (const vk::Result result = physical_.createDevice(&device_info, nullptr, &device_); result != vk::Result::eSuccess)
    return fail(error, result_text("vkCreateDevice", result));
  device_.getQueue(queue_family_, 0, &queue_);

  extensions_.init(device_);
  if (semaphore_fd) {
    const vk::PhysicalDeviceExternalSemaphoreInfo semaphore_info{
        .handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd,
    };
    vk::ExternalSemaphoreProperties semaphore_properties{};
    physical_.getExternalSemaphoreProperties(&semaphore_info, &semaphore_properties);
    const auto features = semaphore_properties.externalSemaphoreFeatures;
    sync_file_import_ = extensions_.vkImportSemaphoreFdKHR != nullptr &&
                        (features & vk::ExternalSemaphoreFeatureFlagBits::eImportable);
    sync_file_export_ = extensions_.vkGetSemaphoreFdKHR != nullptr &&
                        (features & vk::ExternalSemaphoreFeatureFlagBits::eExportable);
  }
  if (dmabuf_import_ && extensions_.vkGetMemoryFdPropertiesKHR == nullptr) dmabuf_import_ = false;

  const vk::CommandPoolCreateInfo pool_info{
      .flags = vk::CommandPoolCreateFlagBits::eTransient | vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
      .queueFamilyIndex = queue_family_,
  };
  if (const vk::Result result = device_.createCommandPool(&pool_info, nullptr, &pool_); result != vk::Result::eSuccess)
    return fail(error, result_text("vkCreateCommandPool", result));
  if (dmabuf_import_) query_dmabuf_formats();
  return true;
}

void Device::query_dmabuf_formats() {
  for (const auto& entry : kFormats) {
    vk::DrmFormatModifierPropertiesListEXT list{};
    vk::FormatProperties2 properties{.pNext = &list};
    physical_.getFormatProperties2(entry.format, &properties);
    if (list.drmFormatModifierCount == 0) continue;
    std::vector<vk::DrmFormatModifierPropertiesEXT> modifiers(list.drmFormatModifierCount);
    list.pDrmFormatModifierProperties = modifiers.data();
    physical_.getFormatProperties2(entry.format, &properties);

    DmabufFormat format{.drm_format = entry.drm, .format = entry.format, .alpha = entry.alpha};
    for (const auto& item : modifiers) {
      const auto supported = [&](vk::ImageUsageFlags usage, vk::Extent2D* extent) {
        const vk::PhysicalDeviceImageDrmFormatModifierInfoEXT modifier_info{
            .drmFormatModifier = item.drmFormatModifier,
            .sharingMode = vk::SharingMode::eExclusive,
        };
        const vk::PhysicalDeviceExternalImageFormatInfo external_info{
            .pNext = &modifier_info,
            .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT,
        };
        const vk::PhysicalDeviceImageFormatInfo2 image_info{
            .pNext = &external_info,
            .format = entry.format,
            .type = vk::ImageType::e2D,
            .tiling = vk::ImageTiling::eDrmFormatModifierEXT,
            .usage = usage,
        };
        vk::ExternalImageFormatProperties external{};
        vk::ImageFormatProperties2 image{.pNext = &external};
        if (physical_.getImageFormatProperties2(&image_info, &image) != vk::Result::eSuccess) return false;
        if (!(external.externalMemoryProperties.externalMemoryFeatures &
              vk::ExternalMemoryFeatureFlagBits::eImportable)) return false;
        const auto& limit = image.imageFormatProperties.maxExtent;
        *extent = vk::Extent2D{limit.width, limit.height};
        return true;
      };
      DmabufModifier modifier{.modifier = item.drmFormatModifier, .planes = item.drmFormatModifierPlaneCount};
      const auto features = item.drmFormatModifierTilingFeatures;
      modifier.disjoint = static_cast<bool>(features & vk::FormatFeatureFlagBits::eDisjoint);
      if (features & vk::FormatFeatureFlagBits::eSampledImage)
        modifier.sampled = supported(vk::ImageUsageFlagBits::eSampled, &modifier.sampled_extent);
      if (features & vk::FormatFeatureFlagBits::eColorAttachment)
        modifier.render = supported(vk::ImageUsageFlagBits::eColorAttachment, &modifier.render_extent);
      if (modifier.sampled || modifier.render) format.modifiers.push_back(modifier);
    }
    if (!format.modifiers.empty()) dmabuf_formats_.push_back(std::move(format));
  }
}

const DmabufFormat* Device::dmabuf_format(std::uint32_t drm_format) const {
  const auto found = std::find_if(dmabuf_formats_.begin(), dmabuf_formats_.end(),
                                  [drm_format](const DmabufFormat& format) { return format.drm_format == drm_format; });
  return found == dmabuf_formats_.end() ? nullptr : &*found;
}

std::vector<std::pair<std::uint32_t, std::uint64_t>> Device::sampled_dmabuf_formats() const {
  std::vector<std::pair<std::uint32_t, std::uint64_t>> result;
  for (const auto& format : dmabuf_formats_)
    for (const auto& modifier : format.modifiers)
      if (modifier.sampled) result.emplace_back(format.drm_format, modifier.modifier);
  return result;
}

std::vector<std::uint64_t> Device::render_modifiers(std::uint32_t drm_format) const {
  std::vector<std::uint64_t> result;
  if (const auto* format = dmabuf_format(drm_format))
    for (const auto& modifier : format->modifiers)
      if (modifier.render) result.push_back(modifier.modifier);
  return result;
}

std::optional<std::uint32_t> Device::memory_type(std::uint32_t allowed, vk::MemoryPropertyFlags required,
                                                 vk::MemoryPropertyFlags preferred) const {
  std::optional<std::uint32_t> fallback;
  for (std::uint32_t index = 0; index < memory_.memoryTypeCount; ++index) {
    if ((allowed & (1U << index)) == 0) continue;
    const auto flags = memory_.memoryTypes[index].propertyFlags;
    if ((flags & required) != required) continue;
    if ((flags & preferred) == preferred) return index;
    if (!fallback) fallback = index;
  }
  return fallback;
}

vk::Fence Device::acquire_fence() {
  if (!free_fences_.empty()) {
    const vk::Fence fence = free_fences_.back();
    free_fences_.pop_back();
    if (device_.resetFences(1, &fence) == vk::Result::eSuccess) return fence;
    device_.destroyFence(fence, nullptr);
  }
  const vk::FenceCreateInfo info{};
  vk::Fence fence = nullptr;
  if (device_.createFence(&info, nullptr, &fence) != vk::Result::eSuccess) return nullptr;
  return fence;
}

void Device::retire(Pending& pending) {
  if (pending.buffer != nullptr) device_.freeCommandBuffers(pool_, 1, &pending.buffer);
  for (const auto semaphore : pending.semaphores) device_.destroySemaphore(semaphore, nullptr);
  if (pending.fence != nullptr) free_fences_.push_back(pending.fence);
  pending.buffer = nullptr;
  pending.fence = nullptr;
  pending.semaphores.clear();
  auto keep = std::move(pending.keep);
  keep.clear();
}

void Device::collect() {
  // Retired keep-alives may hold the last external references to this device.
  const auto self = weak_from_this().lock();
  std::vector<Pending> finished;
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (device_.getFenceStatus(it->fence) == vk::Result::eSuccess) {
      finished.push_back(std::move(*it));
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto& pending : finished) retire(pending);
}

void Device::wait_idle() {
  (void)queue_.waitIdle();
  collect();
}

Commands Device::begin(std::string* error) {
  collect();
  Commands commands;
  const vk::CommandBufferAllocateInfo allocate{
      .commandPool = pool_,
      .level = vk::CommandBufferLevel::ePrimary,
      .commandBufferCount = 1,
  };
  if (const vk::Result result = device_.allocateCommandBuffers(&allocate, &commands.buffer_); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkAllocateCommandBuffers", result));
    commands.buffer_ = nullptr;
    return commands;
  }
  commands.device_ = this;
  const vk::CommandBufferBeginInfo begin{
      .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
  };
  if (const vk::Result result = commands.buffer_.begin(&begin); result != vk::Result::eSuccess) {
    (void)fail(error, result_text("vkBeginCommandBuffer", result));
    commands.abandon();
  }
  return commands;
}

bool Device::submit(Commands& commands, int* sync_file, bool wait, std::string* error) {
  if (sync_file != nullptr) *sync_file = -1;
  if (!commands || commands.device_ != this) return fail(error, "invalid Vulkan command buffer");
  if (const vk::Result result = commands.buffer_.end(); result != vk::Result::eSuccess) {
    commands.abandon();
    return fail(error, result_text("vkEndCommandBuffer", result));
  }
  Pending pending;
  pending.fence = acquire_fence();
  if (pending.fence == nullptr) {
    commands.abandon();
    return fail(error, "could not allocate a Vulkan fence");
  }
  vk::Semaphore signal = nullptr;
  if (sync_file != nullptr && sync_file_export_) {
    const vk::ExportSemaphoreCreateInfo export_info{
        .handleTypes = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd,
    };
    const vk::SemaphoreCreateInfo semaphore_info{.pNext = &export_info};
    if (device_.createSemaphore(&semaphore_info, nullptr, &signal) != vk::Result::eSuccess) signal = nullptr;
  }

  std::vector<vk::SemaphoreSubmitInfo> waits;
  waits.reserve(commands.waits_.size());
  for (const auto& [semaphore, stages] : commands.waits_) {
    waits.push_back({.semaphore = semaphore, .stageMask = stages});
    pending.semaphores.push_back(semaphore);
  }
  commands.waits_.clear();
  const vk::CommandBufferSubmitInfo buffer_info{
      .commandBuffer = commands.buffer_,
  };
  const vk::SemaphoreSubmitInfo signal_info{
      .semaphore = signal,
      .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
  };
  const vk::SubmitInfo2 submit{
      .waitSemaphoreInfoCount = static_cast<std::uint32_t>(waits.size()),
      .pWaitSemaphoreInfos = waits.data(),
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &buffer_info,
      .signalSemaphoreInfoCount = signal == nullptr ? 0U : 1U,
      .pSignalSemaphoreInfos = &signal_info,
  };
  pending.buffer = std::exchange(commands.buffer_, nullptr);
  pending.keep = std::move(commands.keep_);
  commands.device_ = nullptr;
  if (signal != nullptr) pending.semaphores.push_back(signal);
  if (const vk::Result result = queue_.submit2(1, &submit, pending.fence); result != vk::Result::eSuccess) {
    retire(pending);
    return fail(error, result_text("vkQueueSubmit2", result));
  }
  if (signal != nullptr) {
    const vk::SemaphoreGetFdInfoKHR get{
        .semaphore = signal,
        .handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd,
    };
    int fd = -1;
    if (device_.getSemaphoreFdKHR(&get, &fd, extensions_) == vk::Result::eSuccess) *sync_file = fd;
  }
  const vk::Fence fence = pending.fence;
  pending_.push_back(std::move(pending));
  if (wait || (sync_file != nullptr && *sync_file < 0)) {
    if (const vk::Result result = device_.waitForFences(1, &fence, vk::True, UINT64_MAX); result != vk::Result::eSuccess)
      return fail(error, result_text("vkWaitForFences", result));
    collect();
  }
  return true;
}

std::shared_ptr<StagingBuffer> Device::staging(vk::DeviceSize size, std::string* error) {
  StagingBuffer* buffer = nullptr;
  {
    std::lock_guard lock(staging_mutex_);
    auto best = free_staging_.end();
    for (auto it = free_staging_.begin(); it != free_staging_.end(); ++it)
      if ((*it)->size >= size && (*it)->size <= size * 4 + 65536 &&
          (best == free_staging_.end() || (*it)->size < (*best)->size)) best = it;
    if (best != free_staging_.end()) {
      buffer = *best;
      free_staging_.erase(best);
    }
  }
  if (buffer == nullptr) {
    auto created = std::make_unique<StagingBuffer>();
    created->size = std::max<vk::DeviceSize>(size, 4096);
    const vk::BufferCreateInfo info{
        .size = created->size,
        .usage = vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
                 vk::BufferUsageFlagBits::eVertexBuffer,
        .sharingMode = vk::SharingMode::eExclusive,
    };
    if (device_.createBuffer(&info, nullptr, &created->buffer) != vk::Result::eSuccess) {
      (void)fail(error, "could not create a Vulkan staging buffer");
      return nullptr;
    }
    vk::MemoryRequirements requirements{};
    device_.getBufferMemoryRequirements(created->buffer, &requirements);
    const auto type = memory_type(requirements.memoryTypeBits,
                                  vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
                                  vk::MemoryPropertyFlagBits::eHostCached);
    const vk::MemoryAllocateInfo allocate{
        .allocationSize = requirements.size,
        .memoryTypeIndex = type.value_or(0),
    };
    if (!type || device_.allocateMemory(&allocate, nullptr, &created->memory) != vk::Result::eSuccess ||
        device_.bindBufferMemory(created->buffer, created->memory, 0) != vk::Result::eSuccess ||
        device_.mapMemory(created->memory, 0, vk::WholeSize, {}, &created->mapping) != vk::Result::eSuccess) {
      destroy_staging(created.release());
      (void)fail(error, "could not allocate host-visible Vulkan staging memory");
      return nullptr;
    }
    buffer = created.release();
  }
  // Submissions never outlive the device that retires them.
  return std::shared_ptr<StagingBuffer>(buffer, [this](StagingBuffer* released) {
    std::lock_guard lock(staging_mutex_);
    if (free_staging_.size() < 8) free_staging_.push_back(released);
    else destroy_staging(released);
  });
}

void Device::destroy_staging(StagingBuffer* buffer) {
  if (buffer == nullptr) return;
  if (buffer->mapping != nullptr) device_.unmapMemory(buffer->memory);
  if (buffer->buffer != nullptr) device_.destroyBuffer(buffer->buffer, nullptr);
  if (buffer->memory != nullptr) device_.freeMemory(buffer->memory, nullptr);
  delete buffer;
}

}  // namespace zwwm::vlk
