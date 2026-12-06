"""Idle-only inhibition through logind and, on Wayfire, its socket.

With a Config the user's choice persists ("power.caffeine"): it is saved on
every toggle and re-applied when the shell starts, so Caffeine survives session
restarts and reboots.
"""

import json
import os
import socket
import struct

from gi.repository import Gio, GLib, GObject

from wfde.common.ipc import IPCError, Wayfire, _pack, _recv_exact, _socket_path


PREFERENCE = "power.caffeine"
RESTORE_ATTEMPTS = 5      # the compositor or logind may not answer yet at login
RESTORE_INTERVAL = 2      # seconds between attempts


class Caffeine(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    def __init__(self, config=None):
        super().__init__()
        self._labwc = os.environ.get("WFDE_COMPOSITOR") == "labwc"
        self._config = config
        self._socket = None
        self._fd = None
        self._watches = []
        self._restore_id = 0
        self._restore_left = 0
        self.error = None

    @property
    def enabled(self):
        return self._fd is not None and bool(self._watches) and (self._labwc or self._socket is not None)

    def _acquire_logind(self):
        bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        reply, fds = bus.call_with_unix_fd_list_sync(
            "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
            "Inhibit", GLib.Variant("(ssss)", ("idle", "wfde", "Caffeine", "block")),
            GLib.VariantType.new("(h)"), Gio.DBusCallFlags.NONE, 2000, None, None)
        self._fd = fds.get(reply.unpack()[0])
        os.set_inheritable(self._fd, False)

    def set_enabled(self, on):
        """The user's choice: applied, and remembered when it took effect."""
        self._cancel_restore()
        self._apply(on)
        if self._config is not None and self.enabled == on:
            self._config.set(PREFERENCE, on)

    def restore(self):
        """Turn Caffeine back on if the user left it on, retrying for a while."""
        if self._config is None or not self._config.lookup(PREFERENCE, False):
            return
        self._cancel_restore()
        self._restore_left = RESTORE_ATTEMPTS
        self._try_restore()

    def _try_restore(self):
        self._restore_id = 0
        if self.enabled or not self._config.lookup(PREFERENCE, False):
            return GLib.SOURCE_REMOVE
        self._apply(True)
        self._restore_left -= 1
        if not self.enabled and self._restore_left > 0:
            self._restore_id = GLib.timeout_add_seconds(RESTORE_INTERVAL, self._try_restore)
        return GLib.SOURCE_REMOVE

    def _cancel_restore(self):
        if self._restore_id:
            GLib.source_remove(self._restore_id)
            self._restore_id = 0

    def _apply(self, on):
        if on == self.enabled:
            return
        self.error = None
        if on:
            try:
                if not self._labwc and not Wayfire.get().supports("inhibit-idle"):
                    raise IPCError("native screen idle inhibition is unsupported by this backend")
                self._acquire_logind()
                if not self._labwc:
                    self._acquire_wayfire()
                handles = [self._fd]
                if self._socket is not None:
                    handles.append(self._socket.fileno())
                for fd in handles:
                    self._watches.append(GLib.io_add_watch(
                        fd, GLib.PRIORITY_DEFAULT, GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR,
                        self._lost))
            except (GLib.Error, OSError, IPCError, ValueError) as e:
                self._release()
                self.error = f"Caffeine unavailable: {e}"
        else:
            self._release()
        self.emit("changed")

    def _acquire_wayfire(self):
        self._socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._socket.settimeout(2)
        self._socket.connect(_socket_path())
        self._socket.sendall(_pack({"method": "wfde/inhibit-idle", "data": {"enabled": True}}))
        (size,) = struct.unpack("<I", _recv_exact(self._socket, 4))
        if size > 65536:
            raise IPCError("Invalid inhibitor reply")
        reply = json.loads(_recv_exact(self._socket, size))
        if not isinstance(reply, dict) or reply.get("result") != "ok":
            raise IPCError("Wayfire idle inhibitor unavailable; updated wfde plugin required")
        self._socket.setblocking(False)

    def _lost(self, *_):
        self._release()
        self.error = "Caffeine stopped: inhibitor connection lost"
        self.emit("changed")
        # Still wanted, e.g. after a compositor restart: get it back if possible.
        if self._config is not None and self._config.lookup(PREFERENCE, False):
            self._cancel_restore()
            self._restore_left = RESTORE_ATTEMPTS
            self._restore_id = GLib.timeout_add_seconds(RESTORE_INTERVAL, self._try_restore)
        return False

    def _release(self):
        for watch in self._watches:
            GLib.source_remove(watch)
        self._watches.clear()
        if self._socket is not None:
            self._socket.close()  # Compositor drops this client's RAII inhibitor.
            self._socket = None
        if self._fd is not None:
            os.close(self._fd)
            self._fd = None

    def close(self):
        """Shell shutdown: release the inhibitor, keep the user's choice."""
        self._cancel_restore()
        self._release()
        self.error = None
        self.emit("changed")
