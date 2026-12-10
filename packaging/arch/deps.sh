#!/bin/sh
set -e
pacman -Syu --noconfirm --needed \
  clang meson ninja cmake pkgconf python patch \
  vulkan-headers vulkan-icd-loader glslang spirv-tools libdrm mesa libpng \
  libxkbcommon libxcb libxcursor pipewire seatd libinput fontconfig \
  freetype2 systemd-libs
