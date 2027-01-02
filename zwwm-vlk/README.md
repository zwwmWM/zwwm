# zwwm-vlk

Vulkan layer shared by the renderer and backends.

- `Device`: instance/device selection (matched to the DRM node), submission,
  staging, DMA-BUF format table
- `Image`: owned and imported DMA-BUF images, uploads, readback, sync_file
  import/export
- `Window`: nested-session presentation through wl_shm
- `DmabufAttributes`: Vulkan-free DMA-BUF description for the protocol layer

Needs Vulkan headers 1.4.309 or newer, and a Vulkan 1.3 driver with dynamic
rendering and synchronization2. DMA-BUF import also needs
`VK_EXT_external_memory_dma_buf` and `VK_EXT_image_drm_format_modifier`.

Written with `vulkan.hpp`. Include it through `zwwm-vlk/vulkan.hpp`, which sets
the options every file has to share.
