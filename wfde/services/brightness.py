"""Display backlight through sysfs (read) and logind (write, no root needed)."""

import os

from gi.repository import Gio, GLib, GObject

SYSFS = "/sys/class/backlight"


class Brightness(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.device = self._pick()
        self.max = 1
        self._monitor = None
        if self.device:
            self.max = int(self._read("max_brightness") or 1)
            f = Gio.File.new_for_path(os.path.join(SYSFS, self.device, "brightness"))
            # sysfs files don't send inotify events reliably; poll lightly instead.
            GLib.timeout_add_seconds(2, self._poll)
        self._last = self.value

    @staticmethod
    def _pick():
        try:
            devs = sorted(os.listdir(SYSFS))
        except OSError:
            return None
        if not devs:
            return None
        # Prefer firmware/platform interfaces over raw ones, like GNOME.
        def rank(d):
            try:
                t = open(os.path.join(SYSFS, d, "type")).read().strip()
            except OSError:
                t = ""
            return {"firmware": 0, "platform": 1, "raw": 2}.get(t, 3)
        return min(devs, key=rank)

    def _read(self, name):
        try:
            with open(os.path.join(SYSFS, self.device, name)) as f:
                return f.read().strip()
        except OSError:
            return None

    @property
    def available(self):
        return self.device is not None

    @property
    def value(self):
        """0.0 .. 1.0"""
        if not self.device:
            return 1.0
        cur = int(self._read("brightness") or 0)
        return cur / self.max

    def set(self, fraction):
        if not self.device:
            return
        fraction = max(0.01, min(1.0, fraction))
        raw = max(1, round(fraction * self.max))
        bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        bus.call("org.freedesktop.login1", "/org/freedesktop/login1/session/auto",
                 "org.freedesktop.login1.Session", "SetBrightness",
                 GLib.Variant("(ssu)", ("backlight", self.device, raw)), None,
                 Gio.DBusCallFlags.NONE, -1, None, None)
        self._last = fraction
        self.emit("changed")

    def step(self, delta):
        self.set(self.value + delta)

    def _poll(self):
        v = self.value
        if abs(v - self._last) > 0.001:
            self._last = v
            self.emit("changed")
        return True
