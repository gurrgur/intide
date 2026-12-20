"""labwc window-management client.

Talks to intide-labwc-helper over one pipe: newline-delimited JSON requests
({"seq", "method", "data"}) and replies/events, read from the GLib main loop.
"""

import json
import os
import select
import shutil
import subprocess
import time

from gi.repository import GLib, GObject


class IPCError(Exception):
    pass


class Labwc(GObject.Object):
    """One native Wayland connection, shared by requests and GLib events.

    Requests are never replayed. Reconnect explicitly creates a fresh helper and
    handshake. Window IDs belong to one helper lifetime.
    """

    __gsignals__ = {
        "event": (GObject.SignalFlags.RUN_FIRST, None, (str, object)),
        "disconnected": (GObject.SignalFlags.RUN_FIRST, None, ()),
        "capabilities-changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    capabilities = dict.fromkeys((
        "window-list", "window-actions", "output-membership", "parent-filtering",
        "show-desktop"), True)
    _instance = None
    _METHODS = {"window-rules/list-views", "intide/activate", "intide/minimize",
                "intide/toggle", "window-rules/close-view", "intide/show-desktop", "intide/overview-toggle"}

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self, timeout=None):
        super().__init__()
        self._timeout = timeout
        self._ev_buf = b""
        self._ev_watch = 0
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
            from intide.common._native_paths import LABWC_HELPER
        except ImportError:
            LABWC_HELPER = shutil.which("intide-labwc-helper") or "/usr/lib/intide/intide-labwc-helper"
        helper = os.environ.get("INTIDE_LABWC_HELPER", LABWC_HELPER)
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

    def try_call(self, method, data=None, default=None):
        try:
            return self.call(method, data)
        except (IPCError, OSError) as e:
            print(f"intide: ipc {method} failed: {e}")
            return default

    def list_views(self):
        return self.try_call("window-rules/list-views", default=[]) or []

    def list_outputs(self):
        return self.try_call("window-rules/list-outputs", default=[]) or []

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
            print(f"intide: labwc event connection failed: {error}")
            self._disconnect()
            return False
        return not self._dead
