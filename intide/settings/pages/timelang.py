"""Time & language: date & time (systemd-timedated), language & region."""

import locale
import os
import subprocess

from gi.repository import Adw, Gio, GLib, Gtk

from intide.common import theme
from intide.settings import widgets as W
from intide.settings.widgets import ConfigKey, GSetting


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


def _clock_24h():
    s = theme.settings()
    return s is None or s.get_string("clock-format") != "12h"


def _tz(td):
    """The system time zone as timedated reports it now. GLib caches the
    process's local zone, which goes stale when the zone is changed here."""
    v = td.get_cached_property("Timezone")
    tz = GLib.TimeZone.new_identifier(v.unpack()) if v else None
    return tz or GLib.TimeZone.new_local()


def _format_now(td):
    now = GLib.DateTime.new_now(_tz(td))
    t = now.format("%H:%M:%S" if _clock_24h() else "%-I:%M:%S %p")
    return f"{now.format('%A, %x')}, {t}"


def _dbus_error(err):
    """The message of a D-Bus error without its "GDBus.Error:name:" prefix."""
    if Gio.DBusError.is_remote_error(err):
        Gio.DBusError.strip_remote_error(err)
    return err.message


def _call(td, method, args, widget, on_done=None):
    """Call timedated asynchronously (polkit may ask for a password); a toast
    tells about failures, on_done(ok) runs either way."""
    def done(proxy, res):
        try:
            proxy.call_finish(res)
            ok = True
        except GLib.Error as e:
            ok = False
            W.toast(widget, f"Couldn't change the time settings: {_dbus_error(e)}")
        if on_done:
            on_done(ok)
    td.call(method, args, Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None, done)


class SetTimeDialog(Adw.Dialog):
    """Pick a date and time in the system time zone and set the clock."""

    def __init__(self, td, page):
        super().__init__(title="Change Date and Time", content_width=360)
        self.td, self.page = td, page
        self.tz = _tz(td)
        now = GLib.DateTime.new_now(self.tz)
        self.h24 = _clock_24h()

        tv = Adw.ToolbarView()
        header = Adw.HeaderBar(show_end_title_buttons=False, show_start_title_buttons=False)
        cancel = Gtk.Button(label="Cancel")
        cancel.connect("clicked", lambda *_: self.close())
        header.pack_start(cancel)
        self.apply = Gtk.Button(label="Change")
        self.apply.add_css_class("suggested-action")
        self.apply.connect("clicked", self._apply)
        header.pack_end(self.apply)
        tv.add_top_bar(header)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=18, margin_top=12, margin_bottom=24,
                      margin_start=24, margin_end=24)
        self.calendar = Gtk.Calendar()
        self.calendar.add_css_class("card")
        self.calendar.select_day(now)
        box.append(self.calendar)

        time_box = Gtk.Box(spacing=6, halign=Gtk.Align.CENTER)
        hour = now.get_hour()
        if self.h24:
            self.hour = self._spin(0, 23, hour)
        else:
            self.hour = self._spin(1, 12, (hour % 12) or 12)
        self.minute = self._spin(0, 59, now.get_minute())
        time_box.append(self.hour)
        colon = Gtk.Label(label=":")
        colon.add_css_class("title-2")
        time_box.append(colon)
        time_box.append(self.minute)
        if not self.h24:
            self.ampm = Gtk.DropDown.new_from_strings(["AM", "PM"])
            self.ampm.set_selected(1 if hour >= 12 else 0)
            self.ampm.set_valign(Gtk.Align.CENTER)
            time_box.append(self.ampm)
        box.append(time_box)
        tz_name = self.td.get_cached_property("Timezone")
        note = Gtk.Label(label=f"Time zone: {tz_name.unpack().replace('_', ' ') if tz_name else 'local'}")
        note.add_css_class("dim-label")
        note.add_css_class("caption")
        box.append(note)
        tv.set_content(box)
        self.set_child(tv)

    @staticmethod
    def _spin(lo, hi, value):
        sp = Gtk.SpinButton.new_with_range(lo, hi, 1)
        sp.set_orientation(Gtk.Orientation.VERTICAL)
        sp.set_wrap(True)
        sp.set_numeric(True)
        sp.set_value(value)
        sp.add_css_class("time-spin")

        def output(s):
            s.set_text(f"{int(s.get_value()):02d}")
            return True
        sp.connect("output", output)
        return sp

    def selected(self):
        """The chosen moment as a GLib.DateTime in the system time zone."""
        day = self.calendar.get_date()
        hour = int(self.hour.get_value())
        if not self.h24:
            hour = hour % 12 + (12 if self.ampm.get_selected() == 1 else 0)
        return GLib.DateTime.new(self.tz, day.get_year(), day.get_month(), day.get_day_of_month(),
                                 hour, int(self.minute.get_value()), 0)

    def _apply(self, *_):
        usec = self.selected().to_unix() * 1_000_000
        self.apply.set_sensitive(False)

        def done(ok):
            self.apply.set_sensitive(True)
            if ok:
                self.close()
        _call(self.td, "SetTime", GLib.Variant("(xbb)", (usec, False, True)), self.page, done)


def datetime():
    p = W.page()
    td = _timedated()

    g = W.group(p)
    now = W.row(Adw.ActionRow, "Current date and time")
    clock = Gtk.Label(xalign=1, wrap=True, natural_wrap_mode=Gtk.NaturalWrapMode.NONE)
    clock.add_css_class("dim-label")
    now.add_suffix(clock)
    g.add(now)

    def tick():
        clock.set_text(_format_now(td))
        return True
    tick()
    timer = []

    def start(*_):
        if not timer:
            tick()
            timer.append(GLib.timeout_add_seconds(1, tick))

    def stop(*_):
        while timer:
            GLib.source_remove(timer.pop())
    p.connect("map", start)
    p.connect("unmap", stop)

    def prop(name, default=None):
        v = td.get_cached_property(name)
        return v.unpack() if v is not None else default

    auto = W.row(Adw.SwitchRow, "Set time automatically")
    g.add(auto)
    manual = W.row(Adw.ActionRow, "Set the date and time manually")
    change = Gtk.Button(label="Change", valign=Gtk.Align.CENTER)
    change.connect("clicked", lambda *_: SetTimeDialog(td, p).present(p))
    manual.add_suffix(change)
    g.add(manual)
    updating = []

    def refresh(*_):
        updating.append(True)
        can = prop("CanNTP", True)
        ntp = prop("NTP", False)
        auto.set_sensitive(can)
        auto.set_subtitle("" if can else "No time synchronization service is installed")
        auto.set_active(bool(ntp) and can)
        manual.set_sensitive(not ntp)
        manual.set_subtitle("Turn off automatic time to change it" if ntp else "")
        updating.pop()
        tick()
    refresh()
    td.connect("g-properties-changed", refresh)

    def on_auto(*_):
        if updating:
            return
        _call(td, "SetNTP", GLib.Variant("(bb)", (auto.get_active(), True)), p,
              lambda ok: None if ok else refresh())
    auto.connect("notify::active", on_auto)

    zones = _zones()

    class Zone(W.Binding):
        def get(self):
            return prop("Timezone")

        def set(self, z):
            _call(td, "SetTimezone", GLib.Variant("(sb)", (z, True)), p)
    zr = W.combo_row(g, "Time zone", Zone(), [(z, z.replace("_", " ")) for z in zones])
    W.searchable(zr)

    g2 = W.group(p, "Format")
    W.combo_row(g2, "Clock", GSetting("org.gnome.desktop.interface", "clock-format"),
                [("24h", "24-hour"), ("12h", "AM/PM")], on_change=lambda *_: tick())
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
