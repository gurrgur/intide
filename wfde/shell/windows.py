"""Model of open windows, fed by compositor backend events."""

from gi.repository import GLib, GObject

from wfde.common.ipc import IPCError, Wayfire


class Window:
    __slots__ = ("id", "app_id", "title", "minimized", "activated", "output", "outputs", "geometry",
                 "parent", "pid", "fullscreen", "sticky", "order", "focus_ts")

    def __init__(self, v, order):
        self.id = v["id"]
        self.order = order
        self.update(v)

    def update(self, v):
        self.app_id = v.get("app-id") or ""
        self.title = v.get("title") or ""
        self.minimized = bool(v.get("minimized"))
        self.activated = bool(v.get("activated"))
        self.output = v.get("output-name")
        self.outputs = frozenset(v.get("output-names", [self.output] if self.output else []))
        self.geometry = v.get("geometry") or {}
        self.parent = v.get("parent", -1)
        self.pid = v.get("pid")
        self.fullscreen = bool(v.get("fullscreen"))
        self.sticky = bool(v.get("sticky"))
        self.focus_ts = v.get("last-focus-timestamp", 0)


def is_task(v):
    """Windows that get a taskbar button: mapped toplevels without a parent."""
    return (v and v.get("type") == "toplevel" and v.get("role") == "toplevel"
            and v.get("mapped", True) and v.get("parent", -1) in (-1, None)
            and v.get("layer") in (None, "workspace"))


class WindowTracker(GObject.Object):
    """Signals: "changed" (structure, titles, states); "focus" ()."""

    __gsignals__ = {
        "changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
        "action": (GObject.SignalFlags.RUN_FIRST, None, (str,)),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.ipc = Wayfire.get()
        self.windows = {}
        self.outputs = {}       # name -> output json
        self._order = 0
        self._emit_id = 0
        if not self.ipc.available:
            return
        self.ipc.connect("event", self._on_event)
        self.ipc.connect("disconnected", self._on_disconnected)
        self.reload()
        try:
            self.ipc.watch()
        except (IPCError, OSError) as e:
            print(f"wfde: cannot watch compositor events: {e}")

    def _on_disconnected(self, *_):
        self.windows.clear()
        self.outputs.clear()
        self._changed()

    def reload(self):
        self.outputs = {o["name"]: o for o in self.ipc.list_outputs()}
        seen = set()
        for v in self.ipc.list_views():
            if not is_task(v):
                continue
            seen.add(v["id"])
            w = self.windows.get(v["id"])
            if w is None:
                self._order += 1
                self.windows[v["id"]] = Window(v, self._order)
            else:
                w.update(v)
        for wid in list(self.windows):
            if wid not in seen:
                del self.windows[wid]
        self._changed()

    def _changed(self):
        if not self._emit_id:
            self._emit_id = GLib.idle_add(self._emit)

    def _emit(self):
        self._emit_id = 0
        self.emit("changed")
        return False

    def _on_event(self, ipc, name, msg):
        if name == "wfde-action#":
            self.emit("action", msg.get("action", ""))
            return
        if name in ("output-added", "output-removed", "output-layout-changed",
                    "wset-workspace-changed", "output-wset-changed"):
            self.reload()
            return
        v = msg.get("view")
        if name == "view-focused":
            fid = v.get("id") if v else None
            for w in self.windows.values():
                w.activated = (w.id == fid)
            if v and is_task(v) and fid in self.windows:
                self.windows[fid].update(v)
            self._changed()
            return
        if not v:
            return
        vid = v.get("id")
        if name == "view-unmapped":
            if self.windows.pop(vid, None) is not None:
                self._changed()
            return
        if is_task(v):
            w = self.windows.get(vid)
            if w is None:
                if name == "view-mapped" or v.get("mapped"):
                    self._order += 1
                    self.windows[vid] = Window(v, self._order)
                    self._changed()
                return
            before = (w.app_id, w.title, w.minimized, w.activated, w.outputs, w.fullscreen,
                      self.on_current_workspace(w))
            w.update(v)
            if name == "view-focused":
                w.activated = True
            after = (w.app_id, w.title, w.minimized, w.activated, w.outputs, w.fullscreen,
                     self.on_current_workspace(w))
            if before != after:
                self._changed()
        elif vid in self.windows:
            # e.g. became a child or changed role
            del self.windows[vid]
            self._changed()

    # ---- queries ---------------------------------------------------------

    def on_output(self, w, name):
        return not self.ipc.supports("output-membership") or name in w.outputs

    def on_current_workspace(self, w):
        if not (self.ipc.supports("workspace-membership") and
                self.ipc.supports("window-geometry")):
            return True
        if w.sticky:
            return True
        o = self.outputs.get(w.output)
        g = w.geometry
        if not o or not g:
            return True
        og = o.get("geometry", {})
        ow, oh = og.get("width", 1), og.get("height", 1)
        cx = g.get("x", 0) + g.get("width", 0) / 2
        cy = g.get("y", 0) + g.get("height", 0) / 2
        return 0 <= cx < ow and 0 <= cy < oh

    def active(self):
        for w in self.windows.values():
            if w.activated:
                return w
        return None

    def output_info(self, name):
        return self.outputs.get(name)

    # ---- actions ---------------------------------------------------------

    def toggle(self, w):
        self.ipc.try_call("wfde/toggle", {"id": w.id})

    def activate(self, w):
        self.ipc.try_call("wfde/activate", {"id": w.id})

    def minimize(self, w):
        self.ipc.try_call("wfde/minimize", {"id": w.id})

    def close(self, w):
        self.ipc.try_call("window-rules/close-view", {"id": w.id})

    def set_hints(self, hints):
        if hints and self.ipc.supports("minimize-hints"):
            self.ipc.try_call("wfde/set-minimize-hints", {"hints": hints})
