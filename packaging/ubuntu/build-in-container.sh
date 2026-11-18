#!/bin/bash
# Runs inside an ubuntu:26.04 container (see build.sh). Builds, in order:
#   wlroots 0.20  - Debian's package, rebuilt (Ubuntu 26.04 only has 0.19)
#   wf-config 0.11, wayfire 0.11 - backports (Ubuntu 26.04 has 0.10)
#   wfde          - from /src
# Each result goes into /out, which doubles as a flat apt repository so the
# next package can build against the previous ones.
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
mkdir -p "$build"

finish() { chown -R "${HOST_UID:-0}:${HOST_GID:-0}" /out /cache 2>/dev/null || true; }
trap finish EXIT

# --- toolchain and local repository -----------------------------------------
sed -i 's/^Components: main.*/Components: main universe/' /etc/apt/sources.list.d/ubuntu.sources
apt-get update -q
apt-get install -y -q --no-install-recommends \
    build-essential ca-certificates curl devscripts dpkg-dev equivs fakeroot git xz-utils bzip2

reindex() {
    (cd /out && dpkg-scanpackages --multiversion . > Packages 2>/dev/null && gzip -kf Packages)
    apt-get update -q
}
echo "deb [trusted=yes] file:/out ./" > /etc/apt/sources.list.d/wfde-local.list
reindex

# fetch FILE SHA256 URL... -> /cache/FILE, verified
fetch() {
    local file=$1 sum=$2; shift 2
    if ! [ -f "/cache/$file" ] || ! echo "$sum  /cache/$file" | sha256sum -c --status; then
        local url ok=0
        for url in "$@"; do
            curl -fL --retry 5 --retry-all-errors -o "/cache/$file.part" "$url" && { ok=1; break; }
        done
        if [ "$ok" = 0 ]; then
            echo "could not download $file; put it into packaging/ubuntu/cache/ by hand" >&2
            exit 1
        fi
        mv "/cache/$file.part" "/cache/$file"
        echo "$sum  /cache/$file" | sha256sum -c
    fi
    cp "/cache/$file" "$build/"
}

built() {  # built BINARY VERSION: is this binary package already in /out?
    [ "$rebuild" = 0 ] && compgen -G "/out/${1}_${2#*:}_*.deb" >/dev/null
}

# build_tree DIR: install build deps, build source + binary packages, publish
build_tree() {
    local dir=$1
    apt-get build-dep -y -q --no-install-recommends "$dir"
    (cd "$dir" && dpkg-buildpackage -us -uc)
    local name ver
    name=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Source)
    ver=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Version)
    ver=${ver#*:}
    if [[ $ver == *-* ]]; then
        cp "$build/${name}_${ver%-*}".orig.* /out/
    fi
    cp "$build/${name}_${ver}"[._]* "$build"/*_"${ver}"_*.deb /out/
    reindex
}

# --- wlroots 0.20 (Debian sid) -----------------------------------------------
wlroots_ver=0.20.2-1
wlroots_bpo=0.20.2-1~wfde26.04.2
if built libwlroots-0.20 "$wlroots_bpo"; then
    echo "== wlroots $wlroots_bpo already built"
else
    echo "== wlroots $wlroots_bpo"
    pool=https://deb.debian.org/debian/pool/main/w/wlroots
    snap=https://snapshot.debian.org/file
    fetch wlroots_$wlroots_ver.dsc 701724553333c63d84b7de3c2e14e89f23d2ba599bd496e383c884342d4f48fd \
        $pool/wlroots_$wlroots_ver.dsc $snap/95aa5fcb306efcc21e65a374f793f77f3e100682
    fetch wlroots_0.20.2.orig.tar.bz2 20c37b521dc3054b6e9627b79bdd45fc716db9ebc58bdf97e57e84d04b04610f \
        $pool/wlroots_0.20.2.orig.tar.bz2 $snap/449976e98d2a86e14846695dd0bfd27922428b29
    fetch wlroots_$wlroots_ver.debian.tar.xz 11f69f7830e99923e78590eb7ba7c31167d7b22b5a7fb9755f7efe88d763b138 \
        $pool/wlroots_$wlroots_ver.debian.tar.xz $snap/1a41d839b45f388e1066673f92f951147fcdbe55
    rm -rf "$build/wlroots-0.20.2"
    (cd "$build" && dpkg-source -x wlroots_$wlroots_ver.dsc)
    patch=/src/packaging/wlroots-wfde/0001-drm-add-independent-cursor-updates.patch
    patches=$build/wlroots-0.20.2/debian/patches
    mkdir -p "$patches"
    cp "$patch" "$patches/"
    basename "$patch" >> "$patches/series"
    (cd "$build/wlroots-0.20.2" &&
        dch -b -v "$wlroots_bpo" -D resolute --force-distribution "Add opt-in independent DRM cursor updates.")
    build_tree "$build/wlroots-0.20.2"
fi

# --- wf-config / wayfire 0.11 (upstream tarballs + our debian/) -------------
backport() {  # backport NAME BINARY UPSTREAM_VERSION SHA256 URL
    local name=$1 bin=$2 upver=$3 sum=$4 url=$5 ver
    ver=$(dpkg-parsechangelog -l "$pkgdir/$name/debian/changelog" -S Version)
    if built "$bin" "$ver"; then
        echo "== $name $ver already built"
        return
    fi
    echo "== $name $ver"
    fetch "${name}_$upver.orig.tar.xz" "$sum" "$url"
    rm -rf "$build/$name-$upver"
    tar -C "$build" -xf "$build/${name}_$upver.orig.tar.xz"
    cp -r "$pkgdir/$name/debian" "$build/$name-$upver/"
    # Patches shared with the Arch packages (packaging/patches/NAME), applied with quilt.
    if compgen -G "/src/packaging/patches/$name/*.patch" >/dev/null; then
        mkdir -p "$build/$name-$upver/debian/patches"
        for patch in /src/packaging/patches/"$name"/*.patch; do
            cp "$patch" "$build/$name-$upver/debian/patches/"
            basename "$patch" >> "$build/$name-$upver/debian/patches/series"
        done
    fi
    build_tree "$build/$name-$upver"
}
backport wf-config libwf-config1 0.11.0 b7721326ade8d42b25ecd2d572e5deb853b1327672608472854c6473bc8d2514 \
    https://github.com/WayfireWM/wf-config/releases/download/v0.11.0/wf-config-0.11.0.tar.xz
backport wayfire wayfire 0.11.0 29dc95468c4f954341c9ecbad889b661eb849bdb96fb47e19c9d6edc8d49640b \
    https://github.com/WayfireWM/wayfire/releases/download/v0.11.0/wayfire-0.11.0.tar.xz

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
build_tree "$build/wfde-$ver"

echo
echo "Packages in packaging/ubuntu/out:"
ls /out/*.deb
