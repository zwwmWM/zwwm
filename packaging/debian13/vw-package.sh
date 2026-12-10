#!/usr/bin/env bash
set -euo pipefail

version=${VW_VERSION}+git${VW_DATE}.${VW_REV}
arch=$(dpkg --print-architecture)
runtime=$ZWWM_WORK/vw-deb
dev=$ZWWM_WORK/vw-dev-deb
mkdir -p "$runtime/DEBIAN" "$dev/DEBIAN"

# The shared library goes in vw, everything else in vw-dev.
(cd "$VW_STAGE" && find . \( -type f -o -type l \) | sed 's|^\./||') | while IFS= read -r file; do
  case $file in
    */share/licenses/*) continue ;;
    */libvw.so.*) target=$runtime ;;
    *) target=$dev ;;
  esac
  mkdir -p "$target/$(dirname "$file")"
  cp -a "$VW_STAGE/$file" "$target/$file"
done
for package in vw vw-dev; do
  root=$runtime
  [[ $package == vw-dev ]] && root=$dev
  mkdir -p "$root/usr/share/doc/$package"
  cat "$VW_STAGE"/usr/share/licenses/vw/LICENSE "$VW_STAGE"/usr/share/licenses/vw/LICENSE.quickjs \
    >"$root/usr/share/doc/$package/copyright"
done

# dpkg-shlibdeps only runs next to a debian/control file, with paths relative to it.
mkdir -p "$ZWWM_WORK/debian"
: >"$ZWWM_WORK/debian/control"
shlibs() {
  local elf=()
  while IFS= read -r file; do
    [[ $(head -c 4 "$file" | tr -d '\0') == $'\x7fELF' ]] && elf+=("$file")
  done < <(find "$1" -type f)
  (cd "$ZWWM_WORK" && dpkg-shlibdeps -O --ignore-missing-info -l"$(dirname "$(find "$runtime" -name 'libvw.so.*' -type f | head -1)")" \
    "${elf[@]}" | sed -n 's/^shlibs:Depends=//p')
}
for package in vw vw-dev; do
  root=$runtime
  [[ $package == vw-dev ]] && root=$dev
  control=$(<"$ZWWM_RECIPE/$package-control.in")
  control=${control//@VERSION@/$version}
  control=${control//@ARCH@/$arch}
  control=${control//@SHLIBS@/$(shlibs "$root")}
  printf '%s\n' "$control" | sed 's/, $//; s/: , /: /' >"$root/DEBIAN/control"
done
echo "libvw 0 vw (>= $version)" >"$runtime/DEBIAN/shlibs"
echo "activate-noawait ldconfig" >"$runtime/DEBIAN/triggers"
dpkg-deb --root-owner-group --build "$runtime" "$ZWWM_OUT/vw_${version}_${arch}.deb"
dpkg-deb --root-owner-group --build "$dev" "$ZWWM_OUT/vw-dev_${version}_${arch}.deb"
