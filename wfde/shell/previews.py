"""One passive compositor preview across taskbars; GTK click list stays accessible."""

from collections import deque
import threading
import weakref

from gi.repository import GLib, Gio
from wfde.common.ipc import Wayfire, IPCError


class PreviewTransport:
    """Ordered, bounded requests on a dedicated connection, never GTK's IPC socket."""

    def __init__(self):
        self.condition = threading.Condition()
        self.pending = deque()
        self.stopped = False
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def send(self, data):
        with self.condition:
            if self.stopped:
                return
            if len(self.pending) >= 8:
                # Fail closed under churn rather than build an unbounded hover backlog.
                self.pending.clear()
                data = {"action": "hide", "generation": data["generation"]}
            self.pending.append(data)
            self.condition.notify()

    def close(self):
        with self.condition:
            self.stopped = True
            self.pending.clear()
            self.condition.notify()

    def _run(self):
        client = Wayfire(timeout=0.5)
        try:
            while True:
                with self.condition:
                    self.condition.wait_for(lambda: self.pending or self.stopped)
                    if self.stopped:
                        return
                    data = self.pending.popleft()
                try:
                    client.call("wfde/task-preview", data, retry=False)
                except (IPCError, OSError):
                    # Old plugin / unavailable window: preserve grouped-click GTK fallback.
                    client.close()
                    with self.condition:
                        self.pending.clear()
        finally:
            client.close()


class PreviewManager:
    _instance = None
    popovers = weakref.WeakSet()

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self, transport=None, timer=GLib):
        self.transport = transport or PreviewTransport()
        self.timer = timer
        self.button = None
        self.source = 0
        self.generation = 0
        self.sent = False
        self.data = None
        if transport is None:
            Wayfire.get().connect("disconnected", lambda *_: self.cancel())
            app = Gio.Application.get_default()
            if app:
                app.connect("shutdown", lambda *_: self.shutdown())

    def _send(self, action, **data):
        self.generation += 1
        self.transport.send(dict(action=action, generation=self.generation, **data))

    def enter(self, button):
        self.cancel()
        if len(button.group.windows) < 2 or len(button.group.windows) > 64:
            return
        from wfde.shell.surface import FlyoutManager
        if FlyoutManager.current is not None or self.popovers:
            return
        self.button = button
        self.source = self.timer.timeout_add(300, self._show)

    def _show(self):
        self.source = 0
        button = self.button
        if button is None or not button.get_mapped() or not 2 <= len(button.group.windows) <= 64:
            self.cancel()
            return False
        data = button.tasklist.preview_data(button)
        if data is None:
            self.cancel()
            return False
        self._send("show", **data)
        self.data = data
        self.sent = True
        return False

    def reconcile(self):
        if self.button and self.sent:
            data = self.button.tasklist.preview_data(self.button)
            if data == self.data:
                return
            # Native unmap handling removes cards in place, including the last page.
            if (data and data["ids"]
                    and data["ids"] == [i for i in self.data["ids"] if i in data["ids"]]
                    and (set(self.data["ids"]) - set(data["ids"])).isdisjoint(
                        self.button.tasklist.tracker.windows)
                    and {k: v for k, v in data.items() if k != "ids"}
                    == {k: v for k, v in self.data.items() if k != "ids"}):
                self.data = data
            else:
                self.cancel()

    def leave(self, button):
        if self.button is not button:
            return
        if self.source:
            self.timer.source_remove(self.source)
            self.source = 0
        if self.sent:
            self._send("leave")  # compositor bridges the gap and owns card hover
        else:
            self.button = None

    def cancel(self, button=None):
        if button is not None and self.button is not button:
            return
        if self.source:
            self.timer.source_remove(self.source)
            self.source = 0
        if self.sent:
            self._send("hide")
        self.button = None
        self.sent = False
        self.data = None

    def shutdown(self):
        self.cancel()
        self.transport.close()
