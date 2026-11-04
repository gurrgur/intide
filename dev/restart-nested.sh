#!/bin/sh
# (Re)start the nested test session in the background. Log: dev/nested.log
repo="$(cd "$(dirname "$0")/.." && pwd)"
pidfile="$repo/dev/.nested.pid"
if [ -f "$pidfile" ]; then
    kill -- -"$(cat "$pidfile")" 2>/dev/null
    sleep 1
fi
WAYLAND_DISPLAY="${PARENT_WAYLAND_DISPLAY:-wayland-1}" setsid "$repo/dev/run-nested.sh" > "$repo/dev/nested.log" 2>&1 &
echo $! > "$pidfile"
