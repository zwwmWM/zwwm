#!/bin/sh
set -e
dnf -y install \
  clang gcc-c++ meson ninja-build cmake python3 patch rpm-build \
  glslang-devel spirv-tools-devel \
  'pkgconfig(vulkan)' 'pkgconfig(libdrm)' 'pkgconfig(gbm)' 'pkgconfig(libpng)' \
  'pkgconfig(xkbcommon)' 'pkgconfig(xcb)' \
  'pkgconfig(xcb-composite)' 'pkgconfig(xcb-xfixes)' 'pkgconfig(xcursor)' \
  'pkgconfig(libpipewire-0.3)' 'pkgconfig(libseat)' 'pkgconfig(libinput)' \
  'pkgconfig(libudev)' 'pkgconfig(libsystemd)' 'pkgconfig(fontconfig)' 'pkgconfig(freetype2)'
