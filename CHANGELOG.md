# Changelog

All notable changes to zwwm are documented here.

## Unreleased

### Compositor

- Drag and drop works between X11 and Wayland windows, in both directions.
- X11 windows render at the output's real pixels, so they stay sharp on scaled
  outputs. `xwayland = { zero-scaling = false }` restores stretching.
- Middle-click paste between Wayland apps through
  `zwp_primary_selection_device_manager_v1`, shared with X11 apps.
- X11 windows show the default cursor of the current theme, and
  `zwwmctl setcursor` passes the theme on to X11 and newly started apps.
- The pointer no longer jumps to one spot and sticks over an X11 window: pointer
  locks need keyboard focus, and each lock position hint applies once.
- Slow pointer motion keeps its sub-pixel part instead of being rounded away.
- Configuration errors are shown by `zwwm-notify`, a small vw program that
  follows blxshell's colours and font. They appear on every monitor and stay
  until the error is fixed; clicks pass through. Shader and plugin errors at
  startup are shown too. Builds without vw only log the error.
- `zwwm-session` is a C++ program and no longer needs bash. It stops
  `zwwm-session.target` after a SIGTERM or SIGHUP too, and keeps the default
  `XDG_DATA_DIRS` when none is set.

### Portal and tools

- The file chooser has fuzzy search through the folder and everything below it,
  and its filters go by file contents.
- Portal dialogs, `zwwm-screenshot` and `zwwm-notify` follow blxshell's colour
  presets (Neutral, AMOLED, Mono) and colour overrides, not only its generated
  scheme.

### zwwm-renderer

- Builds as a library of its own, with headers, a pkg-config file and a
  `zwwm-renderer` Nix package.
- New `ZwwmWindow` and `ZwwmLayer` types draw client surfaces and can give a whole
  window as one texture. Both backends draw with them instead of with a copy of the
  same code each.
- The unused `Scene` API is gone, and `scene.hpp` is now `geometry.hpp`.
- Uses the C++ Vulkan API (`vulkan.hpp`), as do `zwwm-vlk` and zterm. They need
  Vulkan headers 1.4.309 or newer and build without `-Wno-` flags.

### Nix

- `homeModules.default` configures zwwm and zterm from Home Manager and checks
  the zwwm config while building.
- `settings` take decimals, binding flags and lists of `rule` and `layer-rule`,
  and copy path values to the Nix store.

## 1.3.1 - 2026-12-22

### Compositor

- The overview animation no longer stalls: re-applying an unchanged cursor
  held back content flips while it ran.
- New `animations.overview` section with `curve` and `duration-ms`; without a
  curve the overview keeps its built-in easing.
- DMA-BUF images are acquired only after the client's fence wait.

### Packaging

- New Void Linux packages (x86_64, glibc): `zwwm`, `vw` and `vw-devel`. xbps
  installs from a repository, so in the directory holding the downloads run
  `xbps-rindex -a *.xbps`, then `sudo xbps-install -R . zwwm`.
- The NixOS module builds zwwm and zterm against the system's nixpkgs, so
  their glibc matches the system Mesa.
- Every package names binarylinuxx as its maintainer.

## 1.3.0 - 2026-12-18

### Highlights

- Zero-copy screencasting: zwwm renders each frame on the GPU straight into
  the PipeWire DMA-BUF, with no readback or CPU copy. Modifiers are
  negotiated, multi-plane buffers work, and buffers are allocated on the GPU
  that renders the capture, following a window to another GPU's output.
- 10-bit and HDR outputs stream at depth: `RGBA_F16` (linear light),
  `xBGR_210LE` (PQ BT.2020 on HDR outputs) and `BGRx` (tone-mapped on HDR
  outputs), each labelled with its transfer function and primaries; HDR
  toggles renegotiate the stream.
- HDR screenshots: 16-bit PNGs of HDR outputs keep PQ BT.2020 and carry a
  `cICP` chunk; the selection overlay, colour picker, BMP and PPM get a
  tone-mapped SDR image. wlr-screencopy clients get tone-mapped SDR instead of
  clipped highlights.
- HDR works with the wp colour-management protocol; HDR direct scanout through
  plane colour pipelines.
- NVIDIA support and more flexible output configuration.

### Protocols

- `zwwm-screencopy-view-unstable-v1` version 2: frames announce DMA-BUF
  formats, modifiers, the rendering device and HDR luminances, and accept
  linux-dmabuf buffers. `ext-zwwm-toplevels-unstable-v1` version 2 brings the
  same to window captures.
- wlr-screencopy v3 frames offer a DMA-BUF in the output's own format.
- New `zwwm-tearing-control-v1`.

### Portal

- Screencast never falls back to a CPU copy into DMA-BUFs: a frame zwwm cannot
  render into the buffer is dropped and the reason printed. Shared-memory
  formats (`BGRx`, `ARGB64`) stay for consumers without DMA-BUF support.
- New icons.

### Compositor

- New animation model.
- Fixed pointer constraints for Xwayland, window screenshots not reaching the
  clipboard, and zwwm losing track of its own GPU; multi-output fixes.

### Packaging

- Debian 13 is temporarily unsupported and has no package: its kernel
  headers, libdrm and PipeWire are too old for zwwm. It returns once Debian's
  stable release catches up.

## 1.2.0 - 2026-12-10

### Highlights

- xdg-desktop-portal-zwwm is rewritten on [vw](https://github.com/binarylinuxx/vw)
  and sd-bus; Qt is gone. Screenshot, PickColor, ScreenCast, Access and
  FileChooser dialogs are vw windows, including a new vw file browser.
- Portal dialogs and the selection overlay follow blxshell's generated Matugen
  colours, mode and font, live; the Settings portal reports its colour scheme
  and accent colour.
- New `zwwm-screenshot`: region, window, screen and colour picking on a frozen
  screen, saved to `~/Pictures/Screenshots` and copied through
  wlr-data-control. The colour picker shows a pixel loupe and hex label.
- 10-bit outputs are composed at 10 bits, and their captures keep them:
  screencopy offers `XBGR2101010` beside `XRGB8888`, and screenshots are
  16-bit PNGs.

### Portal and screenshots

- The selection frame is drawn by a GPU shader: rounded, translucent, glowing.
- Window captures retry while zwwm prepares the window, and fall back to the
  frozen screen.
- Images are encoded by zwwm itself (PNG, PPM, BMP); stb is gone, and with it
  JPEG and TGA output.

### Compositor

- Layer-shell surfaces survive an output being rebuilt by a config reload
  instead of being closed.

### Packaging

- vw is built and packaged for each distribution (`vw`, plus `vw-dev` on
  Debian and `vw-devel` on Fedora); zwwm's packages depend on it.


### Build

- C++26 (`-std=c++26`) across zwwm, zwayland, zterm, zw-lang and zwwm-vlk;
  generated protocol headers are `.hpp`.
- Built-in renderer shaders are included with `#embed`; the Python embed
  step and CMake `configure_file` template are gone.

### Canvas

- Zoom that stops near 1.0x settles exactly on 1.0x instead of resting at
  0.9999x and blurring every window.
- New windows take keyboard focus.
- Directional focus glides the view to the window instead of teleporting.
- Super+Shift+middle-click moves a window's cluster.

## 1.1.0 - 2026-11-27

### Highlights

- Replaced the OpenGL ES/EGL renderer with Vulkan 1.3. `zwwm-vlk` replaces
  `zwwm-egl` and provides device selection, DMA-BUF import, and nested
  presentation.
- Direct sessions render into GBM scanout buffers imported into Vulkan, with
  modifiers negotiated against the primary plane, and attach implicit-sync
  fences so KMS and clients wait on the GPU instead of the CPU.
- Shaders are now Vulkan GLSL 4.50 against a new `zwwm.glsl` ABI: per-draw
  uniform block, bindless texture table, config blocks, and specialization
  constants. **Breaking:** OpenGL ES user shaders must be ported (see
  CONFIG.md); the packaged defaults are updated.
- Nested sessions advertise the rendering GPU in linux-dmabuf feedback.
- New `ZWWM_VULKAN_VALIDATION` and `ZWWM_VULKAN_DEVICE` environment variables.
- New optional `shadow` shader role draws a quad under each toplevel; the
  packaged `shadow.frag` renders soft Gaussian-style shadows.
- `zwwm.toplevel_rect` is now in output pixels on scaled and rotated outputs.
- zterm renders with Vulkan through `zwwm-vlk`: glyph atlases are array images
  filled by batched uploads, and its shaders are compiled to SPIR-V at build time.
- `zwwm-vlk` builds and installs standalone (pkg-config `zwwm-vlk`, flake package
  `zwwm-vlk`).
- Xwayland: `set_serial` applies on commit, `xwayland_shell_v1` is hidden from
  other clients, property changes refresh in per-window batches, floating state
  survives remaps, and clipboard sends above 64 KiB use INCR. Crashes restart
  with backoff, and the XWM adds `WM_STATE`, `_NET_FRAME_EXTENTS`, and
  `_NET_CLOSE_WINDOW`.

### Direct backend

- The cursor is shown on the KMS cursor plane, so pointer motion no longer
  composes a frame and a visible cursor no longer blocks direct scanout.
  Rotated outputs, cursors larger than the plane, and drivers that reject the
  plane keep the composited cursor.

### FreeBSD

- **Experimental:** FreeBSD builds through `-Dplatform=freebsd` (Meson) or
  `ZWWM_PLATFORM=freebsd` (CMake), which apply
  `packaging/freebsd/platform-patches` at build time. It has not had a real test drive on FreeBSD hardware yet; expect
  breakage and please report what you find.

### zwayland

Same Wayland wire protocol and public API; the internals are reworked.

- Events are batched and flushed once per client per loop iteration, before the
  loop sleeps. `EPOLLOUT` is armed only while a socket is backed up, instead of
  one `epoll_ctl` and an extra wakeup per event.
- Input and output use contiguous buffers: reading no longer allocates per
  `recvmsg`, messages split across reads are not copied, and loopback
  connections hand buffers over without copying.
- `MessageBuilder` keeps typical messages in 256 bytes of inline storage, and
  scanner-generated senders encode straight into the connection.
- Resources and proxies live in id-indexed tables instead of hash maps of
  `shared_ptr`; objects destroyed mid-dispatch are freed once it unwinds.
- The protocol signature decides how many fds a message carries: unread fds
  are closed, and a missing fd is a protocol error.
- The event loop drives all timers from one timerfd, runs idle callbacks in
  FIFO order, and adds `add_prepare()` and single-iteration `dispatch()`.
- `Signal::emit` no longer allocates.
- **Behavior:** clients with more than 4 MiB of unsent events are disconnected
  (`Display::set_max_client_buffer`). The client library reuses object ids
  after `delete_id`, and server ids are reused only after a short quarantine.

### Configuration

- `zwwm --check-config FILE` validates a configuration without starting a
  session, printing each error and warning with its location.
- `layer-rule` no longer produces an "unknown top-level setting" warning.
- A `rule` without `match` or `set` is reported as an error instead of crashing
  the validator.
- CI now checks the default configuration, the fixtures in `checks/config`, and
  the `zw` snippets in the documentation on every push.

### Protocols

- New zxml protocol format: a C++-like source the scanner reads and writes next
  to Wayland XML. All project and upstream protocols are zxml now; XML is still
  generated and installed for other toolkits. libxml2 is no longer needed.
- Own `zwwm-xwayland-shell-v1` text, and project protocols list binarylinuxx as
  owner.
- Generated handlers reject null or wrong-type objects and bad new_ids, so
  protocol code no longer repeats those checks.

### Outputs

- Any monitor setting change in the config, including the refresh rate,
  re-applies the mode; it waits for pending page flips, so layer surfaces no
  longer vanish during the switch.

### Portal

- **Behavior:** the Settings portal no longer forwards to xdg-desktop-portal-gtk.
  It answers only `org.freedesktop.appearance` `color-scheme`, fixed to prefer
  dark, so GTK interface settings (fonts, cursor theme, accent colour) are no
  longer visible through the portal.

### Mobile

- text-input-v3 relays to input-method-v2 (including the keyboard grab), and
  virtual-keyboard-v1 is supported, so squeekboard and wvkbd work without patches.
  Input-method popup surfaces are accepted but not drawn yet.
- `ZWWM_DRM_DEVICES` allow-list for the direct backend.
- Compositor-owned edge swipes through the new `zwwm-edge-swipe-v1` protocol.
- A toplevel's first configure now waits for the client's batch, so the preferred
  fractional scale arrives first; layer surfaces get it before their configure too.
- Built-in panels that report an unknown connector status are used, and outputs
  are re-probed with backoff until one lights up.
- `mobile.windows` policy: full-area apps, one visible per tag, fitted and centred
  dialogs.
- wlr-output-power-management and idle-inhibit; powered-off outputs ignore touch.
- Frame callbacks skip hidden apps and wallpaper or home layers covered by an
  opaque app.
- Direct scanout of fullscreen opaque DMA-BUF apps, releasing buffers only after
  they leave the screen.
- Bind flags `release`, `tap`, `hold`, `repeat` and `locked`, with `mobile.hold-ms`.

## 0.1.3-alpha.1 - 2026-09-23
nothing really interesting another bug fixes

### Highlights
- geometry for endless canvas now fractional preserving clusters intact without visual drift on panning zooming

## 0.1.2-alpha.1 - 2026-09-22

This is intended to become zwwm's first minimally stable release: a usable
baseline for regular installation and testing while configuration, private
protocols, and internal APIs remain subject to change.

### Highlights

- Reimplemented endless-canvas camera zoom with frame-driven smoothing, stable
  viewport ownership, centered scaling, and clean interaction with canvas pan.
- Restricted canvas tag transitions to windows visible through each tag's
  actual camera position and zoom, preventing off-screen canvas content from
  entering the transition.
- Added `zwwmctl listen`, which streams live JSON snapshots containing clients,
  active tags, camera state, and the effective keyboard layout.
- Extended the manager protocol to version 6 with combined live snapshots and
  camera and keyboard event subscriptions.
- Made Clang the required C and C++ compiler in both CMake and Meson, matching
  the project's supported-toolchain policy.

### Stability

This release establishes a more dependable runtime and control interface, but
it is not API-stable. Breaking changes may still be made when needed to correct
behavior or simplify the architecture.

## 0.1.1-alpha.1 - 2026-09-21

- Added magnetic endless-canvas window snapping with configured gaps.
- Added directional arrow-key focus navigation.
- Added runtime cursor theme control and camera state reporting to `zwwmctl`.
- Improved zoom-consistent shader rounding and cursor handling.

## 0.1.0-alpha.1 - 2026-09-20

Basically first public alpha release.

### Highlights

- Independent C++23 zwayland client/server runtime and typed protocol scanner.
- Direct DRM/KMS and nested Wayland backends with Xwayland support.
- Master-stack, focus-fibonacci, and endless-canvas layouts.
- Native and Xwayland window management, tags, focus, clipboard, and drag-and-drop.
- Layer shell, session lock, pointer constraints, relative pointer, and idle notify.
- OpenGL animations, backdrop blur, glass, and atomically reloadable user shaders.
- Screencopy and compositor-supervised XDG desktop portal integration.
- Wayland-native `zwwmctl` status, dispatch, event, reload, and shader controls.

### Stability

This release is an alpha. Configuration fields, private zwwm protocols, and
internal APIs may change before a stable release. Wayland client compatibility
remains a core project goal.
