These are the Wayland protocols zwwm offers to clients, with the highest version of each.

## Core and desktop

| Interface | Version | Purpose |
|---|---:|---|
| `wl_compositor` | 4 | Surfaces |
| `wl_subcompositor` | 1 | Subsurfaces |
| `wl_shm` | 1 | Shared memory buffers |
| `wl_seat` | 8 | Keyboard, pointer and touch |
| `wl_output` | 4 | Monitors |
| `wl_data_device_manager` | 3 | Clipboard and drag and drop |
| `zwp_primary_selection_device_manager_v1` | 1 | Middle-click paste |
| `xdg_wm_base` | 3 | Windows and popups |
| `xdg_wm_dialog_v1` | 1 | Modal dialogs |
| `zxdg_decoration_manager_v1` | 2 | Window decorations |
| `zxdg_output_manager_v1` | 3 | Logical monitor layout |
| `zwlr_layer_shell_v1` | 4 | Panels, wallpapers and overlays |
| `ext_session_lock_manager_v1` | 1 | Lock screens |
| `ext_idle_notifier_v1` | 2 | Idle detection |
| `zwp_idle_inhibit_manager_v1` | 1 | Keeping the screen on |
| `zwlr_output_power_manager_v1` | 1 | Turning monitors off and on |

## Buffers and presentation

| Interface | Version | Purpose |
|---|---:|---|
| `zwp_linux_dmabuf_v1` | 4 | GPU buffers. Version 3 when the main device is unknown |
| `wp_linux_drm_syncobj_manager_v1` | 1 | Explicit sync, when the kernel supports it |
| `wp_viewporter` | 1 | Cropping and scaling |
| `wp_fractional_scale_manager_v1` | 1 | Fractional scaling |
| `wp_tearing_control_manager_v1` | 1 | Tearing requests |
| `zwlr_screencopy_manager_v1` | 3 | Screenshots by outside tools |

Colour management and HDR are built into zwwm's own `zwwm_hdr_manager_v1`, version 2, with one-call shortcuts for common formats. See [colour management](colour.md).

## Input

| Interface | Version | Purpose |
|---|---:|---|
| `wp_cursor_shape_manager_v1` | 1 | Named cursors |
| `zwp_pointer_constraints_v1` | 1 | Pointer lock for games |
| `zwp_relative_pointer_manager_v1` | 1 | Raw pointer motion |
| `zwp_text_input_manager_v3` | 1 | Text input |
| `zwp_input_method_manager_v2` | 1 | Input methods. Their popups aren't drawn yet |
| `zwp_virtual_keyboard_manager_v1` | 1 | On-screen keyboards |
| `zwlr_data_control_manager_v1` | 2 | Clipboard managers |

With Xwayland on, `xwayland_shell_v1` is also offered, for Xwayland only.
