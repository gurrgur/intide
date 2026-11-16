#!/bin/bash
# Host-only source-preparation regression checks; no installs or network needed.
set -euo pipefail
checkout=$(realpath "${1:-$(dirname "$0")/../../..}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
prepare=$checkout/packaging/ubuntu/prepare-labwc.sh
bash -n "$prepare"
(umask 077; "$prepare" "$checkout" "$work/one" "$work/cache") > "$work/one.log"
(umask 002; "$prepare" "$checkout" "$work/two" "$work/cache") > "$work/two.log"
cmp "$work/one/labwc-wfde_0.20.2.orig.tar.xz" "$work/two/labwc-wfde_0.20.2.orig.tar.xz"
tree=$work/one/labwc-wfde-0.20.2
! tar -tJf "$work/one/labwc-wfde_0.20.2.orig.tar.xz" | grep '/debian/'
# Compare ordered patch list and fixture contents against the trusted Arch manifest.
source "$checkout/packaging/arch-labwc/PKGBUILD"
for entry in "${source[@]}"; do
    if [[ $entry == *.patch ]]; then
        printf '%s\n' "$entry"
        cmp "$checkout/packaging/arch-labwc/$entry" "$tree/debian/patches/$entry"
    fi
done > "$work/expected-series"
cmp "$work/expected-series" "$tree/debian/patches/series"
for test in scene-clip repaint antialiased-corners snapped-borders window-animation window-crossfade window-exit fractional-scene fractional-ssd shadow-corners; do
    cmp "$checkout/packaging/arch-labwc/test-$test.c" "$tree/t/wfde-$test.c"
done
while read -r patch; do
    patch --batch --fuzz=0 -d "$tree" -p1 < "$tree/debian/patches/$patch" > /dev/null
done < "$tree/debian/patches/series"
# Later patches may extend fixtures; keep the published pristine orig unchanged.
for test in scene-clip repaint antialiased-corners snapped-borders window-animation window-crossfade window-exit fractional-scene fractional-ssd shadow-corners; do
    cmp "$checkout/labwc/t/wfde-$test.c" "$tree/t/wfde-$test.c"
done
# Check every decoration source/fixture addition against the working source.
while IFS= read -r path; do
    cmp "$checkout/labwc/$path" "$tree/$path"
done < <(awk '$1 == "+++" && $2 ~ /^b\// {print substr($2, 3)}' \
    "$checkout/packaging/arch-labwc/0013-decoration-performance.patch" \
    "$checkout/packaging/arch-labwc/0014-steady-drag-performance.patch")
# Existing build trees fail closed; a corrupt fixture must fail checksum validation.
if "$prepare" "$checkout" "$work/one" "$work/cache" > "$work/reuse.log" 2>&1; then
    echo 'unexpected success reusing build tree' >&2; exit 1
fi
mkdir -p "$work/checkout/packaging/arch-labwc"
for entry in PKGBUILD "${source[@]}"; do
    name=${entry%%::*}
    ln -s "$checkout/packaging/arch-labwc/$name" "$work/checkout/packaging/arch-labwc/$name"
done
rm "$work/checkout/packaging/arch-labwc/test-rounded-bottom.c"
printf 'corrupt\n' > "$work/checkout/packaging/arch-labwc/test-rounded-bottom.c"
if "$prepare" "$work/checkout" "$work/bad" "$work/cache" > "$work/bad.log" 2>&1; then
    echo 'unexpected success with corrupt fixture' >&2; exit 1
fi
grep -q 'FAILED' "$work/bad.log"
printf 'Source prep: reproducible orig, exact quilt series, patch application, fixtures and failure checks passed.\n'
