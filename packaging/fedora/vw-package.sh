#!/usr/bin/env bash
set -euo pipefail

# The shared library and licences go in vw, everything else in vw-devel.
runtime=$ZWWM_WORK/vw-files.list
devel=$ZWWM_WORK/vw-devel-files.list
(cd "$VW_STAGE" && find usr \( -type f -o -type l \) | sort | sed 's|^|/|') | while IFS= read -r file; do
  case $file in
    */libvw.so.*) echo "$file" >>"$runtime" ;;
    */share/licenses/*) echo "%license $file" >>"$runtime" ;;
    *) echo "$file" >>"$devel" ;;
  esac
done
(cd "$VW_STAGE" && find usr -type d \( -path '*/include/vw' -o -path '*/cmake/vw' -o -path '*/share/vw' \
   -o -path '*/include/vw/*' -o -path '*/share/vw/*' \) | sort | sed 's|^|%dir /|') >>"$devel"
rpmbuild -bb \
  --define "_topdir $ZWWM_WORK/vw-rpm" \
  --define "packager $PACKAGER" \
  --define "vw_version ${VW_VERSION}^${VW_DATE}git${VW_REV}" \
  --define "vw_stage $VW_STAGE" \
  --define "vw_files $runtime" \
  --define "vw_devel_files $devel" \
  "$ZWWM_RECIPE/vw.spec"
cp "$ZWWM_WORK"/vw-rpm/RPMS/*/*.rpm "$ZWWM_OUT/"
