#!/bin/sh
set -e
# xbps refuses to install anything while an update of itself is pending.
xbps-install -Syu xbps
xbps-install -yu
# elogind provides libsystemd's sd-bus.
xbps-install -y \
  bash clang binutils meson ninja cmake pkg-config python3 patch \
  vulkan-loader-devel Vulkan-Headers glslang-devel SPIRV-Tools-devel shaderc \
  libdrm-devel libgbm-devel libpng-devel libxkbcommon-devel libxcb-devel libXcursor-devel \
  pipewire-devel elogind-devel libseat-devel libinput-devel eudev-libudev-devel \
  fontconfig-devel freetype-devel harfbuzz-devel cairo-devel json-c++ pam-devel
