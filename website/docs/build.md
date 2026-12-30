Meson and CMake builds are both supported, and both must work for a change to be accepted.

## Requirements

- **clang 19 or newer.** Clang is the only supported compiler, and CMake stops if it finds another one. The code uses C++26 features such as `#embed`.
- **libstdc++ 14 or newer**, which comes with GCC 14.
- **Vulkan 1.3** headers and loader.

The easiest way to get everything is the Nix shell:

```sh
nix develop
```

Otherwise, these are the package lists used to build the releases:

- [Arch](https://github.com/zwwmWM/zwwm/blob/main/packaging/arch/deps.sh)
- [Fedora](https://github.com/zwwmWM/zwwm/blob/main/packaging/fedora/deps.sh)
- [Void](https://github.com/zwwmWM/zwwm/blob/main/packaging/void/deps.sh)

| Area | Libraries |
|---|---|
| Graphics | Vulkan, glslang, SPIRV-Tools, shaderc, libdrm, GBM |
| Input and session | libinput, libudev, libseat, xkbcommon |
| Text and images | fontconfig, freetype, harfbuzz, cairo, libpng |
| Cursor and X11 | libXcursor, xcb, xcb-composite, xcb-xfixes |
| Portal and capture | PipeWire, sd-bus from libsystemd or basu, [vw](https://github.com/binarylinuxx/vw) |
| Other | PAM, nlohmann-json |

## Meson

```sh
CC=clang CXX=clang++ meson setup build-meson \
  --buildtype=release --prefix=/usr -Dxwayland=true
meson compile -C build-meson -j2
sudo meson install -C build-meson
```

## CMake

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DCMAKE_BUILD_TYPE=Release \
  -DXWAYLAND_ENABLE=ON
cmake --build build -j2
sudo cmake --install build
```

## Build options

| Meson | CMake | Default | Effect |
|---|---|---|---|
| `-Dxwayland` | `XWAYLAND_ENABLE` | on | Run X11 apps through Xwayland |
| `-Dvw` | `ZWWM_WITH_VW` | on | Build the desktop portal, `zwwm-notify` and `zwwm-screenshot`, which need vw |
| `-Dplatform` | `ZWWM_PLATFORM` | `auto` | `auto`, `linux` or `freebsd` |

## Version names

Both build systems work out the version on their own. A git checkout that isn't on the tag named in `.version` builds as `git-rolling-<commit>`. Release tags, tarballs and Nix sources use `.version`.

## What gets installed

| Path | Contents |
|---|---|
| `bin/` | `zwwm`, `zwwm-session`, `zwwmctl`, `zwwm-migrate-config`, `zwwm-notify`, `zwwm-screenshot`, `xdg-desktop-portal-zwwm` |
| `/etc/xdg/zwwm/` | Default config, shaders and wallpaper |
| `share/zwwm/` | A second copy of the defaults, and protocol XML files |
| `share/wayland-sessions/` | Session entry for display managers |
| `share/xdg-desktop-portal/` | Portal definitions and preferences |
| `lib/zwwm/plugins/` | The demo plugin |
| `include/zwwm/plugin.hpp` | Plugin interface |

## FreeBSD

FreeBSD support is experimental. The build applies the patches in `packaging/freebsd/platform-patches` when you choose the platform:

```sh
meson setup build-meson -Dplatform=freebsd
```

With CMake, pass `-DZWWM_PLATFORM=freebsd`. Expect breakage, and please report what you find.
