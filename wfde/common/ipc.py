"""Wayfire IPC client.

Wire format: 4-byte little-endian length, then a JSON object. Requests are
{"method": ..., "data": {...}}; replies and events come back the same way.

Requests use their own blocking connection (Wayfire answers immediately).
Events use a second connection read from the GLib main loop, so replies and
events never interleave.
"""

import json
import os
import socket
import struct

from gi.repository import GLib, GObject

EVENTS = [
    "view-mapped", "view-unmapped", "view-title-changed", "view-app-id-changed",
    "view-focused", "view-minimized", "view-set-output", "view-workspace-changed",
    "view-wset-changed", "view-geometry-changed", "view-fullscreen",
    "output-added", "output-removed", "output-wset-changed", "wset-workspace-changed",
    "output-layout-changed", "plugin-activation-state-changed",
    "wfde-action#",
]


class IPCError(Exception):
    pass


def _socket_path():
    path = os.environ.get("WAYFIRE_SOCKET")
    if not path:
        raise IPCError("WAYFIRE_SOCKET is not set (is the ipc plugin loaded?)")
    return path


def _recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise IPCError("wayfire closed the IPC connection")
        buf += chunk
    return bytes(buf)


def _pack(obj):
    body = json.dumps(obj).encode()
    return struct.pack("<I", len(body)) + body


class Wayfire(GObject.Object):
    """Shared IPC connection. Emits "event" (name, data) for watched events."""

    __gsignals__ = {
        "event": (GObject.SignalFlags.RUN_FIRST, None, (str, object)),
        "disconnected": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self, timeout=None):
        super().__init__()
        self._timeout = timeout
        self._req = None
        self._ev = None
        self._ev_buf = b""
        self._ev_watch = 0

    @property
    def available(self):
        return bool(os.environ.get("WAYFIRE_SOCKET"))

    # ---- requests ----------------------------------------------------

    def _connect_req(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(self._timeout)
        s.connect(_socket_path())
        self._req = s

    def call(self, method, data=None, *, retry=True):
        """Call an IPC method; disable retry for connection-owned transactions."""
        for attempt in ((0, 1) if retry else (0,)):
            try:
                if self._req is None:
                    self._connect_req()
                self._req.sendall(_pack({"method": method, "data": data or {}}))
                (n,) = struct.unpack("<I", _recv_exact(self._req, 4))
                reply = json.loads(_recv_exact(self._req, n))
                break
            except ValueError as error:
                self.close()
                raise IPCError("Invalid JSON IPC reply") from error
            except (OSError, IPCError):
                self.close()
                if attempt or not retry:
                    raise
        if isinstance(reply, dict) and (reply.get("result") == "error"
                                        or ("error" in reply and "result" not in reply)):
            raise IPCError(reply.get("error", "unknown error"))
        return reply

    def close(self):
        """Close a request-only client (also releases connection-owned previews)."""
        if self._req is not None:
            self._req.close()
            self._req = None

    def try_call(self, method, data=None, default=None):
        try:
            return self.call(method, data)
        except (IPCError, OSError) as e:
            print(f"wfde: ipc {method} failed: {e}")
            return default

    # convenience
    def list_views(self):
        return self.try_call("window-rules/list-views", default=[]) or []

    def list_outputs(self):
        return self.try_call("window-rules/list-outputs", default=[]) or []

    def get_option(self, name):
        r = self.try_call("wayfire/get-config-option", {"option": name})
        return r.get("value") if isinstance(r, dict) else None

    # ---- events ------------------------------------------------------

    def watch(self, events=None):
        """Start receiving events on the main loop."""
        if self._ev is not None:
            return
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(_socket_path())
        s.sendall(_pack({"method": "window-rules/events/watch",
                         "data": {"events": events or EVENTS}}))
        (n,) = struct.unpack("<I", _recv_exact(s, 4))
        _recv_exact(s, n)  # the "ok" reply
        s.setblocking(False)
        self._ev = s
        self._ev_watch = GLib.io_add_watch(s.fileno(), GLib.PRIORITY_DEFAULT,
                                           GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR,
                                           self._on_readable)

    def unwatch(self):
        """Stop receiving events and close the event connection."""
        if self._ev is None:
            return
        if self._ev_watch:
            GLib.source_remove(self._ev_watch)
            self._ev_watch = 0
        self._ev.close()
        self._ev = None
        self._ev_buf = b""

    def _on_readable(self, fd, cond):
        try:
            data = self._ev.recv(1 << 16)
        except BlockingIOError:
            return True
        except OSError:
            data = b""
        if not data:
            self._ev.close()
            self._ev = None
            self._ev_watch = 0
            self.emit("disconnected")
            return False
        self._ev_buf += data
        while len(self._ev_buf) >= 4:
            (n,) = struct.unpack("<I", self._ev_buf[:4])
            if len(self._ev_buf) < 4 + n:
                break
            body, self._ev_buf = self._ev_buf[4:4 + n], self._ev_buf[4 + n:]
            try:
                msg = json.loads(body)
            except ValueError:
                continue
            name = msg.get("event")
            if name:
                try:
                    self.emit("event", name, msg)
                except Exception as e:  # never kill the watch
                    print(f"wfde: event handler for {name} failed: {e}")
        return True
