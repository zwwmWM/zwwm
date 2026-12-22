#!/usr/bin/env bash
set -euo pipefail
. "$ZWWM_RECIPE/common.sh"

scan_elf "$ZWWM_STAGE"
depends+=("bash>=0" "dbus>=0" "xorg-server-xwayland>=0" "xdg-desktop-portal>=0")
config=$(cd "$ZWWM_STAGE" && find etc -type f | sort | sed 's|^|/|' | tr '\n' ' ')
# xbps versions hold no dash; 1.0.0alpha.1 sorts before 1.0.0.
create "zwwm-${ZWWM_VERSION//-/}_1" "Wayland compositor with tiling and endless-canvas layouts" "$ZWWM_STAGE" \
  -H https://github.com/zwwmWM/zwwm -F "$config"
