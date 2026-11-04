"""System tray: StatusNotifierItem watcher + host, with an overflow flyout."""

from gi.repository import Gdk, GdkPixbuf, Gio, GLib, GObject, Gtk

from wfde.shell.dbusmenu import DBusMenu

WATCHER_XML = """
<node><interface name="org.kde.StatusNotifierWatcher">
  <method name="RegisterStatusNotifierItem"><arg type="s" direction="in"/></method>
  <method name="RegisterStatusNotifierHost"><arg type="s" direction="in"/></method>
  <property name="RegisteredStatusNotifierItems" type="as" access="read"/>
  <property name="IsStatusNotifierHostRegistered" type="b" access="read"/>
  <property name="ProtocolVersion" type="i" access="read"/>
  <signal name="StatusNotifierItemRegistered"><arg type="s"/></signal>
  <signal name="StatusNotifierItemUnregistered"><arg type="s"/></signal>
  <signal name="StatusNotifierHostRegistered"/>
</interface></node>
"""
WATCHER = "org.kde.StatusNotifierWatcher"
ITEM_IFACE = "org.kde.StatusNotifierItem"


class Watcher(GObject.Object):
    """Our own StatusNotifierWatcher (or a client of an existing one)."""

    __gsignals__ = {
        "item-added": (GObject.SignalFlags.RUN_FIRST, None, (str,)),
        "item-removed": (GObject.SignalFlags.RUN_FIRST, None, (str,)),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self.items = []
        self._watches = {}
        self._reg_id = 0
        self._owning = False
        Gio.bus_own_name_on_connection(self.bus, WATCHER, Gio.BusNameOwnerFlags.NONE,
                                       self._on_acquired, self._on_lost)

    # ---- server side ----------------------------------------------------

    def _on_acquired(self, bus, name):
        self._owning = True
        info = Gio.DBusNodeInfo.new_for_xml(WATCHER_XML)
        self._reg_id = bus.register_object("/StatusNotifierWatcher", info.interfaces[0],
                                           self._on_call, self._on_get, None)
        bus.emit_signal(None, "/StatusNotifierWatcher", WATCHER, "StatusNotifierHostRegistered", None)

    def _on_lost(self, bus, name):
        # Someone else is the watcher: be a host for it instead.
        if self._reg_id:
            bus.unregister_object(self._reg_id)
            self._reg_id = 0
        self._owning = False
        self._become_host()

    def _become_host(self):
        bus = self.bus
        bus.signal_subscribe(WATCHER, WATCHER, "StatusNotifierItemRegistered", "/StatusNotifierWatcher",
                             None, Gio.DBusSignalFlags.NONE,
                             lambda *a: self._add(a[5].unpack()[0], announce=False))
        bus.signal_subscribe(WATCHER, WATCHER, "StatusNotifierItemUnregistered", "/StatusNotifierWatcher",
                             None, Gio.DBusSignalFlags.NONE,
                             lambda *a: self._remove(a[5].unpack()[0], announce=False))
        try:
            bus.call_sync(WATCHER, "/StatusNotifierWatcher", WATCHER, "RegisterStatusNotifierHost",
                          GLib.Variant("(s)", (f"org.kde.StatusNotifierHost-wfde-{GLib.random_int()}",)),
                          None, Gio.DBusCallFlags.NONE, 1000, None)
            r = bus.call_sync(WATCHER, "/StatusNotifierWatcher", "org.freedesktop.DBus.Properties", "Get",
                              GLib.Variant("(ss)", (WATCHER, "RegisteredStatusNotifierItems")), None,
                              Gio.DBusCallFlags.NONE, 1000, None)
            for item in r.unpack()[0]:
                self._add(item, announce=False)
        except GLib.Error as e:
            print(f"wfde: tray host: {e.message}")

    def _on_get(self, conn, sender, path, iface, prop):
        if prop == "RegisteredStatusNotifierItems":
            return GLib.Variant("as", self.items)
        if prop == "IsStatusNotifierHostRegistered":
            return GLib.Variant("b", True)
        if prop == "ProtocolVersion":
            return GLib.Variant("i", 0)
        return None

    def _on_call(self, conn, sender, path, iface, method, params, inv):
        if method == "RegisterStatusNotifierItem":
            (arg,) = params.unpack()
            # Items pass either a bus name or an object path.
            if arg.startswith("/"):
                item = f"{sender}{arg}"
            else:
                item = f"{arg}/StatusNotifierItem"
            self._add(item, owner=sender if arg.startswith("/") else arg)
            inv.return_value(None)
        elif method == "RegisterStatusNotifierHost":
            inv.return_value(None)
        else:
            inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method)

    def _add(self, item, owner=None, announce=True):
        if item in self.items:
            return
        self.items.append(item)
        name = owner or item.split("/", 1)[0]
        if self._owning:
            self._watches[item] = Gio.bus_watch_name_on_connection(
                self.bus, name, Gio.BusNameWatcherFlags.NONE, None, lambda *_: self._remove(item))
        if announce and self._owning:
            self.bus.emit_signal(None, "/StatusNotifierWatcher", WATCHER, "StatusNotifierItemRegistered",
                                 GLib.Variant("(s)", (item,)))
        self.emit("item-added", item)

    def _remove(self, item, announce=True):
        if item not in self.items:
            return
        self.items.remove(item)
        w = self._watches.pop(item, None)
        if w:
            Gio.bus_unwatch_name(w)
        if announce and self._owning:
            self.bus.emit_signal(None, "/StatusNotifierWatcher", WATCHER, "StatusNotifierItemUnregistered",
                                 GLib.Variant("(s)", (item,)))
        self.emit("item-removed", item)


def _split(item):
    i = item.find("/")
    return (item[:i], item[i:]) if i > 0 else (item, "/StatusNotifierItem")


class TrayItem(GObject.Object):
    """Client-side state of one SNI item, shared by all taskbars."""

    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    def __init__(self, item):
        super().__init__()
        self.item = item
        self.name, self.path = _split(item)
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self.props = {}
        self.menu = None
        self._sub = self.bus.signal_subscribe(self.name, ITEM_IFACE, None, self.path, None,
                                              Gio.DBusSignalFlags.NONE, self._on_signal)
        self._refresh_id = 0
        self.refresh()

    def destroy(self):
        self.bus.signal_unsubscribe(self._sub)
        if self.menu:
            self.menu.destroy()

    def _on_signal(self, *args):
        if not self._refresh_id:
            self._refresh_id = GLib.timeout_add(50, self._do_refresh)

    def _do_refresh(self):
        self._refresh_id = 0
        self.refresh()
        return False

    def refresh(self):
        self.bus.call(self.name, self.path, "org.freedesktop.DBus.Properties", "GetAll",
                      GLib.Variant("(s)", (ITEM_IFACE,)), None, Gio.DBusCallFlags.NONE, 3000, None,
                      self._on_props)

    def _on_props(self, bus, res):
        try:
            (props,) = bus.call_finish(res).unpack()
        except GLib.Error:
            return
        self.props = props
        menu_path = props.get("Menu")
        if menu_path and menu_path != "/" and self.menu is None:
            self.menu = DBusMenu(self.bus, self.name, menu_path)
        self.emit("changed")

    # ---- presentation ----------------------------------------------------

    @property
    def status(self):
        return self.props.get("Status", "Active")

    @property
    def title(self):
        tip = self.props.get("ToolTip")
        if tip and len(tip) >= 3 and tip[2]:
            return tip[2] + (f"\n{tip[3]}" if len(tip) > 3 and tip[3] else "")
        return self.props.get("Title") or self.props.get("Id") or ""

    def paintable(self, size, scale):
        key = "AttentionIconName" if self.status == "NeedsAttention" else "IconName"
        name = self.props.get(key) or self.props.get("IconName")
        display = Gdk.Display.get_default()
        theme = Gtk.IconTheme.get_for_display(display)
        theme_path = self.props.get("IconThemePath")
        if theme_path and theme_path not in theme.get_search_path():
            theme.add_search_path(theme_path)
        if name:
            if name.startswith("/"):
                try:
                    return Gdk.Texture.new_from_filename(name)
                except GLib.Error:
                    pass
            elif theme.has_icon(name):
                return theme.lookup_icon(name, None, size, scale, Gtk.TextDirection.NONE, 0)
        pixmaps = self.props.get("AttentionIconPixmap" if self.status == "NeedsAttention" else "IconPixmap") \
            or self.props.get("IconPixmap")
        if pixmaps:
            want = size * scale
            w, h, data = min(pixmaps, key=lambda p: (abs(p[0] - want), -p[0]))
            data = bytes(data)
            if len(data) >= w * h * 4:
                # ARGB32 network byte order -> RGBA
                rgba = bytearray(len(data))
                rgba[0::4], rgba[1::4], rgba[2::4], rgba[3::4] = data[1::4], data[2::4], data[3::4], data[0::4]
                pb = GdkPixbuf.Pixbuf.new_from_bytes(GLib.Bytes.new(bytes(rgba)), GdkPixbuf.Colorspace.RGB,
                                                     True, 8, w, h, w * 4)
                return Gdk.Texture.new_for_pixbuf(pb)
        return theme.lookup_icon("application-x-executable-symbolic", None, size, scale,
                                 Gtk.TextDirection.NONE, 0)

    def activate(self, x=0, y=0):
        self._call("Activate", x, y, fallback_menu=True)

    def secondary_activate(self, x=0, y=0):
        self._call("SecondaryActivate", x, y)

    def scroll(self, delta, orientation):
        self.bus.call(self.name, self.path, ITEM_IFACE, "Scroll", GLib.Variant("(is)", (delta, orientation)),
                      None, Gio.DBusCallFlags.NONE, 1000, None, None)

    def _call(self, method, x, y, fallback_menu=False):
        def done(bus, res):
            try:
                bus.call_finish(res)
            except GLib.Error:
                if fallback_menu:
                    self.emit("changed")
        self.bus.call(self.name, self.path, ITEM_IFACE, method, GLib.Variant("(ii)", (x, y)), None,
                      Gio.DBusCallFlags.NONE, 1000, None, done)


class TrayModel(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.items = {}
        w = Watcher.get()
        w.connect("item-added", lambda w, i: self._add(i))
        w.connect("item-removed", lambda w, i: self._remove(i))
        for i in w.items:
            self._add(i)

    def _add(self, item):
        if item in self.items:
            return
        ti = TrayItem(item)
        ti.connect("changed", lambda *_: self.emit("changed"))
        self.items[item] = ti
        self.emit("changed")

    def _remove(self, item):
        ti = self.items.pop(item, None)
        if ti:
            ti.destroy()
            self.emit("changed")

    def visible_items(self):
        return [i for i in self.items.values() if i.props]


class TrayIcon(Gtk.Button):
    def __init__(self, item):
        super().__init__()
        self.item = item
        self.add_css_class("tray-icon")
        self.add_css_class("taskbar-button")
        self.image = Gtk.Image(pixel_size=16)
        self.set_child(self.image)
        self._popover = None
        click = Gtk.GestureClick(button=0)
        click.connect("released", self._on_click)
        self.add_controller(click)
        scroll = Gtk.EventControllerScroll(flags=Gtk.EventControllerScrollFlags.BOTH_AXES
                                           | Gtk.EventControllerScrollFlags.DISCRETE)
        scroll.connect("scroll", lambda c, dx, dy: (item.scroll(int(dy * 120), "vertical") if dy else
                                                    item.scroll(int(dx * 120), "horizontal"), True)[1])
        self.add_controller(scroll)
        self._hid = item.connect("changed", lambda *_: self.update())
        self.connect("destroy", lambda *_: item.disconnect(self._hid))
        self.update()

    def update(self):
        self.image.set_from_paintable(self.item.paintable(16, self.get_scale_factor() or 1))
        self.set_tooltip_text(self.item.title)

    def _on_click(self, gesture, n, x, y):
        b = gesture.get_current_button()
        if b == 1:
            if self.item.props.get("ItemIsMenu") and self.item.menu:
                self.show_menu()
            else:
                self.item.activate()
        elif b == 2:
            self.item.secondary_activate()
        elif b == 3:
            if self.item.menu:
                self.show_menu()
            else:
                self.item.bus.call(self.item.name, self.item.path, ITEM_IFACE, "ContextMenu",
                                   GLib.Variant("(ii)", (0, 0)), None, Gio.DBusCallFlags.NONE, 1000, None, None)

    def show_menu(self):
        menu = self.item.menu
        menu.about_to_show()
        if self._popover is None:
            self._popover = Gtk.PopoverMenu.new_from_model(menu.model)
            self._popover.set_has_arrow(False)
            self._popover.set_position(Gtk.PositionType.TOP)
            self._popover.add_css_class("wfde-menu")
            self._popover.set_parent(self)
            self.insert_action_group("dbusmenu", menu.actions)
        self._popover.popup()


class Tray(Gtk.Box):
    """Inline tray icons plus the "^" overflow button (Windows 10 style)."""

    def __init__(self, taskbar):
        super().__init__(spacing=0)
        self.add_css_class("tray")
        self.taskbar = taskbar
        self.model = TrayModel.get()
        from wfde.common.config import Config
        self.cfg = Config.get()
        self.chevron = Gtk.MenuButton(icon_name="pan-up-symbolic", has_frame=False)
        self.chevron.add_css_class("taskbar-button")
        self.chevron.add_css_class("tray-chevron")
        self.chevron.set_tooltip_text("Show hidden icons")
        self.overflow = Gtk.FlowBox(selection_mode=Gtk.SelectionMode.NONE, max_children_per_line=5,
                                    min_children_per_line=1, homogeneous=True)
        pop = Gtk.Popover(has_arrow=False)
        pop.add_css_class("wfde-menu")
        pop.add_css_class("tray-overflow")
        pop.set_child(self.overflow)
        self.chevron.set_popover(pop)
        self.inline = Gtk.Box()
        self.append(self.chevron)
        self.append(self.inline)
        self.icons = {}
        self.model.connect("changed", lambda *_: self.rebuild())
        self.cfg.connect("changed", lambda c, k: k == "taskbar.tray_overflow" and self.rebuild())
        self.rebuild()

    def rebuild(self):
        from wfde.shell.surface import clear
        clear(self.inline)
        self.overflow.remove_all()
        items = self.model.visible_items()
        use_overflow = self.cfg["taskbar.tray_overflow"]
        promoted = set(self.cfg.lookup("taskbar.tray_promoted", []) or [])
        for it in items:
            key = it.props.get("Id") or it.item
            # Passive items only go to the overflow, like KDE's hidden icons.
            if it.status == "Passive" or (use_overflow and key not in promoted
                                           and it.status != "NeedsAttention"):
                self.overflow.append(TrayIcon(it))
            else:
                self.inline.append(TrayIcon(it))
        n = 0
        while self.overflow.get_child_at_index(n) is not None:
            n += 1
        self.overflow.set_max_children_per_line(max(1, min(4, n)))
        self.chevron.set_visible(n > 0)
