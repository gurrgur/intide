"""com.canonical.dbusmenu client: turns an app's tray menu into a
Gio.MenuModel + action group for Gtk.PopoverMenu."""

from gi.repository import Gio, GLib, GObject

IFACE = "com.canonical.dbusmenu"


class DBusMenu(GObject.Object):
    __gsignals__ = {"updated": (GObject.SignalFlags.RUN_FIRST, None, ())}

    def __init__(self, bus, name, path):
        super().__init__()
        self.bus, self.name, self.path = bus, name, path
        self.model = Gio.Menu()
        self.actions = Gio.SimpleActionGroup()
        self._sub = bus.signal_subscribe(name, IFACE, None, path, None, Gio.DBusSignalFlags.NONE,
                                         self._on_signal)
        self.refresh()

    def destroy(self):
        if self._sub:
            self.bus.signal_unsubscribe(self._sub)
            self._sub = 0

    def _on_signal(self, bus, sender, path, iface, signal, params):
        if signal in ("LayoutUpdated", "ItemsPropertiesUpdated"):
            self.refresh()

    def refresh(self):
        self.bus.call(self.name, self.path, IFACE, "GetLayout",
                      GLib.Variant("(iias)", (0, -1, [])), None, Gio.DBusCallFlags.NONE, 3000, None,
                      self._on_layout)

    def about_to_show(self):
        self.bus.call(self.name, self.path, IFACE, "AboutToShow", GLib.Variant("(i)", (0,)), None,
                      Gio.DBusCallFlags.NONE, 1000, None, lambda b, r: self._about_done(b, r))

    def _about_done(self, bus, res):
        try:
            (need_update,) = bus.call_finish(res).unpack()
            if need_update:
                self.refresh()
        except GLib.Error:
            pass

    def _on_layout(self, bus, res):
        try:
            revision, layout = bus.call_finish(res).unpack()
        except GLib.Error as e:
            print(f"wfde: dbusmenu {self.name}: {e.message}")
            return
        for a in self.actions.list_actions():
            self.actions.remove_action(a)
        self.model.remove_all()
        self._fill(self.model, layout[2])
        self.emit("updated")

    def _fill(self, menu, children):
        section = Gio.Menu()
        for child in children:
            cid, props, sub = child
            if not props.get("visible", True):
                continue
            if props.get("type") == "separator":
                if section.get_n_items():
                    menu.append_section(None, section)
                section = Gio.Menu()
                continue
            label = (props.get("label") or "").replace("__", "\0").replace("_", "").replace("\0", "_")
            action_name = f"i{cid}"
            toggle = props.get("toggle-type")
            if toggle in ("checkmark", "radio"):
                act = Gio.SimpleAction.new_stateful(action_name, None,
                                                    GLib.Variant("b", props.get("toggle-state", 0) == 1))
            else:
                act = Gio.SimpleAction.new(action_name, None)
            act.set_enabled(props.get("enabled", True))
            act.connect("activate", lambda a, p, cid=cid: self.click(cid))
            self.actions.add_action(act)
            item = Gio.MenuItem.new(label, f"dbusmenu.{action_name}")
            icon = props.get("icon-name")
            if icon:
                item.set_icon(Gio.ThemedIcon.new(icon))
            if props.get("children-display") == "submenu" or sub:
                submenu = Gio.Menu()
                self._fill(submenu, sub)
                item = Gio.MenuItem.new_submenu(label, submenu)
            section.append_item(item)
        if section.get_n_items():
            menu.append_section(None, section)

    def click(self, cid):
        self.bus.call(self.name, self.path, IFACE, "Event",
                      GLib.Variant("(isvu)", (cid, "clicked", GLib.Variant("i", 0), 0)), None,
                      Gio.DBusCallFlags.NONE, 1000, None, None)
