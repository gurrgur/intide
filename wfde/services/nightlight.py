"""Night light via gammastep (wlr-gamma-control). Runs while enabled."""

import os
import shutil
import signal

from gi.repository import GLib, GObject

from wfde import CONFIG_DIR
from wfde.common.config import Config


class NightLight(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.pid = None
        self.cfg = Config.get()
        self.available = shutil.which("gammastep") is not None
        self.cfg.connect("changed", self._on_config)

    @property
    def enabled(self):
        return bool(self.cfg["night_light.enabled"])

    def set_enabled(self, on):
        self.cfg.set("night_light.enabled", bool(on))

    def _on_config(self, cfg, key):
        if key.startswith("night_light"):
            self.apply()
            self.emit("changed")

    def apply(self):
        self._stop()
        if not self.enabled or not self.available:
            return
        nl = self.cfg["night_light"]
        temp = int(nl.get("temperature", 4000))
        mode = nl.get("schedule", "manual")
        if mode == "manual":
            argv = ["gammastep", "-m", "wayland", "-P", "-O", str(temp)]
        else:
            conf = os.path.join(CONFIG_DIR, "gammastep.ini")
            lines = ["[general]", f"temp-day=6500", f"temp-night={temp}", "fade=1",
                     "adjustment-method=wayland"]
            if mode == "hours":
                frm, to = nl.get("from", "20:00"), nl.get("to", "07:00")
                lines += [f"dusk-time={frm}-{_plus(frm, 30)}", f"dawn-time={_minus(to, 30)}-{to}"]
            else:
                lines += ["location-provider=manual", "[manual]",
                          f"lat={nl.get('latitude', 0.0)}", f"lon={nl.get('longitude', 0.0)}"]
            os.makedirs(CONFIG_DIR, exist_ok=True)
            with open(conf, "w") as f:
                f.write("\n".join(lines) + "\n")
            argv = ["gammastep", "-c", conf]
        try:
            self.pid, *_ = GLib.spawn_async(argv, flags=GLib.SpawnFlags.SEARCH_PATH | GLib.SpawnFlags.DO_NOT_REAP_CHILD
                                            | GLib.SpawnFlags.STDOUT_TO_DEV_NULL)
            GLib.child_watch_add(GLib.PRIORITY_DEFAULT, self.pid, self._on_exit)
        except GLib.Error as e:
            print(f"wfde: gammastep: {e.message}")
            self.pid = None

    def _on_exit(self, pid, status):
        if self.pid == pid:
            self.pid = None

    def _stop(self):
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGTERM)
            except OSError:
                pass
            self.pid = None


def _shift(hhmm, minutes):
    h, m = map(int, hhmm.split(":"))
    t = (h * 60 + m + minutes) % (24 * 60)
    return f"{t // 60:02d}:{t % 60:02d}"


def _plus(hhmm, minutes):
    return _shift(hhmm, minutes)


def _minus(hhmm, minutes):
    return _shift(hhmm, -minutes)
