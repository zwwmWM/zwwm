#!/usr/bin/env bash
set -euo pipefail

manifest=$ZWWM_WORK/vw+MANIFEST
plist=$ZWWM_WORK/vw-plist
(cd "$VW_STAGE" && find . \( -type f -o -type l \) | sort | sed 's|^\.||') >"$plist"
{
  cat "$ZWWM_RECIPE/vw-manifest.in"
  echo "maintainer: \"$PACKAGER\""
  echo "version: \"${VW_VERSION}.${VW_DATE}\""
  echo "deps: {"
  # Each runtime package is pinned to the version installed in the build VM.
  while IFS= read -r name; do
    [[ -n $name ]] && pkg query "  \"%n\": {origin: \"%o\", version: \"%v\"}," "$name"
  done <"$ZWWM_RECIPE/vw-depends"
  echo "}"
} >"$manifest"
pkg create -M "$manifest" -p "$plist" -r "$VW_STAGE" -o "$ZWWM_OUT"
