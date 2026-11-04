"""Light/dark mode and accent color, applied the way GNOME does it.

- org.gnome.desktop.interface color-scheme: GTK4/libadwaita, portals, Firefox,
  Chromium/Electron, Wayfire decorations (windeco follows it).
- gtk-theme: GTK3 apps (adw-gtk3 / adw-gtk3-dark when installed).
- icon-theme: Papirus / Papirus-Dark follow the mode if one of them is in use.
"""

import os

from gi.repository import Gio, GLib

IFACE = "org.gnome.desktop.interface"

ACCENTS = ["blue", "teal", "green", "yellow", "orange", "red", "pink", "purple", "slate"]
ACCENT_HEX = {
    "blue": "#3584e4", "teal": "#2190a4", "green": "#3a944a", "yellow": "#c88800",
    "orange": "#ed5b00", "red": "#e62d42", "pink": "#d56199", "purple": "#9141ac",
    "slate": "#6f8396",
}


def _settings():
    return Gio.Settings.new(IFACE)


def _theme_exists(name):
    dirs = [os.path.expanduser("~/.themes"), os.path.expanduser("~/.local/share/themes")]
    dirs += [os.path.join(d, "themes") for d in GLib.get_system_data_dirs()]
    return any(os.path.isdir(os.path.join(d, name)) for d in dirs)


def is_dark():
    return _settings().get_string("color-scheme") == "prefer-dark"


def set_dark(dark):
    s = _settings()
    s.set_string("color-scheme", "prefer-dark" if dark else "default")
    gtk = s.get_string("gtk-theme")
    if gtk.startswith("adw-gtk3") or gtk in ("Adwaita", "Adwaita-dark", "Default"):
        want = "adw-gtk3-dark" if dark else "adw-gtk3"
        if _theme_exists(want):
            s.set_string("gtk-theme", want)
        else:
            s.set_string("gtk-theme", "Adwaita-dark" if dark else "Adwaita")
    icons = s.get_string("icon-theme")
    if icons.startswith("Papirus"):
        s.set_string("icon-theme", "Papirus-Dark" if dark else "Papirus")
    elif icons.startswith("breeze"):
        s.set_string("icon-theme", "breeze-dark" if dark else "breeze")


def accent():
    s = _settings()
    if "accent-color" in s.props.settings_schema.list_keys():
        return s.get_string("accent-color")
    return "blue"


def set_accent(name):
    s = _settings()
    if "accent-color" in s.props.settings_schema.list_keys():
        s.set_string("accent-color", name)
