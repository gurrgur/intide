"""Keyboard shortcuts stored in wayfire.ini.

Wayfire activators look like "<super> <shift> KEY_S", may hold several
alternatives joined by "|" (e.g. "<super> KEY_TAB | wfde:taskview") and
"none" when unbound. Settings edits only the keyboard alternative and keeps
the others (gestures, hot corners, IPC activators, mouse buttons).

Custom shortcuts live in [command] as binding_<id> / command_<id>, with the
display name in name_<id> (the command plugin ignores keys it doesn't know).
"""

import ctypes
import ctypes.util
import re

MODIFIERS = ("super", "ctrl", "alt", "shift")

# (category, [(section, key, title, default)]). Defaults match data/wayfire.ini.
SHORTCUTS = [
    ("System", [
        ("wfde", "start_menu", "Open Start", "<super>"),
        ("command", "binding_search", "Search", "<super> KEY_S"),
        ("wfde", "quick_settings", "Quick settings", "<super> KEY_A"),
        ("wfde", "notification_center", "Notification center", "<super> KEY_N"),
        ("wfde", "settings", "Settings", "<super> KEY_I"),
        ("wfde", "run", "Run dialog", "<super> KEY_R"),
        ("wfde", "power_menu", "Power user menu", "<super> KEY_X"),
        ("wfde", "lock", "Lock screen", "<super> KEY_L"),
        ("command", "binding_taskmgr", "Task Manager", "<ctrl> <shift> KEY_ESC"),
    ]),
    ("Launchers", [
        ("command", "binding_files", "Files", "<super> KEY_E"),
        ("command", "binding_terminal", "Terminal", "<ctrl> <alt> KEY_T"),
    ]),
    ("Screenshots", [
        ("command", "binding_print", "Take a screenshot", "KEY_SYSRQ"),
        ("command", "binding_snip", "Snip an area", "<super> <shift> KEY_S"),
    ]),
    ("Windows", [
        ("core", "close_top_view", "Close window", "<alt> KEY_F4"),
        ("wm-actions", "toggle_maximize", "Maximize or restore", "none"),
        ("wm-actions", "toggle_fullscreen", "Full screen", "<super> <shift> KEY_ENTER"),
        ("wm-actions", "toggle_always_on_top", "Always on top", "none"),
        ("wfde", "show_desktop", "Show desktop", "<super> KEY_D"),
        ("overview", "toggle", "Task view", "<super> KEY_TAB | wfde:taskview"),
        ("alttab", "next", "Switch windows", "<alt> KEY_TAB"),
        ("alttab", "prev", "Switch windows backward", "<alt> <shift> KEY_TAB"),
        ("alttab", "next_app_window", "Switch windows of an app", "<alt> KEY_GRAVE"),
        ("alttab", "prev_app_window", "Switch windows of an app backward", "<alt> <shift> KEY_GRAVE"),
    ]),
    ("Snap", [
        ("grid", "slot_l", "Snap left", "<super> KEY_LEFT"),
        ("grid", "slot_r", "Snap right", "<super> KEY_RIGHT"),
        ("grid", "slot_c", "Maximize", "<super> KEY_UP"),
        ("grid", "restore", "Restore", "<super> KEY_DOWN"),
        ("grid", "slot_tl", "Snap top left", "<super> KEY_KP7"),
        ("grid", "slot_t", "Snap top", "<super> KEY_KP8"),
        ("grid", "slot_tr", "Snap top right", "<super> KEY_KP9"),
        ("grid", "slot_bl", "Snap bottom left", "<super> KEY_KP1"),
        ("grid", "slot_b", "Snap bottom", "<super> KEY_KP2"),
        ("grid", "slot_br", "Snap bottom right", "<super> KEY_KP3"),
    ]),
    ("Desktops and displays", [
        ("vswitch", "binding_left", "Previous desktop", "<super> <ctrl> KEY_LEFT"),
        ("vswitch", "binding_right", "Next desktop", "<super> <ctrl> KEY_RIGHT"),
        ("vswitch", "binding_up", "Desktop above", "none"),
        ("vswitch", "binding_down", "Desktop below", "none"),
        ("vswitch", "with_win_left", "Move window to previous desktop", "<super> <ctrl> <shift> KEY_LEFT"),
        ("vswitch", "with_win_right", "Move window to next desktop", "<super> <ctrl> <shift> KEY_RIGHT"),
        ("oswitch", "prev_output_with_win", "Move window to previous display", "<super> <shift> KEY_LEFT"),
        ("oswitch", "next_output_with_win", "Move window to next display", "<super> <shift> KEY_RIGHT"),
    ]),
]

# Media and hardware keys: bound by WFDE, not shown for remapping, but never
# offered to another shortcut either.
RESERVED = [
    ("command", "repeatable_binding_volup", "Volume up", "KEY_VOLUMEUP"),
    ("command", "repeatable_binding_voldown", "Volume down", "KEY_VOLUMEDOWN"),
    ("command", "binding_mute", "Mute", "KEY_MUTE"),
    ("command", "binding_micmute", "Mute microphone", "KEY_MICMUTE"),
    ("command", "binding_play", "Play or pause", "KEY_PLAYPAUSE"),
    ("command", "binding_next", "Next track", "KEY_NEXTSONG"),
    ("command", "binding_prev", "Previous track", "KEY_PREVIOUSSONG"),
    ("command", "repeatable_binding_lightup", "Brightness up", "KEY_BRIGHTNESSUP"),
    ("command", "repeatable_binding_lightdown", "Brightness down", "KEY_BRIGHTNESSDOWN"),
]

BUILTIN = {(s, k) for _, items in SHORTCUTS for s, k, _, _ in items} | {(s, k) for s, k, _, _ in RESERVED}

_BINDING_PREFIXES = ("binding_", "repeatable_binding_", "always_binding_")
_KEYBOARD = re.compile(r"^\s*(?:<\w+>\s*)*(?:KEY_\w+)?\s*$")
_TOKEN = re.compile(r"<(\w+)>|(KEY_\w+)")


# ---- activator strings ---------------------------------------------------------

def is_keyboard(part):
    """True for a key binding alternative ("<super> KEY_E", "<super>", "KEY_MUTE")."""
    p = part.strip()
    return bool(p) and p != "none" and bool(_KEYBOARD.match(p))


def split(value):
    """(keyboard binding or None, [other alternatives]) of an activator value."""
    kb, others = None, []
    for part in (value or "").split("|"):
        p = part.strip()
        if not p or p == "none":
            continue
        if kb is None and is_keyboard(p):
            kb = normalize(p)
        elif not is_keyboard(p):
            others.append(p)
    return kb, others


def join(binding, others):
    """The activator value with the keyboard binding replaced (None disables it)."""
    parts = ([binding] if binding else []) + list(others)
    return " | ".join(parts) if parts else "none"


def parse(binding):
    """(frozenset of modifiers, "KEY_X" or None)."""
    mods, key = set(), None
    for m in _TOKEN.finditer(binding or ""):
        if m.group(1):
            mods.add(m.group(1).lower())
        else:
            key = m.group(2)
    return frozenset(mods), key


def make(mods, key):
    """Canonical binding text: modifiers in a fixed order, then the key."""
    tokens = [f"<{m}>" for m in MODIFIERS if m in mods]
    tokens += sorted(f"<{m}>" for m in mods if m not in MODIFIERS)
    if key:
        tokens.append(key)
    return " ".join(tokens)


def normalize(binding):
    return make(*parse(binding)) if binding else None


# ---- evdev key names --------------------------------------------------------------

_EV_KEY = 1
_lib = None
_header = None


def _libevdev():
    global _lib
    if _lib is None:
        try:
            lib = ctypes.CDLL(ctypes.util.find_library("evdev") or "libevdev.so.2")
            lib.libevdev_event_code_get_name.argtypes = (ctypes.c_uint, ctypes.c_uint)
            lib.libevdev_event_code_get_name.restype = ctypes.c_char_p
            lib.libevdev_event_code_from_name.argtypes = (ctypes.c_uint, ctypes.c_char_p)
            lib.libevdev_event_code_from_name.restype = ctypes.c_int
            _lib = lib
        except (OSError, AttributeError):
            _lib = False
    return _lib


def _header_codes():
    """{name: code} from linux/input-event-codes.h, for systems without libevdev."""
    global _header
    if _header is None:
        _header = {}
        try:
            with open("/usr/include/linux/input-event-codes.h") as f:
                for m in re.finditer(r"#define\s+(KEY_\w+)\s+(0x[0-9a-fA-F]+|\d+)", f.read()):
                    _header.setdefault(m.group(1), int(m.group(2), 0))
        except OSError:
            pass
    return _header


def key_name(code):
    """Linux key code (evdev) -> "KEY_X", or None."""
    lib = _libevdev()
    if lib:
        name = lib.libevdev_event_code_get_name(_EV_KEY, code)
        name = name.decode() if name else None
        return name if name and name.startswith("KEY_") else None
    return next((n for n, c in _header_codes().items() if c == code), None)


def key_code(name):
    """"KEY_X" -> Linux key code, or None."""
    lib = _libevdev()
    if lib:
        code = lib.libevdev_event_code_from_name(_EV_KEY, name.encode())
        return code if code >= 0 else None
    return _header_codes().get(name)


# ---- wayfire.ini ---------------------------------------------------------------------

class Store:
    """Reads and writes shortcuts in a WayfireIni."""

    def __init__(self, ini):
        self.ini = ini

    def value(self, section, key, default="none"):
        v = self.ini.get(section, key)
        return default if v is None else v

    def binding(self, section, key, default="none"):
        return split(self.value(section, key, default))[0]

    def set_binding(self, section, key, binding, default="none"):
        _, others = split(self.value(section, key, default))
        self.ini.set(section, key, join(normalize(binding), others))

    # Custom shortcuts

    def customs(self):
        """[(id, binding key, name, command, binding)] of [command] entries
        that aren't built-in shortcuts."""
        items = self.ini.items("command")
        out = []
        for k, v in items.items():
            prefix = next((p for p in _BINDING_PREFIXES if k.startswith(p)), None)
            if not prefix or ("command", k) in BUILTIN:
                continue
            cid = k[len(prefix):]
            out.append((cid, k, items.get(f"name_{cid}") or cid, items.get(f"command_{cid}", ""),
                        split(v)[0]))
        return out

    def new_custom_id(self):
        items = self.ini.items("command")
        n = 1
        while any(f"{p}custom{n}" in items for p in _BINDING_PREFIXES) or f"command_custom{n}" in items:
            n += 1
        return f"custom{n}"

    def set_custom(self, cid, name, command, binding, key=None):
        key = key or f"binding_{cid}"
        self.ini.set("command", f"name_{cid}", name)
        self.ini.set("command", f"command_{cid}", command)
        self.ini.set("command", key, join(normalize(binding), split(self.ini.get("command", key))[1]))

    def remove_custom(self, cid, key):
        for k in (key, f"command_{cid}", f"name_{cid}"):
            self.ini.remove("command", k)

    # Conflicts

    def all_bindings(self):
        """[(section, key, title, binding)] of every built-in, reserved and custom shortcut."""
        out = []
        for s, k, title, default in [i for _, items in SHORTCUTS for i in items] + RESERVED:
            out.append((s, k, title, self.binding(s, k, default)))
        for cid, k, name, _, b in self.customs():
            out.append(("command", k, name, b))
        return out

    def conflict(self, binding, exclude):
        """(section, key, title) of another shortcut using binding, or None.
        exclude: (section, key) of the shortcut being edited."""
        b = normalize(binding)
        if not b:
            return None
        for s, k, title, other in self.all_bindings():
            if (s, k) != tuple(exclude) and other == b:
                return s, k, title
        return None
