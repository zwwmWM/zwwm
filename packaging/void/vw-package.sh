#!/usr/bin/env bash
set -euo pipefail
. "$ZWWM_RECIPE/common.sh"

# The shared library and licence go in vw, everything else in vw-devel.
runtime=$ZWWM_WORK/vw-xbps
devel=$ZWWM_WORK/vw-devel-xbps
(cd "$VW_STAGE" && find . \( -type f -o -type l \) | sed 's|^\./||') | while IFS= read -r file; do
  case $file in
    */libvw.so.* | */share/licenses/*) target=$runtime ;;
    *) target=$devel ;;
  esac
  mkdir -p "$target/$(dirname "$file")"
  cp -a "$VW_STAGE/$file" "$target/$file"
done

homepage=https://github.com/binarylinuxx/vw
soname=$(readelf -d "$runtime"/usr/lib/libvw.so.* | sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p' | sort -u)
scan_elf "$runtime"
create "vw-$vw_version" "C++23 Wayland widget library with its own Vulkan renderer" "$runtime" \
  -H "$homepage" --shlib-provides "$soname"

scan_elf "$devel"
depends+=("vw>=$vw_version" "json-c++>=0" "shaderc>=0")
create "vw-devel-$vw_version" "C++23 Wayland widget library - development files" "$devel" -H "$homepage"
