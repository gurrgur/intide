#!/bin/bash
# Builds the intide .debs natively on this Ubuntu 26.04 host (no container):
#   cd packaging/ubuntu && ./build-local.sh                  # build; reuse up-to-date labwc/swayidle
#   ./build-local.sh --rebuild                               # rebuild labwc-intide and swayidle anyway
#   ./build-local.sh --install-deps                          # sudo apt-get build-dep missing deps first
#   ./build-local.sh --install                               # sudo apt install the built packages
#   ./build-local.sh --all                                   # --install-deps --rebuild --install
# Same steps as build-in-container.sh, but nothing outside packaging/ubuntu/local
# is touched unless --install-deps or --install is given. Packages land in
# local/out, which is also a flat apt repository.
set -Eeuo pipefail
# Some helper checks fail without a message; always say where the build stopped.
trap 'echo "build-local.sh: FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

rebuild=0
install_deps=0
install=0
for arg in "$@"; do
    case $arg in
        --rebuild) rebuild=1 ;;
        --install-deps) install_deps=1 ;;
        --install) install=1 ;;
        --all) rebuild=1 install_deps=1 install=1 ;;
        -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
        *) echo "unknown argument: $arg" >&2; exit 2 ;;
    esac
done

pkgdir=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$pkgdir/../.." && pwd)
localdir=${INTIDE_LOCAL_DIR:-$pkgdir/local}
build=$localdir/build
out=$localdir/out
cache=$localdir/cache
mkdir -p "$build" "$out" "$cache"
source "$pkgdir/lib.sh"

# One build at a time: a second run would delete the first one's source trees.
exec 9>"$localdir/.lock"
if ! flock -n 9; then
    echo "another build-local.sh is already running (lock: $localdir/.lock)" >&2
    exit 1
fi

arch=$(dpkg --print-architecture)
. /etc/os-release
if [ "${VERSION_ID:-}" != 26.04 ] || [ "$arch" != amd64 ]; then
    echo "warning: packages target Ubuntu 26.04 amd64; this host is ${PRETTY_NAME:-unknown} $arch" >&2
fi

# --- host tooling and build dependencies -----------------------------------
missing=()
for tool in dpkg-buildpackage dpkg-checkbuilddeps dpkg-parsechangelog dpkg-scanpackages \
            fakeroot curl git xz bzip2 gcc make; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if [ "${#missing[@]}" != 0 ]; then
    echo "missing tools: ${missing[*]}" >&2
    echo "install with: sudo apt-get install --no-install-recommends build-essential ca-certificates curl devscripts dpkg-dev fakeroot git xz-utils bzip2" >&2
    exit 1
fi

check_deps() {
    local dir=$1 unmet
    if unmet=$(cd "$dir" && dpkg-checkbuilddeps 2>&1); then
        return 0
    fi
    if [ "$install_deps" = 1 ]; then
        echo "== installing build dependencies for ${dir##*/}"
        sudo apt-get build-dep -y --no-install-recommends "$dir"
    else
        echo "$unmet" >&2
        echo "install with: sudo apt-get build-dep --no-install-recommends $dir" >&2
        echo "(or rerun with --install-deps; universe must be enabled)" >&2
        return 1
    fi
}

# labwc-intide follows packaging/arch-labwc/PKGBUILD automatically (lib.sh). A
# built package is reused only if it came from exactly the current inputs.
labwc_ver=$(labwc_version "$src")
swayidle_ver=$(dpkg-parsechangelog -l "$pkgdir/swayidle/debian/changelog" -S Version)
labwc_hash=$(inputs_hash "$src" $(labwc_inputs "$src"))
swayidle_hash=$(inputs_hash "$src" $(swayidle_inputs))
need_labwc=1 need_swayidle=1
if [ "$rebuild" = 0 ] && can_reuse "$out" labwc-intide "${labwc_ver#*:}" "$labwc_hash"; then need_labwc=0; fi
if [ "$rebuild" = 0 ] && can_reuse "$out" swayidle "${swayidle_ver#*:}" "$swayidle_hash"; then need_swayidle=0; fi

# Check everything up front so a missing dependency does not surface mid-build.
deps_ok=1
[ "$need_labwc" = 0 ] || check_deps "$pkgdir/labwc" || deps_ok=0
[ "$need_swayidle" = 0 ] || check_deps "$pkgdir/swayidle" || deps_ok=0
check_deps "$pkgdir/intide" || deps_ok=0
[ "$deps_ok" = 1 ] || exit 1

# Seed the local cache from the container cache when it is readable
# (it may be owned by a rootless-podman subuid). Checksums are re-verified.
if [ -d "$pkgdir/cache" ]; then
    for f in "$pkgdir/cache"/*; do
        [ -f "$f" ] && [ -r "$f" ] && [ ! -e "$cache/${f##*/}" ] && cp "$f" "$cache/" || true
    done
fi

# --- build ------------------------------------------------------------------
# Build with a clean environment so the running desktop session (WAYLAND_DISPLAY,
# XDG_*, DBUS_*, ...) cannot leak into package tests.
clean_env=(env -i
    PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
    HOME="$HOME" LANG=C.UTF-8 TMPDIR="${TMPDIR:-/tmp}"
    DEBFULLNAME=gurrgur DEBEMAIL=marcus.gursch@gmail.com
    DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:-parallel=$(nproc)}")

reindex() {
    (cd "$out" && dpkg-scanpackages --multiversion . > Packages 2>/dev/null && gzip -kf Packages)
}

build_tree() {
    local dir=$1 name ver artifact orig
    (cd "$dir" && "${clean_env[@]}" dpkg-buildpackage -us -uc)
    name=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Source)
    ver=$(dpkg-parsechangelog -l "$dir/debian/changelog" -S Version)
    ver=${ver#*:}
    artifact="$build/${name}_${ver}_${arch}.deb"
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

if [ "$need_labwc" = 0 ]; then
    echo "== labwc-intide $labwc_ver already built from the current sources"
else
    echo "== labwc-intide $labwc_ver"
    rm -rf "$build/labwc-intide-${labwc_ver%-*}"
    bash "$pkgdir/prepare-labwc.sh" "$src" "$build" "$cache"
    build_tree "$build/labwc-intide-${labwc_ver%-*}"
    echo "$labwc_hash" > "$out/labwc-intide_${labwc_ver#*:}.inputs"
fi

# Ubuntu's swayidle 1.9.0 lacks the logind bus-processing fix required by Intide.
if [ "$need_swayidle" = 0 ]; then
    echo "== swayidle $swayidle_ver already built from the current sources"
else
    echo "== swayidle $swayidle_ver"
    rm -rf "$build/swayidle-1.9.1"
    bash "$pkgdir/prepare-swayidle.sh" "$src" "$build" "$cache"
    build_tree "$build/swayidle-1.9.1"
    echo "$swayidle_hash" > "$out/swayidle_${swayidle_ver#*:}.inputs"
fi

# Intide: native source package from tracked files of this checkout, including local edits.
ver=$(dpkg-parsechangelog -l "$pkgdir/intide/debian/changelog" -S Version)
echo "== intide $ver"
rm -rf "$build/intide-$ver" "$build"/intide_*
mkdir "$build/intide-$ver"
(cd "$src" && git ls-files -z --cached |
    xargs -0 sh -c 'for f; do [ -e "$f" ] && printf "%s\0" "$f"; done' sh |
    tar --null -T - -cf -) | tar -C "$build/intide-$ver" -xf -
rm -rf "$build/intide-$ver/debian"
cp -r "$pkgdir/intide/debian" "$build/intide-$ver/"
find "$build/intide-$ver" -exec touch -h -d @0 {} +
build_tree "$build/intide-$ver"

debs=("$out/labwc-intide_${labwc_ver#*:}_$arch.deb"
      "$out/swayidle_${swayidle_ver#*:}_$arch.deb"
      "$out/intide_${ver#*:}_$arch.deb")
echo
echo "Packages in ${out#"$src"/}:"
ls "${debs[@]}"

if [ "$install" = 1 ]; then
    # Install exactly the current versions (never a wildcard over old builds), together,
    # so apt resolves Ubuntu dependencies. --reinstall picks up rebuilt same-version
    # packages. apt asks for confirmation: labwc-intide replaces Ubuntu's stock labwc.
    echo
    if pgrep -x labwc >/dev/null; then
        echo "note: labwc is running; log out and back in after installing to use the new compositor."
    fi
    echo "== installing ${debs[*]##*/}"
    sudo apt-get install --reinstall "${debs[@]}"
fi
