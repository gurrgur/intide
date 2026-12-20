"""Installed applications: listing, matching windows to apps, launching."""

import os
import re
import shlex

from gi.repository import Gio, GLib, GObject


def _norm(s):
    return re.sub(r"[^a-z0-9]", "", (s or "").lower())


class Apps(GObject.Object):
    """Cache of desktop entries, refreshed when the installed set changes."""

    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self._monitor = Gio.AppInfoMonitor.get()
        self._monitor.connect("changed", self._on_changed)
        self._refresh_id = 0
        self._load()

    def _on_changed(self, *_):
        if self._refresh_id:
            GLib.source_remove(self._refresh_id)
        self._refresh_id = GLib.timeout_add(500, self._refresh)

    def _refresh(self):
        self._refresh_id = 0
        self._load()
        self.emit("changed")
        return False

    def _load(self):
        self.all = [a for a in Gio.AppInfo.get_all() if isinstance(a, Gio.DesktopAppInfo)]
        self.visible = sorted((a for a in self.all if a.should_show()),
                              key=lambda a: (a.get_display_name() or "").lower())
        self.by_id = {a.get_id(): a for a in self.all}
        self._match_cache = {}
        self._index = {}
        for a in self.all:
            keys = {a.get_id()[:-8] if a.get_id().endswith(".desktop") else a.get_id(),
                    a.get_startup_wm_class(), a.get_executable() and os.path.basename(a.get_executable())}
            for k in keys:
                if k:
                    # Prefer visible entries over hidden helpers with the same key.
                    nk = _norm(k)
                    if nk not in self._index or (a.should_show() and not self._index[nk].should_show()):
                        self._index[nk] = a

    def lookup(self, desktop_id):
        if not desktop_id:
            return None
        if not desktop_id.endswith(".desktop"):
            desktop_id += ".desktop"
        a = self.by_id.get(desktop_id)
        if a is None:
            try:
                a = Gio.DesktopAppInfo.new(desktop_id)
            except TypeError:
                a = None
        return a

    def for_app_id(self, app_id):
        """Best desktop entry for a Wayland app_id / X11 WM_CLASS."""
        if not app_id:
            return None
        if app_id in self._match_cache:
            return self._match_cache[app_id]
        a = (self.lookup(app_id) or self.lookup(app_id.lower())
             or self._index.get(_norm(app_id)))
        if a is None and "." in app_id:
            a = self._index.get(_norm(app_id.rsplit(".", 1)[-1]))
        if a is None:
            # Last resort: GIO's search (by name, exec, keywords).
            for group in Gio.DesktopAppInfo.search(app_id):
                for did in group:
                    cand = self.lookup(did)
                    if cand:
                        a = cand
                        break
                if a:
                    break
        self._match_cache[app_id] = a
        return a

    def search(self, text, limit=24):
        """Rank visible apps for the start menu search."""
        text = text.strip().lower()
        if not text:
            return []
        scored = []
        for a in self.visible:
            name = (a.get_display_name() or "").lower()
            score = None
            if name.startswith(text):
                score = 0
            elif any(w.startswith(text) for w in name.split()):
                score = 1
            elif text in name:
                score = 2
            else:
                hay = " ".join(filter(None, [a.get_generic_name(), a.get_description(),
                                             " ".join(a.get_keywords() or []),
                                             a.get_executable()])).lower()
                if text in hay:
                    score = 3
            if score is not None:
                scored.append((score, name, a))
        scored.sort(key=lambda t: (t[0], t[1]))
        return [a for _, _, a in scored[:limit]]


def icon_for(app_info, app_id=None):
    """A Gio.Icon for an app (or a guess from the app_id)."""
    if app_info is not None and app_info.get_icon() is not None:
        return app_info.get_icon()
    if app_id:
        return Gio.ThemedIcon.new_with_default_fallbacks(app_id.lower())
    return Gio.ThemedIcon.new("application-x-executable")


# ---- launching -----------------------------------------------------------

def _systemd_scope(name, pid):
    """Move a launched app into its own systemd scope (like GNOME does), so it
    is not part of the shell's service and survives a shell restart."""
    try:
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        unit = f"app-intide-{re.sub(r'[^A-Za-z0-9_.-]', '_', name)}-{pid}.scope"
        props = GLib.Variant("a(sv)", [
            ("PIDs", GLib.Variant("au", [pid])),
            ("CollectMode", GLib.Variant("s", "inactive-or-failed")),
        ])
        bus.call("org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                 "org.freedesktop.systemd1.Manager", "StartTransientUnit",
                 GLib.Variant.new_tuple(GLib.Variant("s", unit), GLib.Variant("s", "fail"),
                                        props, GLib.Variant("a(sa(sv))", [])),
                 None, Gio.DBusCallFlags.NONE, -1, None, None, None)
    except GLib.Error:
        pass


def _context():
    from gi.repository import Gdk
    display = Gdk.Display.get_default()
    if display is None:
        return None
    ctx = display.get_app_launch_context()
    # Never hand the shell's gtk4-layer-shell preload to apps (see shell/app.py).
    if "libgtk4-layer-shell" in os.environ.get("LD_PRELOAD", ""):
        ctx.unsetenv("LD_PRELOAD")
    return ctx


def launch(app_info, uris=None, action=None):
    if app_info is None:
        return False
    name = (app_info.get_id() or "app").removesuffix(".desktop")
    try:
        if action:
            app_info.launch_action(action, _context())
            return True
        app_info.launch_uris_as_manager(
            uris or [], _context(), GLib.SpawnFlags.SEARCH_PATH,
            None, None, lambda info, pid, *_: _systemd_scope(name, pid), None)
        return True
    except GLib.Error as e:
        print(f"intide: failed to launch {name}: {e.message}")
        return False


def spawn(command, name=None):
    """Run a shell command line detached in its own scope."""
    if isinstance(command, str):
        argv = ["/bin/sh", "-c", command]
        name = name or (shlex.split(command) or ["cmd"])[0]
    else:
        argv = list(command)
        name = name or os.path.basename(argv[0])
    try:
        pid, *_ = GLib.spawn_async(argv, flags=GLib.SpawnFlags.SEARCH_PATH | GLib.SpawnFlags.DO_NOT_REAP_CHILD)
        GLib.child_watch_add(GLib.PRIORITY_DEFAULT, pid, lambda *a: None)
        _systemd_scope(os.path.basename(name), pid)
        return True
    except GLib.Error as e:
        print(f"intide: failed to run {argv}: {e.message}")
        return False


def preferred(kind):
    """Desktop entry for a role: terminal, file_manager, browser, task_manager."""
    from intide.common.config import Config
    custom = Config.get().lookup(f"commands.{kind}")
    if custom:
        return custom
    apps = Apps.get()
    if kind == "file_manager":
        a = Gio.AppInfo.get_default_for_type("inode/directory", False)
        return a
    if kind == "browser":
        return Gio.AppInfo.get_default_for_uri_scheme("https")
    candidates = {
        "terminal": ["org.gnome.Console", "org.gnome.Terminal", "kitty", "foot", "Alacritty",
                     "org.wezfurlong.wezterm", "xfce4-terminal", "org.kde.konsole"],
        "task_manager": ["io.missioncenter.MissionCenter", "org.gnome.SystemMonitor",
                         "gnome-system-monitor", "xfce4-taskmanager", "htop", "btop"],
    }.get(kind, [])
    for c in candidates:
        a = apps.lookup(c)
        if a:
            return a
    return None


def launch_preferred(kind, uris=None):
    target = preferred(kind)
    if isinstance(target, str):
        return spawn(target)
    if target is not None:
        return launch(target, uris)
    return False


def open_uri(uri):
    try:
        Gio.AppInfo.launch_default_for_uri(uri, _context())
    except GLib.Error as e:
        print(f"intide: cannot open {uri}: {e.message}")
