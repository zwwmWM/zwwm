zwwm logs to its standard output and error. When you start it from a TTY, save the log to a file:

```sh
zwwm-session > ~/zwwm.log 2>&1
```

The first lines say which config was loaded and whether the direct or nested backend is in use.

## It doesn't start

| Log message contains | Cause and fix |
|---|---|
| `atomic KMS is unavailable` | The graphics driver doesn't offer atomic modesetting, which zwwm needs. |
| `runs without kernel modesetting` | Load the NVIDIA driver with `nvidia-drm.modeset=1`. |
| `libseat could not open` | zwwm has no access to the device. Check that seatd or logind is running and that you're on the active TTY. |
| `seat is inactive` | Another session is active. Switch to the TTY zwwm was started on. |
| `Vulkan initialization failed` | No usable Vulkan 1.3 driver for that card. Check with `vulkaninfo`. |
| `not listed in ZWWM_DRM_DEVICES` | The card is left out by your own setting. |

## The config doesn't apply

zwwm shows the error on every monitor until it's fixed, logs it and keeps the last config that worked. Get the exact line with:

```sh
zwwm --check-config ~/.config/zwwm/config.zw
```

If the first load fails, zwwm starts with built-in defaults and waits for you to fix the file. Monitor mode and bit depth changes, startup commands and the plugin list only take effect after a restart.

For a config from version 1.2, see [moving to the new animation format](../../CONFIG.md#animations).

## A shader change has no effect

Saving only a `.frag` file doesn't reload it. Run:

```sh
zwwmctl rebuild-switch-shaders
```

If a shader fails to compile, all the previous ones stay in use and the command prints the error.

## Apps flicker on NVIDIA

Update to driver 555 or newer for explicit sync. zwwm logs `has no explicit sync` when it's missing.

## HDR stays off

The log says `HDR stays off because` and the reason. The display has to report PQ support, and the driver has to offer HDR metadata. Turning HDR on for a card that started at 8 bits needs a restart.

## Screen sharing doesn't work

- Start zwwm through `zwwm-session`, not `zwwm`, so the portal service gets a graphical session.
- Check that PipeWire is running.
- zwwm offers one monitor or window per session. See the [portal's limits](../../xdg-desktop-portal-zwwm/README.md#screencast).

## zwwmctl can't connect

`zwwmctl` needs `WAYLAND_DISPLAY` to point at zwwm. Run it from a terminal inside the session. After an update, restart zwwm if a command asks for a newer manager protocol.

## Report a bug

[Open an issue](https://github.com/zwwmWM/zwwm/issues) with the output of `zwwm --version`, your GPU and driver version, your config, and the log.
