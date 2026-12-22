#!/usr/bin/env bash
# Builds vw (github:binarylinuxx/vw at the revision flake.lock pins) for packaging/build.sh.
# Usage: packaging/vw/build.sh <zwwm-source> <work-dir> <prefix> <stage>
# Installs vw's own files under <stage><prefix>; the Lua frontend, Facet, examples and
# tests are left out. QuickJS, which vw's canvas runs, is linked in: few
# distributions package it.
set -euo pipefail

src=${1:?} work=${2:?} prefix=${3:?} stage=${4:?}
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
fetch=(python3 -I "$here/fetch.py")

quickjs_version=2025-04-26
quickjs_url=https://bellard.org/quickjs/quickjs-$quickjs_version.tar.xz
quickjs_sha256=2f20074c25166ef6f781f381c50d57b502cb85d470d639abccebbef7954c83bf

qjs=$work/quickjs
"${fetch[@]}" url "$quickjs_url" "$quickjs_sha256" "$qjs"
objects=()
for unit in quickjs dtoa libregexp libunicode cutils; do
  clang -c -O2 -fPIC -fwrapv -w -D_GNU_SOURCE -DCONFIG_VERSION="\"$quickjs_version\"" \
    -o "$qjs/$unit.o" "$qjs/$unit.c"
  objects+=("$qjs/$unit.o")
done
ar rcs "$qjs/libquickjs.a" "${objects[@]}"

# CMake picks lib64 on Void, where that is only a symlink to lib.
libdir=()
if [[ -L /usr/lib64 ]]; then libdir=(-DCMAKE_INSTALL_LIBDIR=lib); fi

"${fetch[@]}" flake "$src/flake.lock" vw "$work/vw-src"
CC=clang CXX=clang++ cmake -S "$work/vw-src" -B "$work/vw-build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" "${libdir[@]}" \
  -DZWAYLAND_ROOT="$src" \
  -DVW_WITH_LUA=OFF \
  -DVW_WITH_FACET=OFF \
  -DVW_BUILD_EXAMPLES=OFF \
  -DBUILD_TESTING=OFF \
  -DQUICKJS_INCLUDE_DIR="$qjs" \
  -DQUICKJS_LIBRARY="$qjs/libquickjs.a"
cmake --build "$work/vw-build"

# vw builds zwwm's zwayland and protocols too; their install rules would put
# zwwm's files in vw's package, so only vw's own paths are kept.
installed=$work/vw-install
DESTDIR=$installed cmake --install "$work/vw-build" --strip
root=$installed$prefix
mkdir -p "$stage$prefix"
(
  cd "$root"
  find . \( -path './include/vw' -o -path './include/vw/*' \
         -o -path './lib*/libvw.so*' \
         -o -path './lib*/cmake/vw' -o -path './lib*/cmake/vw/*' \
         -o -path './bin/vw-shaderc' \
         -o -path './share/vw' -o -path './share/vw/*' \) \
       \( -type f -o -type l \) -print
) | while IFS= read -r file; do
  mkdir -p "$stage$prefix/$(dirname "$file")"
  cp -a "$root/$file" "$stage$prefix/$file"
done
mkdir -p "$stage$prefix/share/licenses/vw"
cp "$work/vw-src/LICENSE" "$stage$prefix/share/licenses/vw/LICENSE"
