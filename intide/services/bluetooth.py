"""BlueZ over D-Bus: adapter power/discovery, devices, pairing agent."""

from gi.repository import Gio, GLib, GObject

BLUEZ = "org.bluez"
ADAPTER = "org.bluez.Adapter1"
DEVICE = "org.bluez.Device1"
BATTERY = "org.bluez.Battery1"

AGENT_XML = """
<node><interface name="org.bluez.Agent1">
  <method name="Release"/>
  <method name="RequestPinCode"><arg type="o" direction="in"/><arg type="s" direction="out"/></method>
  <method name="DisplayPinCode"><arg type="o" direction="in"/><arg type="s" direction="in"/></method>
  <method name="RequestPasskey"><arg type="o" direction="in"/><arg type="u" direction="out"/></method>
  <method name="DisplayPasskey"><arg type="o" direction="in"/><arg type="u" direction="in"/><arg type="q" direction="in"/></method>
  <method name="RequestConfirmation"><arg type="o" direction="in"/><arg type="u" direction="in"/></method>
  <method name="RequestAuthorization"><arg type="o" direction="in"/></method>
  <method name="AuthorizeService"><arg type="o" direction="in"/><arg type="s" direction="in"/></method>
  <method name="Cancel"/>
</interface></node>
"""

ICONS = {
    "audio-headset": "audio-headset-symbolic", "audio-headphones": "audio-headphones-symbolic",
    "audio-card": "audio-speakers-symbolic", "input-mouse": "input-mouse-symbolic",
    "input-keyboard": "input-keyboard-symbolic", "input-gaming": "input-gaming-symbolic",
    "input-tablet": "input-tablet-symbolic", "phone": "phone-symbolic",
    "computer": "computer-symbolic", "video-display": "video-display-symbolic",
}


class Device:
    def __init__(self, path, props):
        self.path = path
        self.props = props

    def __getattr__(self, name):
        try:
            return self.__dict__["props"][name]
        except KeyError:
            raise AttributeError(name)

    @property
    def name(self):
        return self.props.get("Alias") or self.props.get("Name") or self.props.get("Address", "Device")

    @property
    def icon(self):
        return ICONS.get(self.props.get("Icon", ""), "bluetooth-symbolic")

    @property
    def paired(self):
        return bool(self.props.get("Paired"))

    @property
    def connected(self):
        return bool(self.props.get("Connected"))

    @property
    def battery(self):
        return self.props.get("Percentage")


class Bluetooth(GObject.Object):
    """Signals: "changed"; "agent-request" (kind, device_name, value, reply_fn)."""

    __gsignals__ = {
        "changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
        "agent-request": (GObject.SignalFlags.RUN_FIRST, None, (str, str, str, object)),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.objects = {}   # path -> {iface: props}
        self.bus = None
        self._emit_id = 0
        self._agent_id = 0
        self.busy = set()   # device paths with a pending connect/pair
        try:
            self.bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        except GLib.Error:
            return
        Gio.bus_watch_name_on_connection(self.bus, BLUEZ, Gio.BusNameWatcherFlags.NONE,
                                         self._on_appeared, self._on_vanished)

    # ---- object tracking -----------------------------------------------

    def _on_appeared(self, bus, name, owner):
        self._subs = [
            bus.signal_subscribe(BLUEZ, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", None,
                                 None, Gio.DBusSignalFlags.NONE, self._on_added),
            bus.signal_subscribe(BLUEZ, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", None,
                                 None, Gio.DBusSignalFlags.NONE, self._on_removed),
            bus.signal_subscribe(BLUEZ, "org.freedesktop.DBus.Properties", "PropertiesChanged", None,
                                 None, Gio.DBusSignalFlags.NONE, self._on_props),
        ]
        bus.call(BLUEZ, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", None, None,
                 Gio.DBusCallFlags.NONE, -1, None, self._on_objects)

    def _on_vanished(self, bus, name):
        self.objects = {}
        for s in getattr(self, "_subs", []):
            bus.signal_unsubscribe(s)
        self._subs = []
        self._changed()

    def _on_objects(self, bus, res):
        try:
            (objs,) = bus.call_finish(res).unpack()
        except GLib.Error:
            return
        self.objects = {p: dict(i) for p, i in objs.items()}
        self._register_agent()
        self._changed()

    def _on_added(self, bus, sender, path, iface, signal, params):
        p, ifaces = params.unpack()
        self.objects.setdefault(p, {}).update(ifaces)
        self._changed()

    def _on_removed(self, bus, sender, path, iface, signal, params):
        p, ifaces = params.unpack()
        o = self.objects.get(p, {})
        for i in ifaces:
            o.pop(i, None)
        if not o:
            self.objects.pop(p, None)
        self._changed()

    def _on_props(self, bus, sender, path, iface, signal, params):
        i, changed, invalidated = params.unpack()
        if path in self.objects and i in self.objects[path]:
            self.objects[path][i].update(changed)
            self._changed()

    def _changed(self):
        if not self._emit_id:
            self._emit_id = GLib.idle_add(self._emit)

    def _emit(self):
        self._emit_id = 0
        self.emit("changed")
        return False

    # ---- state ---------------------------------------------------------

    def adapter(self):
        for p, i in self.objects.items():
            if ADAPTER in i:
                return p, i[ADAPTER]
        return None, {}

    @property
    def available(self):
        return self.adapter()[0] is not None

    @property
    def powered(self):
        return bool(self.adapter()[1].get("Powered"))

    @property
    def discovering(self):
        return bool(self.adapter()[1].get("Discovering"))

    def devices(self):
        out = []
        for p, i in self.objects.items():
            if DEVICE in i:
                props = dict(i[DEVICE])
                if BATTERY in i:
                    props["Percentage"] = i[BATTERY].get("Percentage")
                out.append(Device(p, props))
        return sorted(out, key=lambda d: (not d.connected, not d.paired, d.name.lower()))

    # ---- control -------------------------------------------------------

    def _call(self, path, iface, method, args=None, done=None):
        def finish(bus, res):
            err = None
            try:
                bus.call_finish(res)
            except GLib.Error as e:
                err = Gio.DBusError.get_remote_error(e) or e.message
                print(f"intide: bluetooth {method}: {e.message}")
            if done:
                done(err)
        self.bus.call(BLUEZ, path, iface, method, args, None, Gio.DBusCallFlags.NONE, 60000, None, finish)

    def set_powered(self, on):
        path, _ = self.adapter()
        if path:
            self.bus.call(BLUEZ, path, "org.freedesktop.DBus.Properties", "Set",
                          GLib.Variant("(ssv)", (ADAPTER, "Powered", GLib.Variant("b", on))),
                          None, Gio.DBusCallFlags.NONE, -1, None, None)

    def start_discovery(self):
        path, _ = self.adapter()
        if path and not self.discovering:
            self._call(path, ADAPTER, "StartDiscovery")

    def stop_discovery(self):
        path, _ = self.adapter()
        if path and self.discovering:
            self._call(path, ADAPTER, "StopDiscovery")

    def _busy(self, dev, done):
        self.busy.add(dev.path)
        self._changed()

        def finish(err):
            self.busy.discard(dev.path)
            self._changed()
            if done:
                done(err)
        return finish

    def connect_device(self, dev, done=None):
        finish = self._busy(dev, done)
        if not dev.paired:
            def paired(err):
                if err:
                    finish(err)
                    return
                self._call(dev.path, "org.freedesktop.DBus.Properties", "Set",
                           GLib.Variant("(ssv)", (DEVICE, "Trusted", GLib.Variant("b", True))))
                self._call(dev.path, DEVICE, "Connect", None, finish)
            self._call(dev.path, DEVICE, "Pair", None, paired)
        else:
            self._call(dev.path, DEVICE, "Connect", None, finish)

    def disconnect_device(self, dev, done=None):
        self._call(dev.path, DEVICE, "Disconnect", None, self._busy(dev, done))

    def remove_device(self, dev):
        path, _ = self.adapter()
        if path:
            self._call(path, ADAPTER, "RemoveDevice", GLib.Variant("(o)", (dev.path,)))

    # ---- pairing agent ---------------------------------------------------

    def _register_agent(self):
        if self._agent_id or self.bus is None:
            return
        info = Gio.DBusNodeInfo.new_for_xml(AGENT_XML)
        try:
            self._agent_id = self.bus.register_object("/org/intide/bluetooth_agent", info.interfaces[0],
                                                      self._on_agent_call, None, None)
        except GLib.Error as e:
            print(f"intide: bluetooth agent: {e.message}")
            return
        args = GLib.Variant("(os)", ("/org/intide/bluetooth_agent", "KeyboardDisplay"))
        self._call("/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", args,
                   lambda err: err is None and self._call(
                       "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent",
                       GLib.Variant("(o)", ("/org/intide/bluetooth_agent",))))

    def _device_name(self, path):
        return Device(path, dict(self.objects.get(path, {}).get(DEVICE, {}))).name

    def _on_agent_call(self, conn, sender, path, iface, method, params, inv):
        args = params.unpack()
        reject = lambda: inv.return_dbus_error("org.bluez.Error.Rejected", "Rejected by user")

        if method in ("Release", "Cancel"):
            inv.return_value(None)
            if method == "Cancel":
                self.emit("agent-request", "cancel", "", "", None)
            return
        name = self._device_name(args[0]) if args else ""
        if method == "RequestConfirmation":
            code = f"{args[1]:06d}"
            self.emit("agent-request", "confirm", name, code,
                      lambda ok, *_: inv.return_value(None) if ok else reject())
        elif method in ("RequestAuthorization", "AuthorizeService"):
            self.emit("agent-request", "authorize", name, "",
                      lambda ok, *_: inv.return_value(None) if ok else reject())
        elif method == "RequestPinCode":
            self.emit("agent-request", "pin", name, "",
                      lambda ok, value="": inv.return_value(GLib.Variant("(s)", (value,))) if ok else reject())
        elif method == "RequestPasskey":
            self.emit("agent-request", "passkey", name, "",
                      lambda ok, value="0": inv.return_value(GLib.Variant("(u)", (int(value or 0),)))
                      if ok else reject())
        elif method in ("DisplayPinCode", "DisplayPasskey"):
            code = args[1] if method == "DisplayPinCode" else f"{args[1]:06d}"
            self.emit("agent-request", "display", name, str(code), None)
            inv.return_value(None)
        else:
            reject()
