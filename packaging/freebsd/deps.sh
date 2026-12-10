#!/bin/sh
set -e
pkg install -y \
  bash meson ninja cmake pkgconf python3 \
  vulkan-headers vulkan-loader glslang spirv-tools libdrm mesa-libs png \
  libxkbcommon libxcb libXcursor pipewire basu seatd libinput libudev-devd \
  evdev-proto fontconfig freetype2 nlohmann-json harfbuzz cairo shaderc
# Runtime packages are installed too so package.sh can record their versions.
pkg install -y $(cat "$(dirname "$0")/depends" "$(dirname "$0")/vw-depends")
