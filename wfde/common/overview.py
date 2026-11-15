"""Runtime overview negotiation. Never infer support from files or version strings."""
import os
import weakref


def available():
    if not os.environ.get("WAYLAND_DISPLAY"):
        return False
    from wfde.common.ipc import Labwc
    return Labwc.get().supports("overview")


class _Monitor:
    """One process-wide retry timer; failed handshakes back off to 30 seconds."""
    def __init__(self, ipc):
        self.ipc = ipc
        self.observers = []
        self.timer = 0
        self.delay = 2
        self.ipc.connect("capabilities-changed", self.refresh)

    def add(self, widget, callback, initialize):
        self.observers.append([weakref.ref(widget), callback, initialize, None])
        self.refresh()
        self.schedule()

    def refresh(self, *_):
        supported = self.ipc.supports("overview")
        enabled = self.ipc.supports("taskview")
        current = (supported, enabled)
        for observer in list(self.observers):
            target = observer[0]()
            if target is None:
                self.observers.remove(observer)
                continue
            if current == observer[3]:
                continue
            observer[3] = current
            if observer[2] and supported:
                from wfde.common.labwc_config import LabwcConfig
                try:
                    config = LabwcConfig()
                    config.initialize_overview()
                    config.save()
                except (OSError, ValueError) as error:
                    print(f"wfde: overview defaults: {error}")
            observer[1](target, supported, enabled)

    def schedule(self):
        from gi.repository import GLib
        if self.observers and not self.timer:
            self.timer = GLib.timeout_add_seconds(self.delay, self.poll)

    def poll(self):
        from wfde.common.ipc import IPCError
        self.timer = 0
        self.observers = [observer for observer in self.observers if observer[0]() is not None]
        if not self.observers:
            return False
        if os.environ.get("WAYLAND_DISPLAY"):
            try:
                self.ipc.reconnect()
            except IPCError:
                self.delay = min(30, self.delay * 2)
            else:
                self.delay = 2
        self.refresh()
        self.schedule()
        return False


_monitor = None


def observe(widget, callback, *, initialize=False):
    """Observe support/enabled changes and recover from helper/compositor restart.

    Callbacks receive the widget, support, enabled; they must not capture the
    widget strongly. Weak observers expire with their widgets. No action retries.
    """
    global _monitor
    if _monitor is None:
        from wfde.common.ipc import Labwc
        _monitor = _Monitor(Labwc.get())
    _monitor.add(widget, callback, initialize)
