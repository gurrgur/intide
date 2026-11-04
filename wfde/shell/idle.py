"""Idle actions through swayidle: lock, suspend, lock before sleep.
Screen blanking (DPMS) is Wayfire's own idle plugin (idle/dpms_timeout)."""

import os
import shutil
import signal

from gi.repository import GLib

from wfde.common.config import Config
from wfde.services.power import Power


class Idle:
    def __init__(self):
        self.cfg = Config.get()
        self.power = Power.get()
        self.pid = None
        self._on_battery = self.power.on_battery
        self.cfg.connect("changed", lambda c, k: k.startswith(("power", "commands")) and self.restart())
        self.power.connect("changed", self._on_power)
        self.restart()

    def _on_power(self, *_):
        if self.power.on_battery != self._on_battery:
            self._on_battery = self.power.on_battery
            self.restart()

    def restart(self):
        self.stop()
        if not shutil.which("swayidle"):
            print("wfde: swayidle not found; idle lock/suspend disabled")
            return
        p = self.cfg["power"]
        locker = self.cfg["commands.lock"] or "wfde-lock"
        argv = ["swayidle", "-w"]
        if p.get("lock_after"):
            argv += ["timeout", str(int(p["lock_after"])), "loginctl lock-session"]
        suspend = p.get("suspend_after_battery") if self.power.on_battery else p.get("suspend_after")
        if suspend:
            argv += ["timeout", str(int(suspend)), "systemctl suspend"]
        if p.get("lock_on_suspend", True):
            argv += ["before-sleep", "loginctl lock-session"]
        # logind's Lock signal (loginctl lock-session, Super+L) runs the locker.
        # wfde-lock runs gtklock (and checks for a running one itself).
        proc = "gtklock" if locker.split()[0] == "wfde-lock" else locker.split()[0]
        argv += ["lock", f"pgrep -x {proc} >/dev/null || {locker}"]
        try:
            self.pid, *_ = GLib.spawn_async(argv, flags=GLib.SpawnFlags.SEARCH_PATH | GLib.SpawnFlags.DO_NOT_REAP_CHILD)
            GLib.child_watch_add(GLib.PRIORITY_DEFAULT, self.pid, self._on_exit)
        except GLib.Error as e:
            print(f"wfde: swayidle: {e.message}")

    def _on_exit(self, pid, status):
        if pid == self.pid:
            self.pid = None

    def stop(self):
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGTERM)
            except OSError:
                pass
            self.pid = None
