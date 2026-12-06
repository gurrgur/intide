"""Light/dark mode and accent color, applied the way GNOME does it.

- org.gnome.desktop.interface color-scheme: GTK4/libadwaita, portals, Firefox,
  Chromium/Electron, Wayfire decorations (windeco follows it).
- gtk-theme: GTK3 apps (adw-gtk3 / adw-gtk3-dark when installed).
- icon-theme: Papirus / Papirus-Dark follow the mode if one of them is in use.
- gtk-3.0/4.0 settings.ini: if they name a theme, it follows too. GTK 3 reads
  them at startup, and tools that can't use the portal (e.g. the windeco
  plugin's fallback) look there.

Light mode is written as "prefer-light", not "default": the portal turns
"default" into "no preference", which apps and the windeco plugin may
resolve from other hints (such as a dark GTK theme name).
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
    s.set_string("color-scheme", "prefer-dark" if dark else "prefer-light")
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
    _sync_settings_ini(s.get_string("gtk-theme"), s.get_string("icon-theme"))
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
    s = _settings()
    if "accent-color" in s.props.settings_schema.list_keys():
        return s.get_string("accent-color")
    return "blue"


def title_font():
    """Pango font string for title bars: the interface font unless the user
    chose a custom one (Settings -> Themes & fonts -> Window frames)."""
    from wfde.common.config import Config
    cfg = Config.get()
    custom = cfg.lookup("appearance.title_font", "")
    if not cfg.lookup("appearance.title_font_follow", True) and custom:
        return custom
    return _settings().get_string("font-name") or "Segoe UI 9"


def _sync_labwc(dark=None, *, reload_compositor=True):
    """labwc theme name, palette and title font follow GSettings and the
    title font choice. The Rust editor in wfde-helper writes the profile."""
    from wfde.common.ini import is_labwc
    if not is_labwc():
        return
    from wfde.common.labwc_config import helper_path, sync_theme
    if reload_compositor:
        sync_theme()
        return
    import subprocess
    result = subprocess.run([helper_path(), "theme-init-labwc"], capture_output=True, text=True, timeout=10)
    if result.returncode != 0:
        raise OSError(result.stderr.strip() or "labwc palette initialization failed")


class TitleFontSync:
    """Runs in the shell on labwc: title bars follow the interface font, or
    the custom one, whichever process changes them."""

    def __init__(self, cfg):
        self._settings = _settings()
        self._pending = 0
        self._settings.connect("changed::font-name", lambda *_: self.queue())
        cfg.connect("changed", lambda c, k: k.startswith("appearance.title_font") and self.queue())

    def queue(self):
        if not self._pending:
            self._pending = GLib.timeout_add(150, self._run)

    def _run(self):
        self._pending = 0
        try:
            _sync_labwc()
        except (OSError, ValueError) as e:
            print(f"wfde: cannot update title bar font: {e}", file=sys.stderr)
        return False


def initialize_labwc_palette():
    """Read existing GSettings before compositor startup; no GTK or reload signal."""
    _sync_labwc(is_dark(), reload_compositor=False)


def set_accent(name):
    if name not in ACCENT_HEX:
        raise ValueError(f"Unknown accent: {name}")
    s = _settings()
    if "accent-color" in s.props.settings_schema.list_keys():
        s.set_string("accent-color", name)
    _sync_labwc(is_dark())


def main():
    import argparse
    parser = argparse.ArgumentParser(description="Synchronize the labwc startup palette from GSettings")
    parser.add_argument("action", choices=("init-labwc",))
    parser.parse_args()
    try:
        initialize_labwc_palette()
    except (OSError, ValueError) as error:
        parser.exit(1, f"WFDE labwc palette initialization failed: {error}\n")


if __name__ == "__main__":
    main()
