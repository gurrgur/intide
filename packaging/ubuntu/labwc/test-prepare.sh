#!/bin/bash
# Host-only source-preparation regression checks; no installs or network needed
# once the pinned archives are cached.
set -euo pipefail
checkout=$(realpath "${1:-$(dirname "$0")/../../..}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
prepare=$checkout/packaging/ubuntu/prepare-labwc.sh
bash -n "$prepare"
source "$checkout/packaging/ubuntu/lib.sh"
ver=$(labwc_version "$checkout")
upstream=${ver%-*}
orig=labwc-intide_${upstream}.orig.tar.xz
(umask 077; "$prepare" "$checkout" "$work/one" "$work/cache") > "$work/one.log"
(umask 002; "$prepare" "$checkout" "$work/two" "$work/cache") > "$work/two.log"
cmp "$work/one/$orig" "$work/two/$orig"
tree=$work/one/labwc-intide-$upstream
# The orig is only the pinned upstream archives: no debian/, fork patch or checks.
! tar -tJf "$work/one/$orig" | grep -E '/debian/|intide-tests'
# The build copy of the changelog always packages the current PKGBUILD release.
test "$(dpkg-parsechangelog -l "$tree/debian/changelog" -S Version)" = "$ver"
# Compare ordered patch list and standalone check sources against the trusted Arch manifest.
source "$checkout/packaging/arch-labwc/PKGBUILD"
for entry in "${source[@]}"; do
    if [[ $entry == *.patch ]]; then
        printf '%s\n' "$entry"
        # The fork patch is exported from labwc/ (checked below), not copied.
        [ "$entry" = "$FORK_PATCH" ] ||
            cmp "$checkout/packaging/arch-labwc/$entry" "$tree/debian/patches/$entry"
    fi
done > "$work/expected-series"
cmp "$work/expected-series" "$tree/debian/patches/series"
for entry in "${source[@]}"; do
    if [[ $entry == test-* ]]; then
        cmp "$checkout/packaging/arch-labwc/$entry" "$tree/debian/intide-tests/$entry"
    fi
done
while read -r patch; do
    patch --batch --fuzz=0 -d "$tree" -p1 < "$tree/debian/patches/$patch" > /dev/null
done < "$tree/debian/patches/series"
# The patch is exported from the in-tree fork as it is now: once applied, every
# fork file (local edits included) must match the checkout.
while IFS= read -r path; do
    cmp "$checkout/$path" "$tree/${path#labwc/}"
done < <(fork_files "$checkout")
# Existing build trees fail closed; a corrupt check source must fail checksum validation.
if "$prepare" "$checkout" "$work/one" "$work/cache" > "$work/reuse.log" 2>&1; then
    echo 'unexpected success reusing build tree' >&2; exit 1
fi
mkdir -p "$work/checkout/packaging/arch-labwc" "$work/checkout/packaging/ubuntu/labwc"
ln -s "$checkout/packaging/ubuntu/labwc/debian" "$work/checkout/packaging/ubuntu/labwc/debian"
ln -s "$checkout/packaging/ubuntu/lib.sh" "$work/checkout/packaging/ubuntu/lib.sh"
for entry in PKGBUILD "${source[@]}"; do
    name=${entry%%::*}
    ln -s "$checkout/packaging/arch-labwc/$name" "$work/checkout/packaging/arch-labwc/$name"
done
rm "$work/checkout/packaging/arch-labwc/test-overview-layout.c"
printf 'corrupt\n' > "$work/checkout/packaging/arch-labwc/test-overview-layout.c"
if "$prepare" "$work/checkout" "$work/bad" "$work/cache" > "$work/bad.log" 2>&1; then
    echo 'unexpected success with corrupt check source' >&2; exit 1
fi
grep -q 'FAILED' "$work/bad.log"
printf 'Source prep: reproducible orig, exact quilt series, patch application, automatic version, fork match and failure checks passed.\n'
