"""org.freedesktop.Notifications server, toast banners and history."""

import html
import re
import time

from gi.repository import Gdk, GdkPixbuf, Gio, GLib, GObject, Gtk, Pango

from wfde.common.apps import Apps, icon_for
from wfde.common.config import Config
from wfde.shell.surface import Edge, KB, Layer, clear, layer_window

XML = """
<node><interface name="org.freedesktop.Notifications">
  <method name="GetCapabilities"><arg type="as" direction="out"/></method>
  <method name="Notify">
    <arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/>
    <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="as" direction="in"/>
    <arg type="a{sv}" direction="in"/><arg type="i" direction="in"/><arg type="u" direction="out"/>
  </method>
  <method name="CloseNotification"><arg type="u" direction="in"/></method>
  <method name="GetServerInformation">
    <arg type="s" direction="out"/><arg type="s" direction="out"/><arg type="s" direction="out"/><arg type="s" direction="out"/>
  </method>
  <signal name="NotificationClosed"><arg type="u"/><arg type="u"/></signal>
  <signal name="ActionInvoked"><arg type="u"/><arg type="s"/></signal>
  <signal name="ActivationToken"><arg type="u"/><arg type="s"/></signal>
</interface></node>
"""

PATH = "/org/freedesktop/Notifications"
IFACE = "org.freedesktop.Notifications"

EXPIRED, DISMISSED, CLOSED_BY_CALL = 1, 2, 3


class Notification:
    def __init__(self, nid, app_name, app_icon, summary, body, actions, hints, timeout):
        self.id = nid
        self.app_name = app_name
        self.app_icon = app_icon
        self.summary = summary
        self.body = body
        self.actions = list(zip(actions[0::2], actions[1::2]))
        self.hints = hints
        self.timeout = timeout
        self.time = time.time()
        self.urgency = int(hints.get("urgency", 1)) if isinstance(hints.get("urgency"), int) else 1
        self.desktop_entry = hints.get("desktop-entry")
        self.transient = bool(hints.get("transient"))
        self.resident = bool(hints.get("resident"))
        self.app_info = (Apps.get().lookup(self.desktop_entry) if self.desktop_entry
                         else Apps.get().for_app_id(app_name))

    @property
    def app_display(self):
        if self.app_info:
            return self.app_info.get_display_name()
        return self.app_name or "Notification"

    def app_gicon(self):
        if self.app_info:
            return icon_for(self.app_info)
        if self.app_icon and not self.app_icon.startswith(("/", "file://")):
            return Gio.ThemedIcon.new(self.app_icon)
        return Gio.ThemedIcon.new("preferences-system-notifications-symbolic")

    def image(self):
        """Paintable for the notification image (hint or app_icon path), or None."""
        data = self.hints.get("image-data") or self.hints.get("image_data") or self.hints.get("icon_data")
        if data:
            try:
                w, h, stride, alpha, bps, ch, px = data
                pb = GdkPixbuf.Pixbuf.new_from_bytes(GLib.Bytes.new(bytes(px)), GdkPixbuf.Colorspace.RGB,
                                                     bool(alpha), bps, w, h, stride)
                return Gdk.Texture.new_for_pixbuf(pb)
            except (ValueError, TypeError, GLib.Error):
                pass
        for path in (self.hints.get("image-path"), self.hints.get("image_path"), self.app_icon):
            if not path:
                continue
            if path.startswith("file://"):
                path = Gio.File.new_for_uri(path).get_path()
            if path and path.startswith("/"):
                try:
                    return Gdk.Texture.new_from_filename(path)
                except GLib.Error:
                    continue
        if self.app_icon and not self.app_icon.startswith("/") and self.app_info is not None:
            # A themed icon different from the app icon is worth showing (e.g. a contact).
            theme = Gtk.IconTheme.get_for_display(Gdk.Display.get_default())
            if theme.has_icon(self.app_icon) and self.app_icon != (self.app_info.get_icon() and
                                                                   self.app_info.get_icon().to_string()):
                return theme.lookup_icon(self.app_icon, None, 48, 1, Gtk.TextDirection.NONE, 0)
        return None


_TAGS = re.compile(r"<(?!/?(b|i|u|a)\b)[^>]*>")


def body_markup(text):
    """Notification bodies allow a small markup subset; make it Pango-safe."""
    text = _TAGS.sub("", text or "")
    text = re.sub(r"<a\s+href=\"([^\"]*)\"\s*>", r'<a href="\1">', text)
    try:
        Pango.parse_markup(text, -1, "\0")
        return text
    except GLib.Error:
        return html.escape(text)


class NotificationServer(GObject.Object):
    """Signals: "added" (n), "removed" (id), "changed" ()."""

    __gsignals__ = {
        "added": (GObject.SignalFlags.RUN_FIRST, None, (object,)),
        "replaced": (GObject.SignalFlags.RUN_FIRST, None, (object,)),
        "removed": (GObject.SignalFlags.RUN_FIRST, None, (int,)),
        "changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.cfg = Config.get()
        self.history = []   # newest last
        self.next_id = 1
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self.reg = 0
        Gio.bus_own_name_on_connection(self.bus, IFACE, Gio.BusNameOwnerFlags.REPLACE,
                                       self._on_acquired, lambda *_: print("wfde: lost notifications name"))

    def _on_acquired(self, bus, name):
        if self.reg:
            return
        info = Gio.DBusNodeInfo.new_for_xml(XML)
        self.reg = bus.register_object(PATH, info.interfaces[0], self._on_call, None, None)

    @property
    def dnd(self):
        return bool(self.cfg["notifications.dnd"])

    def set_dnd(self, on):
        self.cfg.set("notifications.dnd", bool(on))
        self.emit("changed")

    def _on_call(self, conn, sender, path, iface, method, params, inv):
        if method == "GetCapabilities":
            inv.return_value(GLib.Variant("(as)", (["actions", "body", "body-markup", "body-hyperlinks",
                                                    "icon-static", "persistence", "action-icons"],)))
        elif method == "GetServerInformation":
            inv.return_value(GLib.Variant("(ssss)", ("wfde", "wfde", "0.1", "1.2")))
        elif method == "CloseNotification":
            (nid,) = params.unpack()
            self.close(nid, CLOSED_BY_CALL)
            inv.return_value(None)
        elif method == "Notify":
            app_name, replaces, icon, summary, body, actions, hints, timeout = params.unpack()
            nid = replaces if replaces and self.find(replaces) else self.next_id
            if nid == self.next_id:
                self.next_id += 1
            n = Notification(nid, app_name, icon, summary, body, actions, hints, timeout)
            inv.return_value(GLib.Variant("(u)", (nid,)))
            self._add(n, replace=bool(replaces and self.find(replaces)))
        else:
            inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method)

    def find(self, nid):
        for n in self.history:
            if n.id == nid:
                return n
        return None

    def _add(self, n, replace):
        if replace:
            old = self.find(n.id)
            self.history[self.history.index(old)] = n
            self.emit("replaced", n)
        else:
            self.history.append(n)
            self.history = self.history[-100:]
            self.emit("added", n)
        self.emit("changed")

    def close(self, nid, reason=DISMISSED):
        n = self.find(nid)
        if n is None:
            return
        self.history.remove(n)
        self.bus.emit_signal(None, PATH, IFACE, "NotificationClosed", GLib.Variant("(uu)", (nid, reason)))
        self.emit("removed", nid)
        self.emit("changed")

    def expire_banner(self, n):
        """Banner timed out: transient ones vanish, others stay in the center."""
        if n.transient:
            self.close(n.id, EXPIRED)

    def invoke(self, n, key):
        token = None
        display = Gdk.Display.get_default()
        if display is not None:
            ctx = display.get_app_launch_context()
            token = ctx.get_startup_notify_id(None, None)
        if token:
            self.bus.emit_signal(None, PATH, IFACE, "ActivationToken", GLib.Variant("(us)", (n.id, token)))
        self.bus.emit_signal(None, PATH, IFACE, "ActionInvoked", GLib.Variant("(us)", (n.id, key)))
        if not n.resident:
            self.close(n.id, DISMISSED)

    def clear_all(self):
        for n in list(self.history):
            self.close(n.id, DISMISSED)


class NotificationCard(Gtk.Box):
    """Shared look for banners and the notification center."""

    def __init__(self, n, server, on_dismiss=None, compact=False):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        self.n = n
        self.add_css_class("notification")
        if n.urgency == 2:
            self.add_css_class("critical")
        header = Gtk.Box(spacing=8)
        header.add_css_class("header")
        header.append(Gtk.Image(gicon=n.app_gicon(), pixel_size=16))
        app = Gtk.Label(label=n.app_display, xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.END)
        app.add_css_class("app-name")
        header.append(app)
        when = Gtk.Label(label=time.strftime("%H:%M", time.localtime(n.time)))
        when.add_css_class("time")
        header.append(when)
        close = Gtk.Button(icon_name="window-close-symbolic")
        close.add_css_class("flat")
        close.add_css_class("close")
        close.connect("clicked", lambda *_: (on_dismiss or (lambda: server.close(n.id)))())
        header.append(close)
        self.append(header)

        body = Gtk.Box(spacing=12)
        img = n.image()
        if img is not None:
            pic = Gtk.Image(paintable=img, pixel_size=48, valign=Gtk.Align.START)
            pic.add_css_class("image")
            body.append(pic)
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2, hexpand=True)
        if n.summary:
            s = Gtk.Label(label=n.summary, xalign=0, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR,
                          max_width_chars=36, lines=2, ellipsize=Pango.EllipsizeMode.END)
            s.add_css_class("summary")
            text.append(s)
        if n.body:
            b = Gtk.Label(xalign=0, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR, max_width_chars=36,
                          lines=3 if compact else 6, ellipsize=Pango.EllipsizeMode.END, use_markup=True)
            b.set_markup(body_markup(n.body))
            b.add_css_class("body")
            text.append(b)
        body.append(text)
        self.append(body)

        buttons = [(k, l) for k, l in n.actions if k != "default"]
        if buttons:
            row = Gtk.Box(spacing=6, homogeneous=True)
            row.add_css_class("actions")
            for key, label in buttons[:3]:
                btn = Gtk.Button(label=label)
                btn.connect("clicked", lambda _b, key=key: server.invoke(n, key))
                row.append(btn)
            self.append(row)

        click = Gtk.GestureClick(button=1)
        click.connect("released", self._on_click)
        body.add_controller(click)

    def _on_click(self, *args):
        server = NotificationServer.get()
        keys = [k for k, _ in self.n.actions]
        if "default" in keys:
            server.invoke(self.n, "default")
        else:
            if self.n.app_info:
                from wfde.common.apps import launch
                launch(self.n.app_info)
            server.close(self.n.id)


class Banners(Gtk.Window):
    """Toasts in the bottom-right corner, above the taskbar."""

    MAX = 3

    def __init__(self, app):
        super().__init__(application=app)
        layer_window(self, layer=Layer.Layer.OVERLAY, anchors=(Edge.BOTTOM, Edge.RIGHT),
                     namespace="wfde-notifications", keyboard=KB.NONE, margins={Edge.BOTTOM: 12, Edge.RIGHT: 12})
        self.server = NotificationServer.get()
        self.cfg = Config.get()
        self.box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, valign=Gtk.Align.END)
        self.set_child(self.box)
        self.cards = {}
        self.suppress = lambda: False
        self.server.connect("added", lambda s, n: self.show_banner(n))
        self.server.connect("replaced", lambda s, n: self.show_banner(n, replace=True))
        self.server.connect("removed", lambda s, nid: self.drop(nid))

    def show_banner(self, n, replace=False):
        if n.app_display in (self.cfg["notifications.muted_apps"] or []):
            return
        if not self.cfg["notifications.enabled"]:
            return
        if (self.server.dnd or self.suppress()) and n.urgency < 2:
            return
        if replace and n.id in self.cards:
            old = self.cards.pop(n.id)
            self.box.remove(old)
        card = self._make(n)
        self.box.prepend(card)
        self.cards[n.id] = card
        while len(self.cards) > self.MAX:
            oldest = list(self.cards)[0]
            self.drop(oldest, expire=True)
        self.set_visible(True)
        GLib.timeout_add(20, lambda: (card.add_css_class("shown"), False)[1])

    def _make(self, n):
        rev = Gtk.Box()
        rev.add_css_class("banner")
        card = NotificationCard(n, self.server, on_dismiss=lambda: self.server.close(n.id), compact=True)
        rev.append(card)
        if n.urgency < 2 and not n.resident or n.transient:
            secs = n.timeout / 1000 if n.timeout and n.timeout > 0 else self.cfg["notifications.banner_seconds"]
            src = [GLib.timeout_add(int(secs * 1000), self._expire, n)]
            hover = Gtk.EventControllerMotion()
            # Hovering pauses the timeout, like on Windows.
            hover.connect("enter", lambda *_: src[0] and (GLib.source_remove(src[0]), src.__setitem__(0, 0)))
            hover.connect("leave", lambda *_: src[0] or src.__setitem__(
                0, GLib.timeout_add(2500, self._expire, n)))
            rev.add_controller(hover)
        return rev

    def _expire(self, n):
        self.drop(n.id, expire=True)
        self.server.expire_banner(n)
        return False

    def drop(self, nid, expire=False):
        card = self.cards.pop(nid, None)
        if card is not None:
            self.box.remove(card)
        if not self.cards:
            self.set_visible(False)


class NotificationList(Gtk.Box):
    """Notification history for the clock flyout."""

    def __init__(self):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.server = NotificationServer.get()
        header = Gtk.Box(spacing=8)
        header.add_css_class("section-header")
        title = Gtk.Label(label="Notifications", xalign=0, hexpand=True)
        title.add_css_class("heading")
        header.append(title)
        self.dnd = Gtk.ToggleButton(icon_name="notifications-disabled-symbolic", tooltip_text="Do not disturb")
        self.dnd.add_css_class("flat")
        self.dnd.connect("toggled", lambda b: self.server.dnd != b.get_active() and self.server.set_dnd(b.get_active()))
        header.append(self.dnd)
        self.clear_btn = Gtk.Button(label="Clear all")
        self.clear_btn.add_css_class("flat")
        self.clear_btn.connect("clicked", lambda *_: self.server.clear_all())
        header.append(self.clear_btn)
        self.append(header)
        self.scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, propagate_natural_height=True,
                                         max_content_height=440)
        self.list = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.scroll.set_child(self.list)
        self.append(self.scroll)
        self.empty = Gtk.Label(label="No new notifications")
        self.empty.add_css_class("dim-label")
        self.empty.add_css_class("empty")
        self.append(self.empty)
        self.server.connect("changed", lambda *_: self.rebuild())
        self.rebuild()

    def rebuild(self):
        clear(self.list)
        groups = {}
        for n in reversed(self.server.history):
            groups.setdefault(n.app_display, []).append(n)
        for app, ns in groups.items():
            for n in ns:
                self.list.append(NotificationCard(n, self.server))
        has = bool(self.server.history)
        self.scroll.set_visible(has)
        self.empty.set_visible(not has)
        self.clear_btn.set_sensitive(has)
        self.dnd.set_active(self.server.dnd)
