#!/usr/bin/env bash
set -euo pipefail

version=${ZWWM_VERSION/-/\~}
arch=$(dpkg --print-architecture)
# dpkg-shlibdeps only runs next to a debian/control file, with paths relative to it.
mkdir -p "$ZWWM_WORK/debian" "$ZWWM_STAGE/DEBIAN"
: >"$ZWWM_WORK/debian/control"
cd "$ZWWM_WORK"
elf=()
while IFS= read -r file; do
  [[ $(head -c 4 "$file" | tr -d '\0') == $'\x7fELF' ]] && elf+=("$file")
done < <(find stage -type f)
# libvw comes from the vw package built alongside, not from the system.
vw_libdir=$(dirname "$(find "$VW_STAGE" -name 'libvw.so.*' -type f | head -1)")
shlibs=$(dpkg-shlibdeps -O --ignore-missing-info -l"$vw_libdir" "${elf[@]}" | sed -n 's/^shlibs:Depends=//p')

control=$(<"$ZWWM_RECIPE/control.in")
control=${control//@VERSION@/$version}
control=${control//@ARCH@/$arch}
control=${control//@PACKAGER@/$PACKAGER}
control=${control//@SHLIBS@/$shlibs}
control=${control//@VW_VERSION@/${VW_VERSION}+git${VW_DATE}.${VW_REV}}
printf '%s\n' "$control" >"$ZWWM_STAGE/DEBIAN/control"
(cd "$ZWWM_STAGE" && find etc -type f | sort | sed 's|^|/|') >"$ZWWM_STAGE/DEBIAN/conffiles"
dpkg-deb --root-owner-group --build "$ZWWM_STAGE" "$ZWWM_OUT/zwwm_${version}_${arch}.deb"
