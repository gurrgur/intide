#!/bin/bash
# Runs inside ubuntu:26.04 (see build.sh). Build private-wlroots labwc-wfde,
# the required swayidle backport, then WFDE from this checkout. /out is also a flat local apt repository.
set -euo pipefail

rebuild=0
for arg in "$@"; do
    case $arg in
        --rebuild) rebuild=1 ;;
        *) echo "unknown argument: $arg" >&2; exit 2 ;;
    esac
done

export DEBIAN_FRONTEND=noninteractive
export DEBFULLNAME=gurrgur DEBEMAIL=marcus.gursch@gmail.com
pkgdir=/src/packaging/ubuntu
build=/build
out=/out
mkdir -p "$build"

finish() { chown -R "${HOST_UID:-0}:${HOST_GID:-0}" "$out" /cache 2>/dev/null || true; }
trap finish EXIT

sed -i 's/^Components: main.*/Components: main universe/' /etc/apt/sources.list.d/ubuntu.sources
apt-get update -q
apt-get install -y -q --no-install-recommends \
    build-essential ca-certificates curl devscripts dpkg-dev fakeroot git xz-utils bzip2

reindex() {
    (cd "$out" && dpkg-scanpackages --multiversion . > Packages 2>/dev/null && gzip -kf Packages)
    apt-get update -q
}
echo "deb [trusted=yes] file:/out ./" > /etc/apt/sources.list.d/wfde-local.list
reindex

build_tree() {
    local dir=$1 name ver artifact orig
    apt-get build-dep -y -q --no-install-recommends "$dir"
    (cd "$dir" && dpkg-buildpackage -us -uc)
    name=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Source)
    ver=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Version)
    ver=${ver#*:}
    artifact="$build/${name}_${ver}_$(dpkg --print-architecture).deb"
    test "$(dpkg-deb -f "$artifact" Package)" = "$name"
    test "$(dpkg-deb -f "$artifact" Version)" = "$ver"
    for orig in "$build/${name}_${ver%-*}".orig.*; do
        [ -f "$orig" ] || continue
        if [ -e "$out/${orig##*/}" ] && ! cmp -s "$orig" "$out/${orig##*/}"; then
            echo "refusing to replace published source archive: ${orig##*/}" >&2
            return 1
        fi
    done
    for orig in "$build/${name}_${ver%-*}".orig.*; do
        [ ! -f "$orig" ] || cp "$orig" "$out/"
    done
    cp "$build/${name}_${ver}"[._]* "$build"/*_"${ver}"_*.deb "$out/"
    reindex
}

# labwc-wfde follows packaging/arch-labwc/PKGBUILD automatically (lib.sh). A
# built package is reused only if it came from exactly the current inputs.
source "$pkgdir/lib.sh"
ver=$(labwc_version /src)
hash=$(inputs_hash /src $(labwc_inputs /src))
if [ "$rebuild" = 0 ] && can_reuse "$out" labwc-wfde "${ver#*:}" "$hash"; then
    echo "== labwc-wfde $ver already built from the current sources"
else
    echo "== labwc-wfde $ver"
    rm -rf "$build/labwc-wfde-${ver%-*}"
    bash "$pkgdir/prepare-labwc.sh" /src "$build" /cache
    build_tree "$build/labwc-wfde-${ver%-*}"
    echo "$hash" > "$out/labwc-wfde_${ver#*:}.inputs"
fi

# Ubuntu's swayidle 1.9.0 lacks the logind bus-processing fix required by WFDE.
ver=$(dpkg-parsechangelog -l "$pkgdir/swayidle/debian/changelog" -S Version)
hash=$(inputs_hash /src $(swayidle_inputs))
if [ "$rebuild" = 0 ] && can_reuse "$out" swayidle "${ver#*:}" "$hash"; then
    echo "== swayidle $ver already built from the current sources"
else
    echo "== swayidle $ver"
    rm -rf "$build/swayidle-1.9.1"
    bash "$pkgdir/prepare-swayidle.sh" /src "$build" /cache
    build_tree "$build/swayidle-1.9.1"
    echo "$hash" > "$out/swayidle_${ver#*:}.inputs"
fi

# WFDE uses native source packages: each release has its own complete source tar.
# --- wfde (tracked files from this checkout, including local edits) --------
ver=$(dpkg-parsechangelog -l "$pkgdir/wfde/debian/changelog" -S Version)
echo "== wfde $ver"
rm -rf "$build/wfde-$ver" "$build"/wfde_*
mkdir "$build/wfde-$ver"
git config --global --add safe.directory /src
(cd /src && git ls-files -z --cached |
    xargs -0 sh -c 'for f; do [ -e "$f" ] && printf "%s\0" "$f"; done' sh |
    tar --null -T - -cf -) | tar -C "$build/wfde-$ver" -xf -
rm -rf "$build/wfde-$ver/debian"
cp -r "$pkgdir/wfde/debian" "$build/wfde-$ver/"
find "$build/wfde-$ver" -exec touch -h -d @0 {} +
build_tree "$build/wfde-$ver"

echo
echo "Packages in packaging/ubuntu/out:"
ls "$out"/labwc-wfde_*.deb "$out"/swayidle_*.deb "$out"/wfde_*.deb
