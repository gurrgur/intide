#!/bin/sh
# Headless check: a window that loses the keyboard to a layer-shell surface or
# the overview is told that it is not activated, and is again afterwards.
# Usage: ./smoke-unfocused-view.sh [labwc binary]   (default: /usr/bin/labwc)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
labwc=${1:-/usr/bin/labwc}
pid=
work=$(mktemp -d)
# Wayland socket paths are limited to 108 bytes: keep the runtime dir short.
runtime=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/ufv.XXXX")
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null; rm -rf "$work" "$runtime"' EXIT

protocols=$(pkg-config --variable=pkgdatadir wayland-protocols)
fork=$here/../../labwc
wlr=$fork/subprojects/wlroots/protocol
for spec in "xdg-shell:$protocols/stable/xdg-shell/xdg-shell.xml" \
            "layer-shell:$wlr/wlr-layer-shell-unstable-v1.xml" \
            "foreign:$wlr/wlr-foreign-toplevel-management-unstable-v1.xml" \
            "overview:$fork/protocols/intide-overview-v1.xml" \
            "virtual-keyboard:$wlr/virtual-keyboard-unstable-v1.xml"; do
    wayland-scanner client-header "${spec#*:}" "$work/${spec%%:*}.h"
    wayland-scanner private-code "${spec#*:}" "$work/${spec%%:*}.c"
done
cc -std=gnu11 -Wall -Wno-unused-parameter -I"$work" "$here/smoke-unfocused-view.c" \
    "$work"/*.c $(pkg-config --libs wayland-client xkbcommon) -o "$work/unfocused-view"

echo '<labwc_config/>' > "$work/rc.xml"
env -i PATH=/usr/bin HOME="$work" XDG_RUNTIME_DIR="$runtime" WLR_BACKENDS=headless \
    WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 "$labwc" -C "$work" >"$work/labwc.log" 2>&1 &
pid=$!
socket=
for _ in $(seq 50); do
    socket=$(ls "$runtime" | grep -m1 '^wayland-[0-9]*$' || true)
    [ -n "$socket" ] && break
    sleep 0.1
done
[ -n "$socket" ] || { cat "$work/labwc.log" >&2; exit 2; }
env -i XDG_RUNTIME_DIR="$runtime" WAYLAND_DISPLAY="$socket" timeout 20 "$work/unfocused-view"
