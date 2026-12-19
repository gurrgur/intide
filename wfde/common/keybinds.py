"""Keyboard shortcuts: labwc keybinds shown by Settings.

labwc keys are modifiers (W super, C ctrl, A alt, S shift) and an xkb keysym
name joined by "-", e.g. "W-S-s". The labwc profile editor (Rust) knows which
keybind is which shortcut, compares keys and writes them; this module has
their titles and writes recorded keys.
"""

MODIFIERS = ("W", "C", "A", "S")

# (category, [(id, title)]); ids are the editor's SHORTCUTS.
SHORTCUTS = [
    ("System", [
        ("start_menu", "Open Start"),
        ("search", "Search"),
        ("quick_settings", "Quick settings"),
        ("notification_center", "Notification center"),
        ("settings", "Settings"),
        ("run", "Run dialog"),
        ("power_menu", "Power menu"),
        ("lock", "Lock screen"),
        ("task_manager", "Task Manager"),
        ("touch_keyboard", "Touch keyboard"),
    ]),
    ("Launchers", [
        ("file_manager", "Files"),
        ("terminal", "Terminal"),
    ]),
    ("Screenshots", [
        ("screenshot", "Take a screenshot"),
        ("snip", "Snip an area"),
    ]),
    ("Windows", [
        ("close", "Close window"),
        ("toggle_maximize", "Maximize or restore"),
        ("toggle_fullscreen", "Full screen"),
        ("always_on_top", "Always on top"),
        ("show_desktop", "Show desktop"),
        ("task_view", "Task view"),
        ("next_window", "Switch windows"),
        ("previous_window", "Switch windows backward"),
        ("next_app_window", "Switch windows of an app"),
        ("previous_app_window", "Switch windows of an app backward"),
    ]),
    ("Snap", [
        ("snap_left", "Snap left"),
        ("snap_right", "Snap right"),
        ("maximize", "Maximize"),
        ("restore", "Restore"),
        ("snap_up_left", "Snap top left"),
        ("snap_up", "Snap top"),
        ("snap_up_right", "Snap top right"),
        ("snap_down_left", "Snap bottom left"),
        ("snap_down", "Snap bottom"),
        ("snap_down_right", "Snap bottom right"),
    ]),
    ("Desktops and displays", [
        ("previous_desktop", "Previous desktop"),
        ("next_desktop", "Next desktop"),
        ("send_previous_desktop", "Move window to previous desktop"),
        ("send_next_desktop", "Move window to next desktop"),
        ("previous_display", "Move window to previous display"),
        ("next_display", "Move window to next display"),
    ]),
]

TITLES = {sid: title for _, items in SHORTCUTS for sid, title in items}
_LABWC_MODIFIERS = {"S", "C", "A", "W", "H", "M", "Mod1", "Mod3", "Mod4", "Mod5"}
# Keys that may be bound without a modifier (they don't type anything).
_PLAIN_OK = {"Print", "Pause", "Scroll_Lock", "Break", "Sys_Req", "Menu"}


def make(mods, keysym):
    """labwc key: modifiers in a fixed order, then the keysym name."""
    return "-".join([m for m in MODIFIERS if m in mods] + [keysym])


def recorded(keysym, mods):
    """The labwc key for a recorded key (its unshifted keysym name) and
    modifiers, or None for a key that types and needs a modifier."""
    if not mods and not (keysym.startswith("XF86") or keysym in _PLAIN_OK
                         or (keysym[:1] == "F" and keysym[1:].isdigit())):
        return None
    return make(mods, keysym)


def parse(key):
    """([modifiers], keysym) of a labwc key for display; parts split like
    labwc's ("W--" is Super and minus)."""
    parts = key.split("-")
    parts = [p or "-" for i, p in enumerate(parts) if p or i + 1 == len(parts) or parts[i + 1]] if key else []
    mods = [p for p in parts if p in _LABWC_MODIFIERS]
    return mods, "+".join(p for p in parts if p not in _LABWC_MODIFIERS)
