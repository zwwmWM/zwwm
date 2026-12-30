`zwwm-session` is the normal way to start zwwm. Pick zwwm in your display manager, or run it from a TTY:

```sh
zwwm-session
```

## What zwwm-session does

1. Sets `XDG_CURRENT_DESKTOP`, `XDG_SESSION_DESKTOP` and `XDG_SESSION_TYPE`.
2. Makes zwwm's portal files visible to `xdg-desktop-portal`.
3. Starts a D-Bus session if there isn't one.
4. With a systemd user session, starts `zwwm-session.target` and stops it on exit. Screen sharing needs this, because the portal service waits for a graphical session.
5. Starts `zwwm` with the portal helper.

systemd isn't required. Access to the GPU and input devices goes through libseat, which works with seatd or logind. For elogind, set `LIBSEAT_BACKEND=logind`.

## Direct and nested mode

zwwm picks its backend when it starts:

| Mode | When | Notes |
|---|---|---|
| Nested | `WAYLAND_DISPLAY` is set and that compositor accepts the connection | Runs in a window with one output called `nested-1`. Good for testing a config. |
| Direct | Otherwise | Drives your monitors through atomic DRM/KMS. |

The nested mode gets no touchpad gestures, and output power control isn't available there.

## Command line

| Command | Effect |
|---|---|
| `zwwm --version` | Print the version |
| `zwwm --check-config FILE` | Check a config and exit with an error if it would be rejected |
| `zwwm --portal-helper PATH` | Use this portal program |
| `zwwm --no-portal` | Start without the portal |

## Environment variables

| Variable | Effect |
|---|---|
| `ZWWM_CONFIG` | Use this config file |
| `ZWWM_DRM_DEVICES` | Only use these DRM cards, separated by colons |
| `ZWWM_VULKAN_DEVICE` | Prefer a GPU whose name contains this text, in nested mode |
| `ZWWM_VULKAN_VALIDATION` | Set to `1` to run with the Vulkan validation layer |
| `ZWWM_RENDERER` | Set to `shm` to draw without the GPU in nested mode |
| `ZWWM_XWAYLAND_BIN` | Path to the Xwayland program |
| `XCURSOR_THEME`, `XCURSOR_SIZE` | Cursor theme and size at startup |
| `LIBSEAT_BACKEND` | libseat's own setting for which seat service to use |

zwwm sets `WAYLAND_DISPLAY` for the programs it starts, and `DISPLAY` when Xwayland is on. `ZWWM_CAPTURE_TOKEN` holds the path to a private token that lets zwwm's own tools capture single windows.

## NVIDIA

Load the driver with `nvidia-drm.modeset=1`. zwwm skips an NVIDIA card without it and logs why. Driver 555 or newer brings explicit sync, which keeps GPU apps and Xwayland from flickering.
