# zwwm-renderer

Draws windows, popups and layers with Vulkan. Built on
[`zwwm-vlk`](../zwwm-vlk/README.md), with no Wayland or compositor code.

- Windows as textures, composed from their surfaces only when needed
- shm and DMA-BUF textures, premultiplied alpha
- Antialiased rounded clipping, borders and shadows
- Dual-Kawase blur and glass
- HDR and 10-bit targets, colour conversion per surface
- Implicit sync with DMA-BUF producers and KMS

zwwm builds it as part of the compositor, and both of its backends draw through
these types.

## Types

| Type | What it is |
|---|---|
| `ZwwmSurface` | One client buffer: texture, position, crop, colour, popup or not |
| `ZwwmWindow` | A root surface with its subsurfaces and popups, state and style |
| `ZwwmLayer` | Bars, launchers, wallpapers and lock screens |
| `ZwwmOutput` | Scale, depth and HDR levels of the output being drawn |
| `ZwwmPlacement` | Where a window goes this frame |
| `VulkanRenderer` | Uploads, imports, shaders and drawing |

## Drawing a window

```cpp
#include <zwwm/renderer/window.hpp>

using namespace zwwm::renderer;

ZwwmWindow window{id};
window.style = {.corner_radius = 12, .border_width = 2};

// When a client commits
ZwwmSurface surface;
surface.id = id;
surface.texture = renderer.import_dmabuf(buffer);
surface.size = {800, 600};
window.set_surfaces({surface});

// On every frame
FramePlan frame;
window.draw(output, {.frame = {{0, 0}, {804, 604}}, .content = {{2, 2}, {800, 600}}}, frame);
renderer.render(frame, target);
```

Coordinates are logical pixels. Turning them into physical pixels, with the
output's scale and rotation, is up to the caller.

To animate or zoom, set `ZwwmPlacement::shown` to where the window appears now
and leave `frame` and `content` at their resting size.

## A window as a texture

`texture()` returns the whole window as one `ZwwmSurface`. With a single surface
that is the client's own buffer, without a copy. Otherwise the surfaces are
composed once and the result is kept until `set_surfaces()` changes something. If
a texture got new content in place, change the surface's `serial`.

`draw()` never composes: it draws every surface on its own. `contents()` gives the
client's pixels as a `FramePlan` at their own size, for captures. Popups are in
neither.

A texture belongs to the GPU that imported it. With several GPUs, create one
`ZwwmWindow` per GPU for the same client window; zwwm keeps a scene per output.

Callers with their own stacking order can add surfaces one by one with
`draw_surface()`, as zwwm does.

## Shaders

Shaders are Vulkan GLSL 4.50 built on `shaders/zwwm.glsl`: one std140
`ZwwmDraw` block per draw, a bindless `zwwm_textures[]` table, and an optional
per-shader config block (set 1) filled from `config.zw`.

## Building it alone

Needs Clang, CMake, glslang, libpng and an installed `zwwm-vlk`.

```sh
CXX=clang++ cmake -S zwwm-renderer -B build/zwwm-renderer -G Ninja
cmake --build build/zwwm-renderer
```

It installs headers and `zwwm-renderer.pc`. With Nix, use the
`zwwm-renderer` package. The API can still change between releases.
