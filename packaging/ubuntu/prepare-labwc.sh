#!/bin/bash
# Usage: prepare-labwc.sh CHECKOUT BUILD_DIR CACHE_DIR
# Produces labwc-intide-<pkgver>+intide/ and labwc-intide_<pkgver>+intide.orig.tar.xz.
# The orig contains only the pristine pinned labwc/wlroots sources; the fork
# patch (0001-intide.patch, exported from CHECKOUT/labwc as it is now, local
# edits included) and standalone check sources go into debian/.
# dpkg-buildpackage applies the quilt series, not this script.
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
[[ $pkgname == labwc-intide ]]
# The Debian version follows the PKGBUILD (see lib.sh); no Ubuntu-side bump needed.
source "$checkout/packaging/ubuntu/lib.sh"
version=$(labwc_version "$checkout")
upstream=${version%-*}
tree=$build/$pkgname-$upstream
orig=$build/${pkgname}_${upstream}.orig.tar.xz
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
    if [ "$name" = "$FORK_PATCH" ]; then
        continue # exported from the checkout below, not the committed copy
    elif [ -f "$archdir/$name" ]; then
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
mkdir "$work/$pkgname-$upstream"
staged=$work/$pkgname-$upstream
tar --same-permissions -xzf "$work/inputs/labwc-${_labwc}.tar.gz" -C "$staged" --strip-components=1
mkdir -p "$staged/subprojects/wlroots"
tar --same-permissions -xzf "$work/inputs/wlroots-${_wlroots}.tar.gz" -C "$staged/subprojects/wlroots" --strip-components=1
# The fork patch is the difference between the pristine tree and labwc/ now.
export_fork_patch "$checkout" "$staged" "$work/inputs/$FORK_PATCH"
# Fixed metadata makes the assembled orig independent of checkout/cache mtimes.
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
    -C "$work" -cJf "$work/orig.tar.xz" "$pkgname-$upstream"
cp -a "$checkout/packaging/ubuntu/labwc/debian" "$staged/"
# Standalone Arch check() sources live in debian/, so the orig holds only the
# pinned upstream archives and stays identical across fork releases.
mkdir -p "$staged/debian/intide-tests"
cp "$work/inputs/"test-*.c "$work/inputs/"test-*.h "$staged/debian/intide-tests/"
# Record the current Arch release in the build copy of the changelog when the
# checked-in one has no entry for it yet.
top=$(dpkg-parsechangelog -l "$staged/debian/changelog" -S Version)
if [[ $top != "$version" ]]; then
    if dpkg --compare-versions "$top" gt "$version"; then
        echo "labwc/debian/changelog ($top) is newer than PKGBUILD release $version" >&2
        exit 1
    fi
    maintainer=$(dpkg-parsechangelog -l "$staged/debian/changelog" -S Maintainer)
    { printf 'labwc-intide (%s) resolute; urgency=medium\n\n' "$version"
      printf '  * Package packaging/arch-labwc release %s.\n\n' "$pkgrel"
      printf ' -- %s  %s\n\n' "$maintainer" "$(date -R)"
      cat "$staged/debian/changelog"; } > "$work/changelog"
    mv "$work/changelog" "$staged/debian/changelog"
fi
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
