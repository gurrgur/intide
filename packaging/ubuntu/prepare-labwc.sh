#!/bin/bash
# Usage: prepare-labwc.sh CHECKOUT BUILD_DIR CACHE_DIR
# Produces labwc-wfde-0.20.2/ and labwc-wfde_0.20.2.orig.tar.xz.
# The orig contains pristine pinned sources and verified Arch test fixtures;
# dpkg-buildpackage applies the ordered Debian quilt patches, not this script.
set -euo pipefail
umask 022
if [ "$#" != 3 ]; then
    echo "usage: $0 CHECKOUT BUILD_DIR CACHE_DIR" >&2
    exit 2
fi
checkout=$(realpath "$1")
mkdir -p "$2" "$3"
build=$(realpath "$2")
cache=$(realpath "$3")
archdir=$checkout/packaging/arch-labwc
# Trusted, local manifest only; its functions are defined but never executed.
source "$archdir/PKGBUILD"
[[ $pkgname == labwc-wfde && $pkgver == 0.20.2 && $pkgrel == 29 ]]
[[ ${#source[@]} == "${#sha256sums[@]}" ]]
tree=$build/$pkgname-$pkgver
orig=$build/${pkgname}_${pkgver}.orig.tar.xz
if [ -e "$tree" ]; then
    echo "source tree already exists: $tree (remove it before preparing again)" >&2
    exit 1
fi
work=$(mktemp -d "$build/.prepare-labwc.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/inputs"
for i in "${!source[@]}"; do
    entry=${source[$i]}
    name=${entry%%::*}
    sum=${sha256sums[$i]}
    if [ -f "$archdir/$name" ]; then
        input=$archdir/$name
    elif [[ $entry == *::* ]]; then
        input=$cache/$name
        if [ ! -f "$input" ]; then
            curl -fL --retry 5 --retry-all-errors -o "$work/$name" "${entry#*::}"
            printf '%s  %s\n' "$sum" "$work/$name" | sha256sum -c
            mv "$work/$name" "$input"
        fi
    else
        echo "missing manifest input: $archdir/$name" >&2
        exit 1
    fi
    printf '%s  %s\n' "$sum" "$input" | sha256sum -c
    cp "$input" "$work/inputs/$name"
done
mkdir "$work/$pkgname-$pkgver"
staged=$work/$pkgname-$pkgver
tar --same-permissions -xzf "$work/inputs/labwc-${_labwc}.tar.gz" -C "$staged" --strip-components=1
mkdir -p "$staged/subprojects/wlroots"
tar --same-permissions -xzf "$work/inputs/wlroots-${_wlroots}.tar.gz" -C "$staged/subprojects/wlroots" --strip-components=1
# These are the fixture copies in Arch prepare(); patch-created tests stay in quilt.
for test in scene-clip repaint antialiased-corners snapped-borders window-animation window-crossfade window-exit fractional-scene fractional-ssd shadow-corners; do
    cp "$work/inputs/test-$test.c" "$staged/t/wfde-$test.c"
done
for theme in WFDE WFDE-Dark; do
    install -Dm644 "$work/inputs/test-shadow-$theme.themerc" "$staged/t/shadow-data/themes/$theme/labwc/themerc"
done
mkdir -p "$staged/t/shadow-config" "$staged/wfde-tests"
cp "$work/inputs/"test-*.c "$work/inputs/"test-*.h "$staged/wfde-tests/"
# Fixed metadata makes the assembled orig independent of checkout/cache mtimes.
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
    -C "$work" -cJf "$work/orig.tar.xz" "$pkgname-$pkgver"
cp -a "$checkout/packaging/ubuntu/labwc/debian" "$staged/"
mkdir -p "$staged/debian/patches"
: > "$staged/debian/patches/series"
for entry in "${source[@]}"; do
    if [[ $entry == *.patch ]]; then
        cp "$work/inputs/$entry" "$staged/debian/patches/"
        printf '%s\n' "$entry" >> "$staged/debian/patches/series"
    fi
done
# Never replace a different orig silently: Debian revisions share this file.
if [ -f "$orig" ] && ! cmp -s "$work/orig.tar.xz" "$orig"; then
    echo "existing orig differs: $orig" >&2
    exit 1
fi
mv "$work/orig.tar.xz" "$orig"
mv "$staged" "$tree"
printf 'Prepared %s\nOrig: %s\n' "$tree" "$orig"
