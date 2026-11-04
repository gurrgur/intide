"""Time & language: date & time (systemd-timedated), language & region."""

import locale
import os
import subprocess

from gi.repository import Adw, Gio, GLib, Gtk

from wfde.settings import widgets as W
from wfde.settings.widgets import ConfigKey, GSetting


def _timedated():
    return Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SYSTEM, Gio.DBusProxyFlags.NONE, None,
                                          "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                          "org.freedesktop.timedate1", None)


def _zones():
    try:
        out = subprocess.run(["timedatectl", "list-timezones"], capture_output=True, text=True, timeout=5).stdout
        return [z for z in out.split() if z]
    except OSError:
        return ["UTC"]


def datetime():
    p = W.page()
    td = _timedated()
    now = W.row(Adw.ActionRow, "Current time")
    clock = Gtk.Label()
    clock.add_css_class("title-3")
    now.add_suffix(clock)

    def tick():
        clock.set_text(GLib.DateTime.new_now_local().format("%X, %x"))
        return True
    tick()
    src = GLib.timeout_add_seconds(1, tick)
    p.connect("destroy", lambda *_: GLib.source_remove(src))
    g = W.group(p)
    g.add(now)

    class NTP(W.Binding):
        def get(self):
            v = td.get_cached_property("NTP")
            return bool(v and v.unpack())

        def set(self, on):
            td.call("SetNTP", GLib.Variant("(bb)", (on, True)), Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION,
                    -1, None, None)
    W.switch_row(g, "Set time automatically", NTP())

    zones = _zones()

    class Zone(W.Binding):
        def get(self):
            v = td.get_cached_property("Timezone")
            return v.unpack() if v else None

        def set(self, z):
            td.call("SetTimezone", GLib.Variant("(sb)", (z, True)),
                    Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None, None)
    zr = W.combo_row(g, "Time zone", Zone(), [(z, z.replace("_", " ")) for z in zones])
    W.searchable(zr)

    g2 = W.group(p, "Format")
    W.combo_row(g2, "Clock", GSetting("org.gnome.desktop.interface", "clock-format"),
                [("24h", "24-hour"), ("12h", "AM/PM")])
    W.switch_row(g2, "Show seconds on the taskbar clock", ConfigKey("taskbar.seconds"))
    W.switch_row(g2, "Show week numbers in the calendar",
                 GSetting("org.gnome.desktop.calendar", "show-weekdate"))
    return p


def _locales():
    try:
        out = subprocess.run(["localectl", "list-locales"], capture_output=True, text=True, timeout=5).stdout
        return [l for l in out.split() if l]
    except OSError:
        return []


def _localed():
    return Gio.DBusProxy.new_for_bus_sync(Gio.BusType.SYSTEM, Gio.DBusProxyFlags.NONE, None,
                                          "org.freedesktop.locale1", "/org/freedesktop/locale1",
                                          "org.freedesktop.locale1", None)


def region():
    p = W.page()
    ld = _localed()
    sys_locale = dict(x.split("=", 1) for x in (ld.get_cached_property("Locale").unpack()
                                                 if ld.get_cached_property("Locale") else []) if "=" in x)
    locales = _locales()
    g = W.group(p, "Language", "System language for all users. Takes effect after you sign in again.")

    class Lang(W.Binding):
        def get(self):
            return sys_locale.get("LANG")

        def set(self, v):
            new = dict(sys_locale)
            new["LANG"] = v
            ld.call("SetLocale", GLib.Variant("(asb)", ([f"{k}={x}" for k, x in new.items()], True)),
                    Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None,
                    lambda *_: W.toast(p, "Sign out and in again to use the new language"))
    if locales:
        W.searchable(W.combo_row(g, "Display language", Lang(), [(l, l) for l in locales]))
    g2 = W.group(p, "Regional format", "Dates, times and numbers")

    class Formats(Lang):
        def get(self):
            return sys_locale.get("LC_TIME") or sys_locale.get("LANG")

        def set(self, v):
            new = dict(sys_locale)
            for k in ("LC_TIME", "LC_NUMERIC", "LC_MONETARY", "LC_MEASUREMENT", "LC_PAPER"):
                new[k] = v
            ld.call("SetLocale", GLib.Variant("(asb)", ([f"{k}={x}" for k, x in new.items()], True)),
                    Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None,
                    lambda *_: W.toast(p, "Sign out and in again to use the new formats"))
    if locales:
        W.searchable(W.combo_row(g2, "Regional format", Formats(), [(l, l) for l in locales]))
    sample = W.row(Adw.ActionRow, "Example", subtitle=GLib.DateTime.new_now_local().format("%c"))
    g2.add(sample)
    g3 = W.group(p, "Keyboard")
    W.nav_row(g3, "Keyboard layouts", "Add, remove and switch layouts", "input-keyboard-symbolic",
              lambda: p.get_root().open_page("keyboard"))
    return p
