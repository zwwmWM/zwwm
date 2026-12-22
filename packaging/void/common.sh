# Sourced by vw-package.sh and package.sh.
arch=$(xbps-uhelper arch)
vw_version=${VW_VERSION}.${VW_DATE}_1

# Sets requires to the sonames the ELF files under $1 need, and depends to the
# packages owning them, at least as new as the ones built against.
scan_elf() {
  local soname owner
  depends=()
  mapfile -t requires < <(find "$1" -type f -print0 | xargs -0 readelf -d 2>/dev/null |
    sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p' | sort -u)
  if [[ ${#requires[@]} -eq 0 ]]; then
    echo "scan_elf: no shared library dependencies found under $1" >&2
    return 1
  fi
  for soname in "${requires[@]}"; do
    # libvw comes from the vw package built alongside, not from the system.
    if [[ -e $VW_STAGE/usr/lib/$soname ]]; then
      depends+=("vw>=$vw_version")
      continue
    fi
    owner=$(xbps-query -o "/usr/lib/$soname" | sed -n '1s/: .*//p') || true
    if [[ -z $owner ]]; then
      echo "scan_elf: no package owns $soname" >&2
      return 1
    fi
    depends+=("${owner%-*}>=${owner##*-}")
  done
}

# create <pkgver> <description> <root> [xbps-create options]; uses requires and depends.
create() {
  local pkgver=$1 desc=$2 root=$3
  shift 3
  mapfile -t depends < <(printf '%s\n' "${depends[@]}" | sort -u)
  (cd "$ZWWM_OUT" && xbps-create -A "$arch" -n "$pkgver" -s "$desc" \
    -m "$PACKAGER" -l BSD-3-Clause \
    -D "${depends[*]}" --shlib-requires "${requires[*]}" "$@" "$root")
}
