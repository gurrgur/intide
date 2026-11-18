"""Light/dark color schemes for Qt and KDE apps.

KDE apps (and any Qt app using the "kde" platform theme from
plasma-integration) take their palette from ~/.config/kdeglobals. Plasma's
color settings copy the chosen .colors file into kdeglobals and broadcast
org.kde.KGlobalSettings.notifyChange(PaletteChanged); running apps then
reload the palette. wfde does the same whenever light/dark mode, the chosen
schemes, the accent color or the icon theme change, so the dark mode toggle
recolors open KDE apps.

The session selects QT_QPA_PLATFORMTHEME=kde when plasma-integration is
installed (see bin/wfde-session); without it, Qt apps can't follow.
"""

import os
import sys

from gi.repository import Gio, GLib

from wfde import data_path

DEFAULT_LIGHT = "WFDELight"
DEFAULT_DARK = "WFDEDark"

# KGlobalSettings::ChangeType
PALETTE_CHANGED = 0
ICON_CHANGED = 4

# Groups a color scheme owns in kdeglobals (Plasma's colors KCM replaces the same).
_OWNED_PREFIXES = ("Colors:", "ColorEffects:")
_OWNED_GROUPS = ("WM",)

_PLUGIN_NAME = "KDEPlasmaPlatformTheme6.so"
_PLUGIN_DIRS = ("/usr/lib/qt6/plugins", "/usr/lib64/qt6/plugins",
                "/usr/lib/x86_64-linux-gnu/qt6/plugins", "/usr/lib/aarch64-linux-gnu/qt6/plugins")


# ---- discovery -------------------------------------------------------------------

def scheme_dirs():
    """Search order: user data dir first (it overrides), then system dirs, then
    the copy shipped in wfde's data dir (for source checkouts)."""
    dirs = [os.path.join(GLib.get_user_data_dir(), "color-schemes")]
    dirs += [os.path.join(d, "color-schemes") for d in GLib.get_system_data_dirs()]
    dirs.append(data_path("color-schemes"))
    return list(dict.fromkeys(dirs))


def schemes(dirs=None):
    """{scheme id: (display name, path)} for every .colors file, first match wins."""
    found = {}
    for d in dirs or scheme_dirs():
        try:
            names = sorted(os.listdir(d))
        except OSError:
            continue
        for fn in names:
            if not fn.endswith(".colors"):
                continue
            sid = fn[:-len(".colors")]
            if sid in found:
                continue
            path = os.path.join(d, fn)
            try:
                groups = parse(_read(path))
            except (OSError, UnicodeDecodeError):
                continue
            name = dict(_entries(groups, "General")).get("Name") or sid
            found[sid] = (name, path)
    return found


def platform_theme_available(dirs=None):
    """True when plasma-integration's Qt 6 platform theme plugin is installed."""
    search = [p for p in os.environ.get("QT_PLUGIN_PATH", "").split(":") if p]
    search += list(dirs or _PLUGIN_DIRS)
    return any(os.path.isfile(os.path.join(d, "platformthemes", _PLUGIN_NAME)) for d in search)


def platform_theme_status():
    """("ok" | "missing" | "other" | "relogin", detail) for the settings page:
    in use, plasma-integration not installed, another platform theme chosen
    (detail = its name), or installed but not active until the next login."""
    current = os.environ.get("QT_QPA_PLATFORMTHEME", "")
    if current == "kde":
        return "ok", ""
    if not platform_theme_available():
        return "missing", ""
    if current:
        return "other", current
    return "relogin", ""


# ---- KConfig files ------------------------------------------------------------------
# Kept as [(group or None, [raw lines])] so unrelated content survives untouched.

def _read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def parse(text):
    groups = [(None, [])]
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("[") and s.endswith("]") and not s.startswith("[$"):
            groups.append((s[1:-1], []))
        else:
            groups[-1][1].append(line)
    return groups


def serialize(groups):
    out = []
    for name, lines in groups:
        while lines and not lines[-1].strip():
            lines = lines[:-1]
        if name is None:
            if lines:
                out += lines + [""]
            continue
        out.append(f"[{name}]")
        out += lines
        out.append("")
    return "\n".join(out).rstrip("\n") + "\n" if out else ""


def _entries(groups, name):
    """[(key, value)] of a group (keys keep KConfig suffixes like [$e])."""
    result = []
    for g, lines in groups:
        if g != name:
            continue
        for line in lines:
            s = line.strip()
            if not s or s.startswith("#") or "=" not in s:
                continue
            k, v = s.split("=", 1)
            result.append((k.strip(), v.strip()))
    return result


def _set_key(groups, group, key, value):
    for g, lines in groups:
        if g != group:
            continue
        for i, line in enumerate(lines):
            if line.split("=", 1)[0].strip() == key and "=" in line:
                lines[i] = f"{key}={value}"
                return
        while lines and not lines[-1].strip():
            lines.pop()
        lines.append(f"{key}={value}")
        return
    groups.append((group, [f"{key}={value}"]))


def _owned(name):
    return name is not None and (name.startswith(_OWNED_PREFIXES) or name in _OWNED_GROUPS)


def _rgb(hex_color):
    h = hex_color.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def _darker(rgb, factor=0.85):
    return tuple(max(0, min(255, round(c * factor))) for c in rgb)


def _fmt(rgb):
    return ",".join(str(c) for c in rgb)


def apply_accent(scheme_groups, accent_hex):
    """Recolor focus/hover decorations and the selection with the accent, as
    Plasma's custom accent color does."""
    rgb = _rgb(accent_hex)
    out = []
    for name, lines in scheme_groups:
        lines = list(lines)
        if name and name.startswith("Colors:"):
            entries = [(name, lines)]
            _set_key(entries, name, "DecorationFocus", _fmt(rgb))
            _set_key(entries, name, "DecorationHover", _fmt(rgb))
            if name == "Colors:Selection":
                _set_key(entries, name, "BackgroundNormal", _fmt(rgb))
                _set_key(entries, name, "BackgroundAlternate", _fmt(_darker(rgb)))
        out.append((name, lines))
    return out


def merge(kdeglobals_text, scheme_id, scheme_text, accent_hex=None, icon_theme=None):
    """kdeglobals contents with the scheme's colors copied in."""
    groups = [(g, list(lines)) for g, lines in parse(kdeglobals_text) if not _owned(g)]
    scheme = parse(scheme_text)
    if accent_hex:
        scheme = apply_accent(scheme, accent_hex)
    # Plain keys first, so the color groups always end up last (stable output).
    _set_key(groups, "General", "ColorScheme", scheme_id)
    contrast = dict(_entries(scheme, "KDE")).get("contrast")
    if contrast:
        _set_key(groups, "KDE", "contrast", contrast)
    if icon_theme:
        _set_key(groups, "Icons", "Theme", icon_theme)
    for name, lines in scheme:
        if _owned(name):
            entries = [l for l in lines if l.strip() and not l.strip().startswith("#")]
            groups.append((name, entries))
    return serialize(groups)


def kdeglobals_path():
    return os.path.join(GLib.get_user_config_dir(), "kdeglobals")


# ---- applying -------------------------------------------------------------------

def desired(dark, light_id, dark_id):
    """(scheme id, scheme path) to use, falling back to wfde's own schemes."""
    found = schemes()
    want = dark_id if dark else light_id
    fallback = DEFAULT_DARK if dark else DEFAULT_LIGHT
    for sid in (want, fallback):
        if sid in found:
            return sid, found[sid][1]
    return None, None


def apply(dark, light_id=DEFAULT_LIGHT, dark_id=DEFAULT_DARK, accent_hex=None, icon_theme=None,
          path=None, bus=None):
    """Write kdeglobals and tell running apps. Returns True if anything changed."""
    sid, scheme_path = desired(dark, light_id, dark_id)
    if not sid:
        return False
    path = path or kdeglobals_path()
    try:
        old = _read(path)
    except FileNotFoundError:
        old = ""
    except (OSError, UnicodeDecodeError):
        return False
    old_icons = dict(_entries(parse(old), "Icons")).get("Theme")
    new = merge(old, sid, _read(scheme_path), accent_hex, icon_theme)
    if new == old:
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".wfde-tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(new)
    try:
        os.chmod(tmp, os.stat(path).st_mode & 0o7777)
    except OSError:
        pass
    os.replace(tmp, path)
    notify(icons_changed=bool(icon_theme) and icon_theme != old_icons, bus=bus)
    return True


def notify(icons_changed=False, bus=None):
    """Broadcast the signals Plasma sends after changing colors (and icons)."""
    try:
        bus = bus or Gio.bus_get_sync(Gio.BusType.SESSION, None)
    except GLib.Error:
        return
    changed = {"General": [b"ColorScheme"]}
    if icons_changed:
        changed["Icons"] = [b"Theme"]
    signals = [
        # KConfigWatcher (apps watching kdeglobals directly)
        ("/kdeglobals", "org.kde.kconfig.notify", "ConfigChanged", GLib.Variant("(a{saay})", (changed,))),
        # plasma-integration: reload kdeglobals and swap the application palette
        ("/KGlobalSettings", "org.kde.KGlobalSettings", "notifyChange",
         GLib.Variant("(ii)", (PALETTE_CHANGED, 0))),
    ]
    if icons_changed:
        signals.append(("/KIconLoader", "org.kde.KIconLoader", "iconChanged", GLib.Variant("(i)", (0,))))
    for obj, iface, name, args in signals:
        try:
            bus.emit_signal(None, obj, iface, name, args)
        except GLib.Error:
            pass
    try:
        bus.flush_sync(None)
    except GLib.Error:
        pass


class Sync:
    """Keeps kdeglobals in step with wfde's mode, schemes, accent and icon theme.
    Runs in the shell, so changes made anywhere (quick settings, Settings,
    gsettings) reach Qt apps."""

    def __init__(self, cfg):
        from wfde.common import theme
        self._theme = theme
        self._cfg = cfg
        self._settings = Gio.Settings.new(theme.IFACE)
        self._pending = 0
        for key in ("color-scheme", "icon-theme", "accent-color"):
            if key in self._settings.props.settings_schema.list_keys():
                self._settings.connect(f"changed::{key}", lambda *_: self.queue())
        cfg.connect("changed", lambda c, k: k.startswith("appearance.qt_") and self.queue())
        self.sync()

    def queue(self):
        # set_dark changes several keys in a row: write once.
        if not self._pending:
            self._pending = GLib.timeout_add(150, self._run)

    def _run(self):
        self._pending = 0
        self.sync()
        return False

    def sync(self):
        theme, cfg = self._theme, self._cfg
        accent = theme.ACCENT_HEX.get(theme.accent()) if cfg["appearance.qt_accent"] else None
        try:
            apply(theme.is_dark(), cfg["appearance.qt_light_scheme"], cfg["appearance.qt_dark_scheme"],
                  accent, self._settings.get_string("icon-theme") or None)
        except OSError as e:
            print(f"wfde: cannot update kdeglobals: {e}", file=sys.stderr)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv == ["--has-kde-platformtheme"]:
        return 0 if platform_theme_available() else 1
    print("usage: python3 -m wfde.common.qt_theme --has-kde-platformtheme", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
