#!/usr/bin/env bash
set -euo pipefail

mkdir -p "$ZWWM_WORK/vw-makepkg" "$ZWWM_WORK/vw-pkgdest"
cp "$ZWWM_RECIPE/vw.PKGBUILD" "$ZWWM_WORK/vw-makepkg/PKGBUILD"
cd "$ZWWM_WORK/vw-makepkg"
makepkg=(env HOME="$ZWWM_WORK" PKGDEST="$ZWWM_WORK/vw-pkgdest" VW_VERSION="$VW_VERSION" VW_DATE="$VW_DATE"
         VW_REV="$VW_REV" VW_STAGE="$VW_STAGE" makepkg --nodeps --force)
# makepkg refuses to run as root, which is what CI containers give us.
if [[ $EUID -eq 0 ]]; then
  chown -R nobody "$ZWWM_WORK"
  runuser -u nobody -- "${makepkg[@]}"
else
  "${makepkg[@]}"
fi
cp "$ZWWM_WORK"/vw-pkgdest/*.pkg.tar.* "$ZWWM_OUT/"
