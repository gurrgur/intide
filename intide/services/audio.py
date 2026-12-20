"""Audio devices and volume through WirePlumber (the same API GNOME-like
shells use): default sink/source, per-device and per-app volume."""

import gi

from gi.repository import GLib, GObject

try:
    gi.require_version("Wp", "0.5")
    from gi.repository import Wp
except (ValueError, ImportError):  # WirePlumber GI not installed
    Wp = None

SINK, SOURCE = "Audio/Sink", "Audio/Source"
STREAM_OUT = "Stream/Output/Audio"


class Node:
    __slots__ = ("id", "name", "description", "media_class", "app_name", "icon", "volume", "mute")

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))


class Audio(GObject.Object):
    """Signals: "changed" — any volume/mute/default/device change."""

    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.ready = False
        self.nodes = {}
        self._objects = {}
        self._core = None
        self._mixer = None
        self._defaults = None
        self._om = None
        self._pending = 0
        self._emit_id = 0
        if Wp is None:
            return
        Wp.init(Wp.InitFlags.ALL)
        self._core = Wp.Core.new(None, None, None)
        self._core.connect_after("connected", self._on_connected)
        GObject.Object.connect(self._core, "disconnected", self._on_disconnected)
        self._core.connect()

    # ---- setup -------------------------------------------------------

    def _on_connected(self, core):
        mods = ["libwireplumber-module-default-nodes-api", "libwireplumber-module-mixer-api"]
        self._pending = len(mods)
        for m in mods:
            core.load_component(m, "module", None, None, None, self._on_loaded, m)

    def _on_disconnected(self, core):
        self.ready = False
        self.nodes = {}
        self._schedule_emit()
        GLib.timeout_add_seconds(2, lambda: (core.connect(), False)[1])

    def _on_loaded(self, core, res, module):
        try:
            core.load_component_finish(res)
        except GLib.Error as e:
            if "already" not in e.message:
                print(f"intide: audio: {module}: {e.message}")
        plugin = Wp.Plugin.find(core, module.replace("libwireplumber-module-", ""))
        if plugin:
            plugin.activate(Wp.PluginFeatures.ENABLED, None, self._on_activated)
        else:
            self._on_activated(None, None)

    def _on_activated(self, plugin, res):
        if plugin is not None:
            try:
                plugin.activate_finish(res)
            except GLib.Error as e:
                print(f"intide: audio: {e.message}")
        self._pending -= 1
        if self._pending:
            return
        self._mixer = Wp.Plugin.find(self._core, "mixer-api")
        self._defaults = Wp.Plugin.find(self._core, "default-nodes-api")
        if self._mixer:
            self._mixer.set_property("scale", 1)  # cubic, like pavucontrol/GNOME
            self._mixer.connect("changed", lambda *_: self._refresh())
        if self._defaults:
            self._defaults.connect("changed", lambda *_: self._refresh())
        om = Wp.ObjectManager.new()
        om.add_interest_full(Wp.ObjectInterest.new_type(Wp.Node))
        om.request_object_features(Wp.Node, Wp.OBJECT_FEATURES_ALL)
        om.connect("object-added", self._on_object_added)
        om.connect("object-removed", self._on_object_removed)
        om.connect("installed", lambda *_: self._on_installed())
        self._om = om
        self._core.install_object_manager(om)

    def _on_installed(self):
        self.ready = True
        self._refresh()

    # ---- state -------------------------------------------------------

    # Wp.Iterator.next() has a GValue out argument PyGObject can't handle,
    # so track the objects from the added/removed signals instead.
    def _on_object_added(self, om, obj):
        self._objects[id(obj)] = obj
        self._refresh()

    def _on_object_removed(self, om, obj):
        self._objects.pop(id(obj), None)
        self._refresh()

    def _iter_nodes(self):
        return list(self._objects.values())

    def _read_volume(self, nid):
        if not self._mixer:
            return 1.0, False
        v = self._mixer.emit("get-volume", nid)
        if v is None:
            return 1.0, False
        d = v.unpack()
        return float(d.get("volume", 1.0)), bool(d.get("mute", False))

    def _refresh(self):
        if not self._om or not self.ready:
            return
        nodes = {}
        for n in self._iter_nodes():
            def prop(key, n=n):
                return Wp.PipewireObject.get_property(n, key)
            mc = prop("media.class") or ""
            if mc not in (SINK, SOURCE, STREAM_OUT):
                continue
            nid = n.get_bound_id()
            vol, mute = self._read_volume(nid)
            nodes[nid] = Node(
                id=nid, name=prop("node.name"),
                description=(prop("node.description") or prop("node.nick")
                             or prop("node.name") or "Unknown"),
                media_class=mc,
                app_name=prop("application.name") or prop("media.name"),
                icon=prop("application.icon-name") or prop("application.process.binary"),
                volume=vol, mute=mute)
        self.nodes = nodes
        self._schedule_emit()

    def _schedule_emit(self):
        if not self._emit_id:
            self._emit_id = GLib.idle_add(self._do_emit)

    def _do_emit(self):
        self._emit_id = 0
        self.emit("changed")
        return False

    def default_id(self, media_class=SINK):
        if not self._defaults:
            return None
        nid = self._defaults.emit("get-default-node", media_class)
        return nid if nid and nid != 0xFFFFFFFF else None

    def default(self, media_class=SINK):
        return self.nodes.get(self.default_id(media_class))

    def devices(self, media_class=SINK):
        return sorted((n for n in self.nodes.values() if n.media_class == media_class),
                      key=lambda n: n.description.lower())

    def streams(self):
        return [n for n in self.nodes.values() if n.media_class == STREAM_OUT]

    # ---- control -----------------------------------------------------

    def set_volume(self, nid, volume, mute=None):
        if not self._mixer or nid is None:
            return
        d = {"volume": GLib.Variant("d", max(0.0, min(1.5, volume)))}
        if mute is not None:
            d["mute"] = GLib.Variant("b", mute)
        self._mixer.emit("set-volume", nid, GLib.Variant("a{sv}", d))

    def set_mute(self, nid, mute):
        if not self._mixer or nid is None:
            return
        self._mixer.emit("set-volume", nid, GLib.Variant("a{sv}", {"mute": GLib.Variant("b", mute)}))

    def set_default(self, node):
        if self._defaults and node:
            self._defaults.emit("set-default-configured-node-name", node.media_class, node.name)

    def step_default(self, delta, media_class=SINK):
        n = self.default(media_class)
        if n:
            self.set_volume(n.id, min(1.0, max(0.0, n.volume + delta)), mute=False)

    def toggle_mute(self, media_class=SINK):
        n = self.default(media_class)
        if n:
            self.set_mute(n.id, not n.mute)


def volume_icon(node):
    if node is None:
        return "audio-volume-muted-symbolic"
    if node.mute or node.volume <= 0.001:
        return "audio-volume-muted-symbolic"
    if node.volume < 0.34:
        return "audio-volume-low-symbolic"
    if node.volume < 0.67:
        return "audio-volume-medium-symbolic"
    return "audio-volume-high-symbolic"
