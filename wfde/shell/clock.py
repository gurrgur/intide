"""Taskbar clock and the notification center + calendar flyout."""

import time

from gi.repository import GLib, Gtk

from wfde.common.config import Config
from wfde.shell.notifications import NotificationList, NotificationServer
from wfde.shell.surface import Flyout


def _use_24h():
    try:
        from gi.repository import Gio
        return Gio.Settings.new("org.gnome.desktop.interface").get_string("clock-format") != "12h"
    except Exception:
        return True


class Clock(Gtk.Button):
    def __init__(self, on_click):
        super().__init__()
        self.add_css_class("taskbar-button")
        self.add_css_class("clock")
        self.cfg = Config.get()
        box = Gtk.Box(spacing=8)
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, valign=Gtk.Align.CENTER)
        self.time = Gtk.Label()
        self.date = Gtk.Label()
        self.date.add_css_class("clock-date")
        text.append(self.time)
        text.append(self.date)
        box.append(text)
        self.badge = Gtk.Label(valign=Gtk.Align.CENTER)
        self.badge.add_css_class("notif-badge")
        self.dnd_icon = Gtk.Image(icon_name="notifications-disabled-symbolic", pixel_size=14,
                                  valign=Gtk.Align.CENTER)
        box.append(self.dnd_icon)
        box.append(self.badge)
        self.set_child(box)
        self.connect("clicked", lambda *_: on_click(self))
        self.server = NotificationServer.get()
        self.server.connect("changed", lambda *_: self._update_badge())
        self._update_badge()
        self.tick()

    def tick(self):
        now = GLib.DateTime.new_now_local()
        secs = self.cfg["taskbar.seconds"]
        fmt = ("%H:%M" if _use_24h() else "%-I:%M %p") if not secs else ("%H:%M:%S" if _use_24h() else "%-I:%M:%S %p")
        self.time.set_text(now.format(fmt))
        self.date.set_text(now.format("%a %-d %b"))
        self.set_tooltip_text(now.format("%A, %e %B %Y"))
        delay = 1000 - now.get_microsecond() // 1000 if secs else (60 - now.get_second()) * 1000
        GLib.timeout_add(max(50, delay), self._tick_cb)

    def _tick_cb(self):
        self.tick()
        return False

    def _update_badge(self):
        n = len(self.server.history)
        self.badge.set_text(str(n) if n < 10 else "9+")
        self.badge.set_visible(n > 0 and not self.server.dnd)
        self.dnd_icon.set_visible(self.server.dnd)


class CalendarFlyout(Flyout):
    def __init__(self, app):
        super().__init__("wfde-calendar", side="right", css_class="calendar-flyout")
        self.set_application(app)
        self.notifs = NotificationList()
        self.notifs.add_css_class("flyout-card")
        self.notifs.add_css_class("notification-center")
        self.set_body(self.notifs)

        cal_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        cal_card.add_css_class("flyout-card")
        cal_card.add_css_class("calendar-card")
        self.header = Gtk.Button()
        self.header.add_css_class("flat")
        self.header.add_css_class("calendar-header")
        self.header_label = Gtk.Label(xalign=0)
        self.header.set_child(self.header_label)
        self.header.connect("clicked", lambda *_: self.calendar.select_day(GLib.DateTime.new_now_local()))
        cal_card.append(self.header)
        self.calendar = Gtk.Calendar(show_week_numbers=False)
        cal_card.append(self.calendar)
        self.set_body(cal_card)
        self.content.set_spacing(12)

    def on_open(self):
        now = GLib.DateTime.new_now_local()
        self.header_label.set_text(now.format("%A, %-d %B"))
        self.calendar.select_day(now)
