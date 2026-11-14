"""One hover preview across taskbars: native cards or a GTK window list."""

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
        self.missed = lambda generation: None
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def send(self, data):
        with self.condition:
            if self.stopped:
                return
            if data["action"] in ("show", "retarget") and self.pending and self.pending[-1].get("action") == data["action"]:
                self.pending.pop()  # Only the latest hover state matters; never coalesce toggles.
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
                    reply = client.call("wfde/task-preview", data, retry=False)
                    if reply.get("visible") is False:
                        GLib.idle_add(self.missed, data["generation"])
                except (IPCError, OSError):
                    # Unavailable plugin/window: discard requests rather than replay stale previews.
                    client.close()
                    with self.condition:
                        self.pending.clear()
        finally:
            client.close()


class PreviewManager:
    _instance = None
    popovers = weakref.WeakSet()
    SHOW_DELAY = 300    # ms of hover before the first preview opens
    # With a preview open, hovering another taskbar button switches to it (or, for a button
    # without windows, dismisses) only after this delay. Crossing a neighbouring button on
    # the way up to the cards must not replace the preview. Shorter than the compositor's
    # leave grace (wfde.cpp, PREVIEW_LEAVE_GRACE_MS).
    SWITCH_DELAY = 200

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self, transport=None, timer=GLib):
        self.native = transport is not None or Wayfire.get().supports("task-preview")
        self.transport = transport or (PreviewTransport() if self.native else None)
        self.popup = None
        self.timer = timer
        self.button = None
        self.hovered = None
        self.source = 0
        self.pending = None   # button waiting for SWITCH_DELAY
        self.left = False     # "leave" already sent for the current button
        self.generation = 0
        self.sent = False
        self.data = None
        if self.transport is not None:
            self.transport.missed = self._missed
        if transport is None:
            Wayfire.get().connect("disconnected", lambda *_: self.cancel())
            app = Gio.Application.get_default()
            if app:
                app.connect("shutdown", lambda *_: self.shutdown())

    def _send(self, action, **data):
        self.generation += 1
        if self.native:
            self.transport.send(dict(action=action, generation=self.generation, **data))
        elif action in ("show", "retarget", "toggle"):
            if self.popup is None:
                from wfde.shell.windowlist import WindowList
                self.popup = WindowList(self)
            self.popup.show(self.button)
        elif self.popup is not None:
            if action == "leave":
                self.popup.leave_button()
            else:
                self.popup.close()

    def _stop_timer(self):
        if self.source:
            self.timer.source_remove(self.source)
            self.source = 0
        self.pending = None

    def enter(self, button):
        self._stop_timer()
        if self.native and len(button.group.windows) > 64:
            self.cancel()
            return
        from wfde.shell.surface import FlyoutManager
        if FlyoutManager.current is not None or self.popovers:
            self.cancel()
            return
        self.hovered = button
        if self.sent and button is not self.button:
            # Another app's button while a preview is open: switch only if the pointer stays.
            self.pending = button
            self.source = self.timer.timeout_add(self.SWITCH_DELAY, self._switch)
            return
        self._enter_now(button)

    def _switch(self):
        self.source = 0
        button, self.pending = self.pending, None
        if button is not None and self.hovered is button:
            self._enter_now(button)
        return False

    def _enter_now(self, button):
        if not button.group.windows:
            if self.sent:
                self._send("dismiss")  # Ordinary hover dismissal, not forced cancellation.
                if not self.native:
                    self.sent = False
            self.button = None
            self.data = None
            return
        self.button = button
        if self.sent:
            self._show()
        else:
            self.source = self.timer.timeout_add(self.SHOW_DELAY, self._show)

    def toggle(self, button):
        # Only the compositor knows whether an earlier popup was auto-dismissed.
        self._stop_timer()
        from wfde.shell.surface import FlyoutManager
        if FlyoutManager.current is not None or self.popovers:
            self.cancel()
            return
        self.button = button
        self._show("toggle")

    def _missed(self, generation):
        # Native dismissal is authoritative; restore first-hover delay only for latest request.
        if generation == self.generation and self.sent:
            self.sent = False
            if self.button is not None and self.hovered is self.button:
                self._stop_timer()
                self.source = self.timer.timeout_add(self.SHOW_DELAY, self._show)
        return False

    def _show(self, action=None):
        self.source = 0
        action = action or ("retarget" if self.sent else "show")
        button = self.button
        if (button is None or not button.get_mapped() or not button.group.windows
                or (self.native and len(button.group.windows) > 64)):
            self.cancel()
            return False
        data = button.tasklist.preview_data(button)
        if data is None:
            self.cancel()
            return False
        self._send(action, **data)
        self.left = False
        self.data = data
        self.sent = True  # A request exists, not proof the native popup is still visible.
        return False

    def reconcile(self):
        if not self.native:
            if self.button and self.sent:
                if not self.button.get_mapped() or not self.button.group.windows:
                    self.cancel()
                else:
                    # GTK owns removals and title/state changes, unlike native cards.
                    self.popup.update()
            return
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
            elif data and data["ids"]:
                self._show()
            else:
                self.cancel()

    def leave(self, button):
        if self.hovered is button:
            self.hovered = None
        if self.pending is button:
            # Only passed over this button: the open preview stays (its grace period runs).
            self._stop_timer()
            return
        if self.button is not button:
            return
        if self.pending is None:  # a switch to the next button keeps its timer
            self._stop_timer()
        if self.sent:
            if not self.left:
                self._send("leave")  # compositor bridges the gap and owns card hover
                self.left = True
        else:
            self.button = None

    def cancel(self, button=None):
        if button is not None and self.button is not button and self.pending is not button:
            return
        self._stop_timer()
        if self.sent:
            self._send("hide")
        self.button = None
        self.hovered = None
        self.sent = False
        self.data = None

    def shutdown(self):
        self.cancel()
        if self.transport is not None:
            self.transport.close()
