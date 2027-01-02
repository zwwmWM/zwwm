zwwm is split into libraries that can be built on their own. The compositor ties them together in one process with one event loop.

## Parts

| Directory | Role |
|---|---|
| `zwwm/` | The compositor: protocols, window state, layouts, input, backends and Xwayland |
| `zwayland/` | Wayland server and client runtime |
| `zwayland-scanner/` | Generates C++ from protocol files |
| `zwwm-protocols/` | Protocol sources, both upstream and zwwm's own |
| `zwwm-renderer/` | Windows, popups and layers as textures, and Vulkan drawing |
| `zwwm-vlk/` | Vulkan device, images and DMA-BUF import |
| `zw-lang/` | Config parser and validator |
| `zwwmctl/` | Command-line control |
| `zterm/` | Terminal |
| `zwwm-session/` | Starts zwwm with its environment, D-Bus and systemd session |
| `zwwm-notify/` | Shows configuration errors, a separate process that runs while there is one |
| `zwwm-ui/` | Widgets shared by the portal, `zwwm-notify` and screenshot tool, built on vw |
| `xdg-desktop-portal-zwwm/` | Desktop portal backend, a separate process |
| `zwwm-screenshot/` | Screenshot tool |

## Start-up order

1. Load the config. If it's broken, continue with built-in defaults.
2. Create the Wayland display and register the protocols.
3. Watch the config file for changes.
4. Load plugins and pass them their settings.
5. Start the nested backend if a parent compositor accepts the connection, otherwise the direct one.
6. Start the portal helper and give it a private connection.
7. Present the first frame, then run the `exec-sh-on-startup` commands.

## Backends

Both backends draw with the same renderer.

- **Direct** opens the seat through libseat, reads input with libinput and drives monitors with atomic KMS. Each graphics card has its own Vulkan device, and all cards share the compositor state.
- **Nested** is a client of another Wayland compositor and shows one output in a window.

## A frame, from app to screen

1. A client commits a buffer, either shared memory or a DMA-BUF. DMA-BUFs are imported into Vulkan without a copy.
2. The compositor updates the window state and reports what was damaged.
3. If one opaque fullscreen buffer already matches the output, the direct backend hands it to the display hardware and skips drawing.
4. Otherwise the scene is turned into draw calls for the damaged area and drawn into a GBM scanout buffer.
5. The commit goes to KMS with a fence, so the kernel waits for the GPU and the CPU doesn't.
6. After the page flip, clients get their frame callbacks and buffers are released.

The cursor uses its own hardware plane where possible, so moving it doesn't redraw the frame.

## Layouts

A layout takes a list of window IDs and a work area and returns a rectangle for each window. Master-stack and focus-fibonacci are plain functions of that kind. Endless canvas keeps a world position for each window and a camera for each output and tag. An external client can take over placement through [`zwwm-layout-manager-v1`](../../zwwm-protocols/README.md#layout).

## Trust between processes

- The portal helper is started by zwwm and identified by an inherited socket. Its capture rights end when the process or connection goes away.
- Capturing a single window needs a token. zwwm writes it to a file only you can read and exports the path as `ZWWM_CAPTURE_TOKEN`.
- `zwlr_screencopy_manager_v1` stays open to all clients, so tools like `grim` work.
- Shaders and plugins are trusted code. A shader can hang the GPU, and a plugin runs inside the compositor.
