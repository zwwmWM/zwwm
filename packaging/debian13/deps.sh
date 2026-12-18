#!/bin/sh
set -e
# vw needs PipeWire 1.6 headers (spa_pod_copy_array_full); trixie ships 1.4, trixie-backports 1.6.
echo 'deb http://deb.debian.org/debian trixie-backports main' >/etc/apt/sources.list.d/trixie-backports.list
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  ca-certificates clang meson ninja-build cmake pkg-config python3 patch dpkg-dev \
  libvulkan-dev glslang-dev spirv-tools libdrm-dev libgbm-dev libpng-dev \
  libxkbcommon-dev libxcb1-dev libxcb-composite0-dev libxcb-xfixes0-dev libxcursor-dev \
  libsystemd-dev libseat-dev libinput-dev libfontconfig-dev \
  libfreetype-dev libudev-dev nlohmann-json3-dev libpam0g-dev libharfbuzz-dev libcairo2-dev glslc
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends -t trixie-backports \
  libpipewire-0.3-dev libspa-0.2-dev
