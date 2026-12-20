"""Shell settings shared by the shell and the Settings app.

Stored as JSON in ~/.config/intide/shell.json. Both processes watch the file,
so a change in Settings shows up in the shell right away. Keys are dotted
paths ("taskbar.alignment"); missing keys fall back to DEFAULTS.
"""

import copy
import json
import os
import tempfile

from gi.repository import Gio, GLib, GObject

from intide import CONFIG_DIR

DEFAULTS = {
    "taskbar": {
        "alignment": "left",          # left (Windows 10) | center (Windows 11)
        "combine": "always",          # always | when_full | never (show labels)
        "task_view": True,
        "buttons_on": "all",          # all | own: which taskbar shows a window
        "current_workspace_only": True,
        "show_desktop": True,
        "tray_overflow": False,       # True: icons go behind the ^ button (Windows 10)
        "touch_keyboard": "auto",     # auto (touchscreen or pen) | always | never: tray button
        "seconds": False,
    },
    "pinned": [
        "org.gnome.Nautilus.desktop", "thunar.desktop", "firefox.desktop",
        "chromium.desktop", "org.gnome.Console.desktop", "kitty.desktop",
    ],
    "touch_keyboard": {
        "show_on_tap": True,          # tapping a text field (finger or pen) shows it
    },
    "start": {
        "pinned": [
            "firefox.desktop", "chromium.desktop", "thunar.desktop", "org.gnome.Nautilus.desktop",
            "kitty.desktop", "foot.desktop", "org.gnome.TextEditor.desktop", "code.desktop",
            "org.intide.Settings.desktop", "org.gnome.Calculator.desktop",
        ],
        "show_recent": True,
        "folders": ["documents", "downloads", "pictures"],
    },
    "notifications": {
        "enabled": True,
        "dnd": False,
        "sounds": True,
        "banner_seconds": 6,
        "muted_apps": [],
    },
    "power": {
        "lock_after": 300,            # seconds idle, 0 = never
        "screen_off_after": 600,
        "suspend_after": 0,
        "suspend_after_battery": 900,
        "lock_on_suspend": True,
        "caffeine": False,            # keep the screen awake; restored at login
    },
    "night_light": {
        "enabled": False,
        "temperature": 4000,
        "schedule": "manual",         # manual | sunset | hours
        "from": "20:00",
        "to": "07:00",
        "latitude": 0.0,
        "longitude": 0.0,
    },
    "appearance": {
        "wallpaper": "",
        "wallpaper_mode": "fill",     # fill | fit | stretch | center
        "wallpaper_color": "#1c3f6e",
        "wallpaper_solid": False,
        "tides": "off",               # off | lunation | lowrise
        "tides_location": "timezone",  # timezone | manual
        "tides_latitude": 0.0,
        "tides_longitude": 0.0,
        "tides_motion": "auto",        # auto | static
        "transparency": True,
        "dark_shell": True,
        "qt_light_scheme": "IntideLight",  # KDE color scheme ids (.colors file names) for Qt apps
        "qt_dark_scheme": "IntideDark",
        "qt_accent": True,            # recolor selection/focus in Qt apps with the accent color
        "title_font_follow": True,    # title bars use the interface font (labwc)
        "title_font": "",             # Pango font string when not following, e.g. "Segoe UI Bold 10"
        "start_logo": "intide",         # intide | distro (from os-release LOGO=)           # taskbar, Start and flyouts stay dark in light mode
    },
    "commands": {
        "terminal": "",
        "file_manager": "",
        "task_manager": "",
        "lock": "intide-lock",
    },
}


def _merge(base, over):
    out = copy.deepcopy(base)
    for k, v in (over or {}).items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = _merge(out[k], v)
        else:
            out[k] = v
    return out


class Config(GObject.Object):
    """Emits "changed" (key) with the dotted top-level+second-level key."""

    __gsignals__ = {
        "changed": (GObject.SignalFlags.RUN_FIRST, None, (str,)),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.path = os.path.join(CONFIG_DIR, "shell.json")
        self._user = {}
        self._data = copy.deepcopy(DEFAULTS)
        self._own_write = False
        self._load()
        os.makedirs(CONFIG_DIR, exist_ok=True)
        self._monitor = Gio.File.new_for_path(self.path).monitor_file(Gio.FileMonitorFlags.NONE, None)
        self._monitor.connect("changed", self._on_file_changed)
        self._reload_id = 0

    def _load(self):
        try:
            with open(self.path) as f:
                self._user = json.load(f)
        except FileNotFoundError:
            # Seed new profiles only. Existing profiles without a Tides key keep their wallpaper.
            self._user = {"appearance": {"tides": "lowrise"}}
        except (OSError, ValueError):
            self._user = {}
        if not isinstance(self._user, dict):
            self._user = {}
        appearance = self._user.get("appearance")
        if isinstance(appearance, dict) and appearance.get("tides") == "almanac":
            appearance["tides"] = "lowrise"
        self._data = _merge(DEFAULTS, self._user)

    def _on_file_changed(self, monitor, file, other, event):
        if event not in (Gio.FileMonitorEvent.CHANGES_DONE_HINT, Gio.FileMonitorEvent.CREATED,
                         Gio.FileMonitorEvent.MOVED_IN, Gio.FileMonitorEvent.RENAMED):
            return
        if self._reload_id:
            GLib.source_remove(self._reload_id)
        self._reload_id = GLib.timeout_add(50, self._reload)

    def _reload(self):
        self._reload_id = 0
        old = self._data
        self._load()
        for key in self._diff(old, self._data):
            self.emit("changed", key)
        return False

    @staticmethod
    def _diff(a, b, prefix=""):
        keys = set(a) | set(b)
        for k in sorted(keys):
            va, vb = a.get(k), b.get(k)
            if va == vb:
                continue
            full = f"{prefix}{k}"
            if isinstance(va, dict) and isinstance(vb, dict) and not prefix:
                yield from Config._diff(va, vb, full + ".")
            else:
                yield full

    def __getitem__(self, key):
        node = self._data
        for part in key.split("."):
            node = node[part]
        return node

    def lookup(self, key, default=None):
        try:
            return self[key]
        except (KeyError, TypeError):
            return default

    def set(self, key, value):
        if self.lookup(key) == value:
            return
        parts = key.split(".")
        user = copy.deepcopy(self._user)
        node = user
        for p in parts[:-1]:
            node = node.setdefault(p, {})
        node[parts[-1]] = copy.deepcopy(value)
        self._save(user)
        self._user = user
        self._data = _merge(DEFAULTS, user)
        self.emit("changed", key)

    def _save(self, user):
        directory = os.path.dirname(self.path)
        os.makedirs(directory, exist_ok=True)
        # shell.json may contain precise coordinates. Never expose them via umask.
        tmp = tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False)
        try:
            with tmp:
                json.dump(user, tmp, indent=2, sort_keys=True)
            os.replace(tmp.name, self.path)
        except (OSError, ValueError, TypeError):
            os.unlink(tmp.name)
            raise
