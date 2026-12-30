The renderer is two libraries. `zwwm-renderer` decides what to draw, and `zwwm-vlk` handles Vulkan and buffer sharing.

## Sync

zwwm supports both ways of waiting for the GPU:

- **Implicit sync.** Fences are attached to DMA-BUFs, so clients, the renderer and KMS wait for each other in the kernel.
- **Explicit sync.** `linux-drm-syncobj-v1` is offered whenever the kernel supports timeline sync objects. NVIDIA needs it to avoid flicker.

## Colour

Outputs are composed at 8 or 10 bits. On an HDR output the scene is encoded as BT.2020 with the PQ curve, and SDR content is placed at the `sdr-white` level. See [HDR](../../CONFIG.md#hdr) for the settings, and [colour management](colour.md) for how apps describe their content.

## Capture

Screen sharing renders straight into PipeWire's DMA-BUF on the GPU that owns the output. The formats offered depend on the source:

| Format | Content |
|---|---|
| `RGBA_F16` | Linear light, for deep and HDR sources |
| `xBGR_210LE` | 10-bit. PQ BT.2020 on HDR outputs |
| `BGRx` | 8-bit. Tone-mapped to SDR on HDR outputs |

Apps that can't take DMA-BUFs get shared memory instead.
