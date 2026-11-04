# source me: points WAYLAND_DISPLAY/WAYFIRE_SOCKET at the newest nested session
sock=$(ls -t "$XDG_RUNTIME_DIR"/wayfire-wayland-*-.socket | head -1)
export WAYFIRE_SOCKET="$sock"
n=$(basename "$sock" | cut -d- -f3)
export WAYLAND_DISPLAY="wayland-$n"
# session bus of the nested session (from the wayfire process)
wpid=$(pgrep -n -x wayfire)
for p in $(pgrep -x wayfire); do
    if tr '\0' '\n' < /proc/$p/environ 2>/dev/null | grep -q "^WFDE_DEV_INI="; then wpid=$p; fi
done
export DBUS_SESSION_BUS_ADDRESS=$(tr '\0' '\n' < /proc/$wpid/environ | sed -n 's/^DBUS_SESSION_BUS_ADDRESS=//p')
