#!/bin/sh
# Run wfde inside a nested Wayfire window, with its own session bus.
repo="$(cd "$(dirname "$0")/.." && pwd)"
export WAYFIRE_PLUGIN_PATH="$repo/build/plugin"
export WAYFIRE_PLUGIN_XML_PATH="$repo/plugin/metadata"
export PYTHONPATH="$repo${PYTHONPATH:+:$PYTHONPATH}"
export PATH="$repo/bin:$PATH"
export WFDE_DEV_INI="$repo/dev/nested.ini"
export XDG_CURRENT_DESKTOP=wfde
# Use the source tree even when run from inside an installed wfde session.
unset WFDE_DATA_DIR WFDE_WAYFIRE_CONFIG
export XDG_DATA_DIRS="$repo/dev/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec dbus-run-session -- wayfire -c "$repo/dev/nested.ini" "$@"
