zwwm is a C++26 Wayland compositor for Linux. It ships with its own Wayland runtime, Vulkan renderer, config language, terminal, screenshot tool and desktop portal.

> [!WARNING]
> The configuration format, private protocols and internal APIs can still change between releases. Check the [changelog](../../CHANGELOG.md) before you update.

## Get it running

- [Install a package](install.md) for Arch, Fedora, Void or NixOS
- [Build from source](build.md) with Meson or CMake
- [Start a session](running.md) from a TTY or display manager
- [Learn the default keys](first-steps.md)
- [Fix a problem](troubleshooting.md)

## Set it up

- [Bindings](../../CONFIG.md#bindings), [layouts](../../CONFIG.md#layout) and [window rules](../../CONFIG.md#window-rules)
- [Monitors](../../CONFIG.md#output), [HDR](../../CONFIG.md#hdr) and [tearing](../../CONFIG.md#tearing)
- [Animations](../../CONFIG.md#animations) and [shaders](../../CONFIG.md#user-shaders)

## Build on it

- Script it with [zwwmctl](zwwmctl.md)
- Extend it with [C++ plugins](../../PLUGINS.md)
- Replace its policy with an [external window manager](../../zwwm-protocols/README.md#external-window-managers)
- Read how it works in [architecture](architecture.md)
