"""Idle actions through swayidle: lock and suspend.
Screen blanking (DPMS) is Wayfire's own idle plugin (idle/dpms_timeout).

The shell also holds a logind sleep delay inhibitor while the session is
unlocked. logind only waits for the locker if that inhibitor exists before the
sleep request: starting gtklock from the sleep signal alone lets the machine
suspend first, so the lock screen only appears (and the desktop is visible)
after resume."""

import os
import shutil
import signal
import shlex
import subprocess

from gi.repository import Gio, GLib

from wfde.common.config import Config
from wfde.services.power import Power

LOGIN1 = "org.freedesktop.login1"
LOGIN1_PATH = "/org/freedesktop/login1"
LOGIN1_MANAGER = "org.freedesktop.login1.Manager"


class LockGuard:
    """Keep a sleep delay inhibitor until wfde-lock reports the session locked.

    wfde-lock runs gtklock with -L/-U: gtklock calls `wfde-ctl lock-ready`
    when the compositor accepts the lock and `wfde-ctl lock-released` after
    unlocking. A locker without those notifications cannot be awaited, so it
    is only started on sleep and the inhibitor stays unused.
    """

    TIMEOUT_MS = 3000

    def __init__(self, idle):
        self.idle = idle
        self.locked = False
        self._fd = None
        self._timeout = 0
        self._bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        self._sub = self._bus.signal_subscribe(
            LOGIN1, LOGIN1_MANAGER, "PrepareForSleep", LOGIN1_PATH, None,
            Gio.DBusSignalFlags.NONE, self._on_prepare)
        self.refresh()

    def _guarded(self):
        argv = self.idle.locker.split()
        return bool(argv) and os.path.basename(argv[0]) == "wfde-lock"

    def refresh(self):
        if self._guarded() and not self.locked:
            self._inhibit()
        elif not self._guarded():
            self._release()

    def _inhibit(self):
        if self._fd is not None or self.locked or not self._guarded():
            return
        try:
            reply, fds = self._bus.call_with_unix_fd_list_sync(
                LOGIN1, LOGIN1_PATH, LOGIN1_MANAGER, "Inhibit",
                GLib.Variant("(ssss)", ("sleep", "wfde", "Lock screen before sleep", "delay")),
                GLib.VariantType.new("(h)"), Gio.DBusCallFlags.NONE, 2000, None, None)
            self._fd = fds.get(reply.unpack()[0])
            os.set_inheritable(self._fd, False)
        except GLib.Error as e:
            print(f"wfde: sleep inhibitor unavailable: {e.message}")

    def _release(self):
        if self._timeout:
            GLib.source_remove(self._timeout)
            self._timeout = 0
        if self._fd is not None:
            os.close(self._fd)
            self._fd = None

    def _on_prepare(self, conn, sender, path, iface, signal, params):
        self._handle_sleep(params.unpack()[0])

    def _handle_sleep(self, sleeping):
        if self._timeout:
            GLib.source_remove(self._timeout)
            self._timeout = 0
        if sleeping:
            if self.locked or not self.idle.cfg["power.lock_on_suspend"]:
                self._release()
                return
            self.idle.lock_now()
            # A broken locker must not hold the machine awake indefinitely.
            self._timeout = GLib.timeout_add(self.TIMEOUT_MS, self._give_up)
        elif self._guarded() and not self.locked:
            self._inhibit()

    def _give_up(self):
        self._timeout = 0
        self._release()
        return GLib.SOURCE_REMOVE

    def lock_ready(self):
        self.locked = True
        self._release()

    def lock_released(self):
        self.locked = False
        self._inhibit()


class Idle:
    def __init__(self):
        self.cfg = Config.get()
        self.power = Power.get()
        self.pid = None
        self._on_battery = self.power.on_battery
        self.guard = LockGuard(self)
        self.cfg.connect("changed", lambda c, k: k.startswith(("power", "commands")) and self.restart())
        self.power.connect("changed", self._on_power)
        self.restart()

    def _on_power(self, *_):
        if self.power.on_battery != self._on_battery:
            self._on_battery = self.power.on_battery
            self.restart()

    @property
    def locker(self):
        return self.cfg["commands.lock"] or "wfde-lock"

    def lock_now(self):
        """Run the locker directly: swayidle's sleep signal is too late to
        hold a delay inhibitor and would add a round trip to logind."""
        argv = self.locker.split()
        exe = os.path.basename(argv[0])
        proc = "gtklock" if exe == "wfde-lock" else exe
        if subprocess.run(["pgrep", "-x", proc], capture_output=True).returncode == 0:
            return
        try:
            GLib.spawn_async(argv, flags=GLib.SpawnFlags.SEARCH_PATH)
        except GLib.Error as e:
            print(f"wfde: could not lock: {e.message}")

    def restart(self):
        self.stop()
        self.guard.refresh()
        if not shutil.which("swayidle"):
            print("wfde: swayidle not found; idle lock/suspend disabled")
            return
        p = self.cfg["power"]
        locker = self.locker
        argv = ["swayidle", "-C", "/dev/null", "-w"]
        # Legacy Wayfire owns DPMS; labwc needs the output-power protocol client.
        if os.environ.get("WFDE_COMPOSITOR") == "labwc" and p.get("screen_off_after"):
            helper = shutil.which("wlopm")
            if helper:
                helper = shlex.quote(helper)
                argv += ["timeout", str(int(p["screen_off_after"])),
                         f"{helper} --off '*'", "resume", f"{helper} --on '*'"]
            else:
                print("wfde: wlopm not found; idle screen power-off disabled (no safe output-power helper)")
        if p.get("lock_after"):
            argv += ["timeout", str(int(p["lock_after"])), "loginctl lock-session"]
        suspend = p.get("suspend_after_battery") if self.power.on_battery else p.get("suspend_after")
        if suspend:
            argv += ["timeout", str(int(suspend)), "systemctl suspend"]
        # logind's Lock signal (loginctl lock-session, Super+L) runs the locker.
        # wfde-lock runs gtklock (and checks for a running one itself).
        exe = os.path.basename(locker.split()[0])
        proc = "gtklock" if exe == "wfde-lock" else exe
        argv += ["lock", f"pgrep -x {proc} >/dev/null || {locker}"]
        try:
            self.pid, *_ = GLib.spawn_async(argv, flags=GLib.SpawnFlags.SEARCH_PATH | GLib.SpawnFlags.DO_NOT_REAP_CHILD)
            GLib.child_watch_add(GLib.PRIORITY_DEFAULT, self.pid, self._on_exit)
        except GLib.Error as e:
            print(f"wfde: swayidle: {e.message}")

    def _on_exit(self, pid, status):
        if pid == self.pid:
            self.pid = None

    def lock_ready(self):
        self.guard.lock_ready()

    def lock_released(self):
        self.guard.lock_released()

    def stop(self):
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGTERM)
            except OSError:
                pass
            self.pid = None
