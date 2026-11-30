#!/bin/sh
# Headless check: a window dragged with xdg_toplevel.move keeps keyboard focus.
# Usage: ./smoke-drag-focus.sh [labwc binary]   (default: /usr/bin/labwc)
# Exit 0 when no wl_keyboard.leave reaches the window during the drag.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
labwc=${1:-/usr/bin/labwc}
work=$(mktemp -d)
# Wayland socket paths are limited to 108 bytes: keep the runtime dir short.
runtime=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/dfp.XXXX")
trap 'kill "$pid" 2>/dev/null; rm -rf "$work" "$runtime"' EXIT

protocols=$(pkg-config --variable=pkgdatadir wayland-protocols)
wlr=$(ls -d "$here"/src/wlroots-*/protocol | head -n1)
for spec in "xdg-shell:$protocols/stable/xdg-shell/xdg-shell.xml" \
            "virtual-pointer:$wlr/wlr-virtual-pointer-unstable-v1.xml" \
            "virtual-keyboard:$wlr/virtual-keyboard-unstable-v1.xml"; do
    wayland-scanner client-header "${spec#*:}" "$work/${spec%%:*}.h"
    wayland-scanner private-code "${spec#*:}" "$work/${spec%%:*}.c"
done
cc -std=gnu11 -Wall -Wno-unused-parameter -I"$work" "$here/smoke-drag-focus.c" \
    "$work/xdg-shell.c" "$work/virtual-pointer.c" "$work/virtual-keyboard.c" \
    $(pkg-config --libs wayland-client xkbcommon) -o "$work/drag-focus"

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
env -i XDG_RUNTIME_DIR="$runtime" WAYLAND_DISPLAY="$socket" timeout 20 "$work/drag-focus"
