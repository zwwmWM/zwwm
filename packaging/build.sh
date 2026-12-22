#!/usr/bin/env bash
# Builds zwwm for the distribution described by packaging/<dist>/ and writes its package.
# Usage: packaging/build.sh <dist> [output-dir]
#
# A recipe directory holds:
#   image       container image CI builds in (or vm: a FreeBSD release for CI to boot;
#               packaging/freebsd has none for now, so CI skips it)
#   prefix      install prefix, when it is not /usr
#   env         NAME=value lines exported for the build
#   deps.sh     installs the build dependencies
#   patches/    *.patch applied (-p1) to a copy of the source before building
#   vw-package.sh  packages vw, built first by packaging/vw/build.sh at the revision
#               flake.lock pins; reads VW_STAGE, VW_VERSION, VW_DATE and VW_REV
#   package.sh  wraps the staged install; reads the ZWWM_* variables exported below
#               and PACKAGER, the maintainer every package records
# Every package is named <native name>-<dist>.<extension>, except .xbps: xbps finds
# packages in a repository by their native name.
# packaging/freebsd/platform-patches is different: the build systems apply it themselves.
set -euo pipefail

dist=${1:?usage: build.sh <dist> [output-dir]}
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(dirname "$here")
recipe=$here/$dist
if [[ ! -f $recipe/package.sh ]]; then
  echo "build.sh: no recipe for '$dist' in $here" >&2
  exit 2
fi
mkdir -p "${2:-dist}"
final=$(cd "${2:-dist}" && pwd)

work=$(mktemp -d)
# Read-only source directories would otherwise survive the cleanup.
trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
src=$work/src
out=$work/out
mkdir -p "$src" "$out"
prefix=/usr
if [[ -f $recipe/prefix ]]; then prefix=$(tr -d '[:space:]' <"$recipe/prefix"); fi
if [[ -f $recipe/env ]]; then
  set -a
  . "$recipe/env"
  set +a
fi

export ZWWM_DIST=$dist ZWWM_RECIPE=$recipe ZWWM_WORK=$work ZWWM_OUT=$out
export ZWWM_STAGE=$work/stage
ZWWM_VERSION=$(tr -d '[:space:]' <"$root/.version")
export ZWWM_VERSION
# makepkg reads PACKAGER by itself; the other recipes pass it on.
export PACKAGER="binarylinuxx <nrw58886@gmail.com>"

# The tree itself is never edited; distribution fixes live in the recipe's patches.
# Local build trees are skipped by what they contain, not by name (build-aux is source).
excludes=(--exclude=./.git --exclude='./result*')
for dir in "$root"/*/; do
  if [[ -e ${dir}build.ninja || -e ${dir}CMakeCache.txt ]]; then
    excludes+=(--exclude="./$(basename "$dir")")
  fi
done
tar -C "$root" "${excludes[@]}" -cf - . | tar -C "$src" -xf -
shopt -s nullglob
for patch_file in "$recipe"/patches/*.patch; do
  echo "applying $(basename "$patch_file")"
  patch -d "$src" -p1 -f -s -i "$patch_file"
done

# vw draws the portal and zwwm-screenshot. It becomes packages of its own, which
# zwwm's depends on, and zwwm builds against its staged install.
VW_STAGE=$work/vw-stage
bash "$here/vw/build.sh" "$src" "$work" "$prefix" "$VW_STAGE"
read -r VW_REV VW_DATE < <(python3 -I "$here/vw/fetch.py" lock "$src/flake.lock" vw)
VW_REV=${VW_REV:0:7}
VW_VERSION=$(sed -n 's/^project(vw VERSION \([0-9.]*\).*/\1/p' "$work/vw-src/CMakeLists.txt")
export VW_STAGE VW_REV VW_DATE VW_VERSION
bash "$recipe/vw-package.sh"

CC=clang CXX=clang++ meson setup "$work/build" "$src" --buildtype=release --prefix="$prefix" \
  -Dcmake_prefix_path="$VW_STAGE$prefix"
meson compile -C "$work/build"
DESTDIR=$ZWWM_STAGE meson install -C "$work/build" --no-rebuild --strip

bash "$recipe/package.sh"
for package in "$out"/*; do
  name=$(basename "$package")
  case $name in
    *.xbps)
      mv "$package" "$final/"
      continue
      ;;
    *.pkg.tar.*) stem=${name%.pkg.tar.*} ;;
    *) stem=${name%.*} ;;
  esac
  mv "$package" "$final/$stem-$dist${name#"$stem"}"
done
ls -l "$final"
