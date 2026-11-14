"""Battery (UPower), power profiles (power-profiles-daemon) and session
actions (logind)."""

import os
from pathlib import Path
import signal

from gi.repository import Gio, GLib, GObject

UPOWER = "org.freedesktop.UPower"
DISPLAY_DEVICE = "/org/freedesktop/UPower/devices/DisplayDevice"


class Power(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.battery = None
        self.upower = None
        self.profiles = None
        flags = Gio.DBusProxyFlags.NONE
        try:
            self.battery = Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SYSTEM, flags, None, UPOWER,
                                                          DISPLAY_DEVICE, UPOWER + ".Device", None)
            self.battery.connect("g-properties-changed", lambda *_: self.emit("changed"))
            self.upower = Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SYSTEM, flags, None, UPOWER,
                                                         "/org/freedesktop/UPower", UPOWER, None)
            self.upower.connect("g-properties-changed", lambda *_: self.emit("changed"))
        except GLib.Error:
            pass
        for name, path, iface in (("org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles",
                                   "org.freedesktop.UPower.PowerProfiles"),
                                  ("net.hadess.PowerProfiles", "/net/hadess/PowerProfiles",
                                   "net.hadess.PowerProfiles")):
            try:
                p = Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SYSTEM, flags, None, name, path, iface, None)
                if p.get_name_owner() or p.get_cached_property("ActiveProfile") is not None:
                    self.profiles = p
                    p.connect("g-properties-changed", lambda *_: self.emit("changed"))
                    break
            except GLib.Error:
                continue

    def _bat(self, key, default=None):
        if not self.battery:
            return default
        v = self.battery.get_cached_property(key)
        return v.unpack() if v is not None else default

    @property
    def has_battery(self):
        return bool(self._bat("IsPresent")) and self._bat("Type") == 2

    @property
    def percentage(self):
        return self._bat("Percentage", 0.0)

    @property
    def state(self):
        # 1 charging, 2 discharging, 3 empty, 4 fully charged, 5 pending charge, 6 pending discharge
        return self._bat("State", 0)

    @property
    def charging(self):
        return self.state in (1, 4, 5)

    @property
    def on_battery(self):
        if not self.upower:
            return False
        v = self.upower.get_cached_property("OnBattery")
        return bool(v and v.unpack())

    @property
    def icon(self):
        return self._bat("IconName") or "battery-missing-symbolic"

    @property
    def time_text(self):
        secs = self._bat("TimeToEmpty", 0) if not self.charging else self._bat("TimeToFull", 0)
        if not secs:
            return ""
        h, m = divmod(int(secs) // 60, 60)
        t = f"{h} h {m} min" if h else f"{m} min"
        return f"{t} until full" if self.charging else f"{t} remaining"

    # power profiles
    @property
    def profile(self):
        if not self.profiles:
            return None
        v = self.profiles.get_cached_property("ActiveProfile")
        return v.unpack() if v else None

    @property
    def available_profiles(self):
        if not self.profiles:
            return []
        v = self.profiles.get_cached_property("Profiles")
        return [p["Profile"] for p in v.unpack()] if v else []

    def set_profile(self, name):
        if not self.profiles:
            return
        self.profiles.call("org.freedesktop.DBus.Properties.Set",
                           GLib.Variant("(ssv)", (self.profiles.get_interface_name(), "ActiveProfile",
                                                  GLib.Variant("s", name))),
                           Gio.DBusCallFlags.NONE, -1, None, None)


# ---- session actions (logind) ---------------------------------------------

def _logind(method, args):
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    bus.call("org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
             method, args, None, Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None, None)


def can(action):
    """action: PowerOff, Reboot, Suspend, Hibernate."""
    try:
        bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        r = bus.call_sync("org.freedesktop.login1", "/org/freedesktop/login1",
                          "org.freedesktop.login1.Manager", "Can" + action, None, None,
                          Gio.DBusCallFlags.NONE, 1000, None)
        return r.unpack()[0] in ("yes", "challenge")
    except GLib.Error:
        return False


def power_off():
    _logind("PowerOff", GLib.Variant("(b)", (True,)))


def reboot():
    _logind("Reboot", GLib.Variant("(b)", (True,)))


def suspend():
    _logind("Suspend", GLib.Variant("(b)", (True,)))


def hibernate():
    _logind("Hibernate", GLib.Variant("(b)", (True,)))


def lock():
    """Ask logind to lock this session; the idle daemon runs the locker."""
    sid = os.environ.get("XDG_SESSION_ID")
    try:
        if sid:
            _logind("LockSession", GLib.Variant("(s)", (sid,)))
            return
    except GLib.Error:
        pass
    GLib.spawn_command_line_async("loginctl lock-session")


def logout():
    from wfde.common.ipc import Wayfire
    ipc = Wayfire.get()
    if ipc.supports("exit"):
        ipc.try_call("wfde/exit")
        return
    # Pin the inherited process before checking identity; never target a recycled PID.
    raw_pid = os.environ.get("LABWC_PID", "")
    session = os.environ.get("XDG_SESSION_ID")
    if not raw_pid.isdecimal() or int(raw_pid) <= 1 or not session:
        raise RuntimeError("Cannot verify labwc session for logout")
    pid = int(raw_pid)
    fd = os.pidfd_open(pid)
    try:
        proc = Path(f"/proc/{pid}")
        env = (proc / "environ").read_bytes().split(b"\0")
        # The kernel appends " (deleted)" when an upgrade replaces the running binary.
        if (proc.stat().st_uid != os.getuid() or
                (proc / "exe").readlink().name.removesuffix(" (deleted)") != "labwc" or
                f"XDG_SESSION_ID={session}".encode() not in env):
            raise RuntimeError("LABWC_PID does not identify this user's labwc session")
        signal.pidfd_send_signal(fd, signal.SIGTERM)
    finally:
        os.close(fd)
