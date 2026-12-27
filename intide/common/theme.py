"""Light/dark mode and accent color, applied the way GNOME does it.

- org.gnome.desktop.interface color-scheme: GTK4/libadwaita, portals, Firefox,
  Chromium/Electron, labwc frames (synced through intide-helper).
- gtk-theme: GTK3 apps (adw-gtk3 / adw-gtk3-dark when installed).
- icon-theme: Intide, Papirus and breeze follow the mode if one of them is in use.
- gtk-3.0/4.0 settings.ini: if they name a theme, it follows too. GTK 3 reads
  them at startup, and tools that can't use the portal look there.

Light mode is written as "prefer-light", not "default": the portal turns
"default" into "no preference", which apps may resolve from other hints (such as a dark GTK theme name).
"""

import os
import sys

from gi.repository import Gio, GLib

IFACE = "org.gnome.desktop.interface"

ACCENTS = ["blue", "teal", "green", "yellow", "orange", "red", "pink", "purple", "slate"]
ACCENT_HEX = {
    "blue": "#3584e4", "teal": "#2190a4", "green": "#3a944a", "yellow": "#c88800",
    "orange": "#ed5b00", "red": "#e62d42", "pink": "#d56199", "purple": "#9141ac",
    "slate": "#6f8396",
}


def settings(schema_id=IFACE):
    source = Gio.SettingsSchemaSource.get_default()
    schema = source.lookup(schema_id, True) if source is not None else None
    return Gio.Settings.new_full(schema, None, None) if schema is not None else None


def _theme_exists(name):
    dirs = [os.path.expanduser("~/.themes"), os.path.expanduser("~/.local/share/themes")]
    dirs += [os.path.join(d, "themes") for d in GLib.get_system_data_dirs()]
    return any(os.path.isdir(os.path.join(d, name)) for d in dirs)


def is_dark():
    s = settings()
    return s is not None and s.get_string("color-scheme") == "prefer-dark"


def set_dark(dark):
    s = settings()
    if s is not None:
        s.set_string("color-scheme", "prefer-dark" if dark else "prefer-light")
        gtk = s.get_string("gtk-theme")
        if gtk.startswith("adw-gtk3") or gtk in ("Adwaita", "Adwaita-dark", "Default"):
            want = "adw-gtk3-dark" if dark else "adw-gtk3"
            if _theme_exists(want):
                s.set_string("gtk-theme", want)
            else:
                s.set_string("gtk-theme", "Adwaita-dark" if dark else "Adwaita")
        # The default holds in Intide sessions only. Writing it, or its dark
        # variant, would make it the choice for every other desktop too.
        def chosen():
            value = s.get_user_value("icon-theme")
            return value.get_string() if value is not None else ""
        icons = chosen()
        if icons in ("Intide", "Intide-Dark"):
            s.set_string("icon-theme", "Intide-Dark" if dark else "Intide")
        elif icons.startswith("Papirus"):
            s.set_string("icon-theme", "Papirus-Dark" if dark else "Papirus")
        elif icons.startswith("breeze"):
            s.set_string("icon-theme", "breeze-dark" if dark else "breeze")
        _sync_settings_ini(s.get_string("gtk-theme"), chosen())
    _sync_labwc(dark)


def _sync_settings_ini(gtk_theme, icon_theme):
    """Update theme names in existing gtk-3.0/4.0 settings.ini files (only
    lines that are already there; prefer-dark stays as it is)."""
    base = GLib.get_user_config_dir()
    for sub in ("gtk-3.0", "gtk-4.0"):
        path = os.path.join(base, sub, "settings.ini")
        try:
            with open(path) as f:
                lines = f.read().splitlines()
        except OSError:
            continue
        changed = False
        for i, line in enumerate(lines):
            key = line.split("=", 1)[0].strip()
            new = {"gtk-theme-name": gtk_theme, "gtk-icon-theme-name": icon_theme}.get(key)
            if new and line != f"{key}={new}":
                lines[i] = f"{key}={new}"
                changed = True
        if changed:
            with open(path, "w") as f:
                f.write("\n".join(lines) + "\n")


def accent():
    s = settings()
    if s is not None and "accent-color" in s.props.settings_schema.list_keys():
        return s.get_string("accent-color")
    return "blue"


def title_font():
    """Pango font string for title bars: the interface font unless the user
    chose a custom one (Settings -> Themes & fonts -> Window frames)."""
    from intide.common.config import Config
    cfg = Config.get()
    custom = cfg.lookup("appearance.title_font", "")
    if not cfg.lookup("appearance.title_font_follow", True) and custom:
        return custom
    s = settings()
    return (s.get_string("font-name") if s is not None else "") or "Segoe UI 9"


def _sync_labwc(dark=None):
    """labwc theme name, palette and title font follow GSettings and the
    title font choice. The Rust editor in intide-helper writes the profile."""
    from intide.common.labwc_config import sync_theme
    sync_theme()


def set_accent(name):
    if name not in ACCENT_HEX:
        raise ValueError(f"Unknown accent: {name}")
    s = settings()
    if s is not None and "accent-color" in s.props.settings_schema.list_keys():
        s.set_string("accent-color", name)
    _sync_labwc(is_dark())
