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
import select
import shutil
import subprocess
import time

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
        "capabilities-changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    capabilities = dict.fromkeys((
        "window-list", "window-actions", "output-membership", "parent-filtering",
        "show-desktop", "workspace-membership", "window-geometry", "focused-output",
        "minimize-hints", "task-preview", "taskview", "configure-outputs",
        "pick-view", "trigger", "inhibit-idle", "exit"), True)

    @classmethod
    def supports(cls, name):
        return cls.capabilities.get(name, False)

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


class Labwc(Wayfire):
    """One native Wayland connection, shared by requests and GLib events.

    Requests are never replayed. Reconnect explicitly creates a fresh helper and
    handshake. Window IDs belong to one helper lifetime.
    """

    capabilities = {name: name in {
        "window-list", "window-actions", "output-membership", "parent-filtering",
        "show-desktop",
    } for name in Wayfire.capabilities}
    _instance = None
    _METHODS = {"window-rules/list-views", "wfde/activate", "wfde/minimize",
                "wfde/toggle", "window-rules/close-view", "wfde/show-desktop", "wfde/overview-toggle"}

    def __init__(self, timeout=None):
        super().__init__(timeout)
        self._process = None
        self._dead = False
        self._ready = False
        self._seq = 0
        self._pending = []
        self._replies = {}
        self._watching = False
        self._events = None
        self._idle = 0
        self._sync_seq = None
        self._known_views = {}
        self._watch_generation = 0
        self._overview = False
        self._overview_enabled = False
        self._resume_watch = False
        self._disconnect_notified = False

    def supports(self, name):
        if name in ("overview", "taskview"):
            if not os.environ.get("WAYLAND_DISPLAY") or self._dead:
                return False
            try:
                self._start()
            except IPCError:
                return False
            return self.ready and self._overview and (name == "overview" or self._overview_enabled)
        return self.capabilities.get(name, False)

    def reconnect(self):
        """Explicit fresh handshake; no pending action or old handle survives."""
        if not self._dead:
            self._start()
            return
        watching, events = self._resume_watch, self._events
        self._process = None
        self._ev_buf = b""
        self._replies.clear()
        self._sync_seq = None
        self._dead = False
        self._start()
        if watching:
            self.watch(events)
            self._pending.append({"event": "output-layout-changed"})
            self._schedule_events()

    @property
    def available(self):
        if self._process is not None and self._process.poll() is not None:
            self._disconnect()
        return bool(os.environ.get("WAYLAND_DISPLAY")) and not self._dead

    @property
    def ready(self):
        return self._ready and self.available

    def _start(self):
        if self._dead:
            raise IPCError("labwc helper disconnected; create a new backend client")
        if self._process is not None:
            return
        try:
            from wfde.common._native_paths import LABWC_HELPER
        except ImportError:
            LABWC_HELPER = shutil.which("wfde-labwc-helper") or "/usr/lib/wfde/wfde-labwc-helper"
        helper = os.environ.get("WFDE_LABWC_HELPER", LABWC_HELPER)
        try:
            self._process = subprocess.Popen([helper], stdin=subprocess.PIPE,
                                             stdout=subprocess.PIPE, bufsize=0)
            os.set_blocking(self._process.stdout.fileno(), False)
            self._wait(lambda: self._ready)
        except (OSError, IPCError) as error:
            self._disconnect()
            raise IPCError(f"cannot start labwc helper: {error}") from error
        self._ev_watch = GLib.io_add_watch(
            self._process.stdout.fileno(), GLib.PRIORITY_DEFAULT,
            GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, self._on_readable)

    def _disconnect(self):
        if self._dead:
            return
        self._dead = True
        self._ready = False
        self._overview = self._overview_enabled = False
        resume_watch = self._resume_watch or self._watching
        self.unwatch()
        self._resume_watch = resume_watch
        self._known_views.clear()
        if self._ev_watch:
            GLib.source_remove(self._ev_watch)
            self._ev_watch = 0
        if self._idle:
            GLib.source_remove(self._idle)
            self._idle = 0
        if self._process is not None:
            self._process.stdin.close()
            self._process.stdout.close()
            if self._process.poll() is None:
                self._process.terminate()
            try:
                self._process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self._process.kill()
                self._process.wait()
        if not self._disconnect_notified:
            self._disconnect_notified = True
            self.emit("capabilities-changed")
            self.emit("disconnected")

    def close(self):
        self._disconnect()

    def _read_lines(self):
        try:
            chunk = os.read(self._process.stdout.fileno(), 65536)
        except BlockingIOError:
            return
        if not chunk:
            self._disconnect()
            raise IPCError("labwc helper disconnected")
        self._ev_buf += chunk
        while b"\n" in self._ev_buf:
            line, self._ev_buf = self._ev_buf.split(b"\n", 1)
            try:
                msg = json.loads(line)
                if not isinstance(msg, dict):
                    raise ValueError("expected object")
            except ValueError as error:
                self._disconnect()
                raise IPCError("invalid labwc helper reply") from error
            if msg.get("event") == "disconnected":
                self._disconnect()
                raise IPCError("Wayland compositor disconnected")
            if msg.get("event") == "capabilities-changed":
                self._overview = msg.get("overview") is True
                self._overview_enabled = msg.get("overview-enabled") is True
                self.emit("capabilities-changed")
            elif msg.get("ready"):
                self._ready = True
                self._disconnect_notified = False
                self.emit("capabilities-changed")
            elif "seq" in msg:
                if msg["seq"] == self._sync_seq and "error" not in msg:
                    # The reply is an ordering barrier: discard older events,
                    # reconcile the snapshot, retain events after the reply.
                    current = {v["id"]: v for v in msg["result"]}
                    self._pending = [
                        {"event": "view-unmapped", "view": v}
                        for wid, v in self._known_views.items() if wid not in current
                    ] + [{"event": "view-mapped", "view": v} for v in current.values()]
                    self._sync_seq = None
                self._replies[msg["seq"]] = msg
            elif msg.get("event") and self._watching and self._sync_seq is None:
                self._pending.append(msg)
        if len(self._ev_buf) > 8 * 1024 * 1024:
            self._disconnect()
            raise IPCError("labwc helper reply too large")
        self._schedule_events()

    def _wait(self, predicate):
        deadline = time.monotonic() + (self._timeout if self._timeout is not None else 5)
        while not predicate():
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self._process.stdout], [], [], max(0, remaining))[0]:
                self._disconnect()
                raise IPCError("labwc helper timed out (request not replayed)")
            self._read_lines()

    def call(self, method, data=None, *, retry=True):
        # retry is intentionally ignored: a Wayland action must never be replayed.
        if method == "window-rules/list-outputs":
            if self._dead:
                raise IPCError("labwc helper disconnected")
            return self._outputs()
        if method not in self._METHODS:
            raise IPCError(f"labwc does not support {method}")
        self._start()
        self._seq += 1
        seq = self._seq
        try:
            body = json.dumps({"seq": seq, "method": method, "data": data or {}}).encode() + b"\n"
            if len(body) > 65535:
                raise IPCError("labwc request too large")
            self._process.stdin.write(body)
            self._wait(lambda: seq in self._replies)
        except OSError as error:
            self._disconnect()
            raise IPCError(f"labwc helper write failed: {error}") from error
        reply = self._replies.pop(seq)
        if "error" in reply:
            raise IPCError(reply["error"])
        result = reply.get("result")
        if method == "window-rules/list-views":
            self._known_views = {v["id"]: v for v in result}
        return result

    @staticmethod
    def _outputs():
        try:
            result = subprocess.run(["wlr-randr", "--json"], capture_output=True,
                                    text=True, timeout=5, check=True)
            outputs = json.loads(result.stdout)
            if not isinstance(outputs, list):
                raise ValueError("expected output list")
            return outputs
        except (OSError, subprocess.SubprocessError, ValueError) as error:
            raise IPCError(f"cannot enumerate labwc outputs: {error}") from error

    def watch(self, events=None):
        if self._watching:
            return
        self._start()
        self._events = set(events) if events is not None else None
        self._watching = True
        self._resume_watch = True
        self._watch_generation += 1
        self._sync_seq = self._seq + 1
        try:
            self.call("window-rules/list-views")
        except (IPCError, OSError):
            resume_watch = self._resume_watch
            self.unwatch()
            # A failed connection during the snapshot must not turn a requested
            # subscription into an explicit unwatch. Retry on the next handshake.
            if self._dead:
                self._resume_watch = resume_watch
            raise
        finally:
            self._sync_seq = None
        self._schedule_events()

    def unwatch(self):
        self._resume_watch = False
        self._watching = False
        self._watch_generation += 1
        self._pending.clear()
        if self._idle:
            GLib.source_remove(self._idle)
            self._idle = 0

    def _schedule_events(self):
        if self._watching and self._pending and not self._idle:
            self._idle = GLib.idle_add(self._emit_pending)

    def _emit_pending(self):
        self._idle = 0
        pending, self._pending = self._pending, []
        generation = self._watch_generation
        for msg in pending:
            if self._dead or not self._watching or generation != self._watch_generation:
                break
            view = msg.get("view")
            if view:
                if msg["event"] == "view-unmapped":
                    self._known_views.pop(view["id"], None)
                else:
                    self._known_views[view["id"]] = view
            if self._events is None or msg["event"] in self._events:
                self.emit("event", msg["event"], msg)
        return False

    def _on_readable(self, fd, cond):
        try:
            self._read_lines()
        except (OSError, IPCError) as error:
            print(f"wfde: labwc event connection failed: {error}")
            self._disconnect()
            return False
        return not self._dead


# Keep the legacy transport explicit for compatibility checks under either session.
WayfireIPC = Wayfire

# Compatibility import used throughout the shell and settings.
if os.environ.get("WFDE_COMPOSITOR", "wayfire") == "labwc":
    Wayfire = Labwc
