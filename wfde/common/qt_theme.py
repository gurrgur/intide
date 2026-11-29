"""Light/dark color schemes for Qt and KDE apps.

KDE apps (and Qt apps using wfde's "wfde" platform theme) take their palette
from ~/.config/kdeglobals. Plasma's color settings copy the chosen .colors file
into kdeglobals and broadcast
org.kde.KGlobalSettings.notifyChange(PaletteChanged); running apps then
reload the palette. wfde does the same whenever light/dark mode, the chosen
schemes, the accent color, the icon theme or the window frame colors change,
so the dark mode toggle recolors open KDE apps and their toolbar area matches
the title bar. The interface and monospace fonts from Settings -> Themes &
fonts are copied too, as Plasma's font settings would (FontChanged).

The session selects QT_QPA_PLATFORMTHEME=wfde, wfde's own platform theme
plugin (theme/platformtheme.cpp); it reads the same kdeglobals, so Qt apps
follow without the Plasma desktop installed. Without that plugin, neither
Qt apps nor KDE apps follow (see bin/wfde-session).
"""

import os
import sys

from gi.repository import Gio, GLib

from wfde import data_path

DEFAULT_LIGHT = "WFDELight"
DEFAULT_DARK = "WFDEDark"

# KGlobalSettings::ChangeType
PALETTE_CHANGED = 0
FONT_CHANGED = 1
ICON_CHANGED = 4

# kdeglobals [General] font keys, the ones Plasma's font settings write.
FONT_KEYS = ("font", "menuFont", "toolBarFont", "smallestReadableFont", "fixed")

# Groups a color scheme owns in kdeglobals (Plasma's colors KCM replaces the same).
_OWNED_PREFIXES = ("Colors:", "ColorEffects:")
_OWNED_GROUPS = ("WM",)

# wfde's Qt platform theme plugin (theme/platformtheme.cpp), installed next to
# Qt's own plugins. Qt loads it when QT_QPA_PLATFORMTHEME=wfde.
_PLUGIN_NAME = "libwfde-platformtheme.so"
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
    """True when wfde's Qt 6 platform theme plugin is installed."""
    search = [p for p in os.environ.get("QT_PLUGIN_PATH", "").split(":") if p]
    search += list(dirs or _PLUGIN_DIRS)
    return any(os.path.isfile(os.path.join(d, "platformthemes", _PLUGIN_NAME)) for d in search)


def platform_theme_status():
    """("ok" | "missing" | "other" | "relogin", detail) for the settings page:
    in use, the plugin not installed, another platform theme chosen
    (detail = its name), or installed but not active until the next login."""
    current = os.environ.get("QT_QPA_PLATFORMTHEME", "")
    if current == "wfde":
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


# ---- fonts -----------------------------------------------------------------------

# Pango style -> QFont::Style (Pango: normal, oblique, italic; Qt: normal, italic, oblique)
_QT_STYLE = {0: 0, 1: 2, 2: 1}


def qt_font(pango_desc, scale=1.0):
    """A Pango font string ("Noto Sans Semi-Bold 10") as QFont::toString() of
    Qt 6, as kdeglobals stores it. scale shrinks the size (smallest readable
    font). None for an empty or unusable description."""
    if not pango_desc:
        return None
    import gi
    gi.require_version("Pango", "1.0")
    from gi.repository import Pango
    d = Pango.FontDescription.from_string(pango_desc)
    family = (d.get_family() or "").split(",")[0].strip()
    if not family:
        return None
    size = d.get_size() / Pango.SCALE
    if d.get_size_is_absolute():
        size = size * 72.0 / 96.0
    if size <= 0:
        size = 10.0
    size = max(1.0, round(size * scale * 2) / 2)
    weight = int(d.get_weight()) if d.get_set_fields() & Pango.FontMask.WEIGHT else 400
    style = _QT_STYLE.get(int(d.get_style()), 0)
    fixed = 1 if family.lower() in ("monospace", "mono") else 0
    # family, pointSizeF, pixelSize, styleHint, weight, style, underline, strikeOut,
    # fixedPitch, rawMode, capitalization, letterSpacingType, letterSpacing,
    # wordSpacing, stretch, styleStrategy
    return f"{family},{size:g},-1,5,{weight},{style},0,0,{fixed},0,0,0,0,0,0,1"


def kde_fonts(interface, monospace):
    """{kdeglobals [General] key: QFont string} for the GNOME interface and
    monospace font settings; keys whose font is missing are left out."""
    out = {}
    ui = qt_font(interface)
    if ui:
        out.update(font=ui, menuFont=ui, toolBarFont=ui,
                   smallestReadableFont=qt_font(interface, 0.8))
    mono = qt_font(monospace)
    if mono:
        out["fixed"] = mono
    return out


# ---- window decoration match ------------------------------------------------------
# Breeze paints the toolbar area of KDE apps (Dolphin, Kate, ...) with the
# Header colors, right below the title bar the windeco plugin draws. Using
# windeco's title bar colors there makes frame and toolbar one surface.

def _parse_wf_color(value):
    """A Wayfire color option ("#RRGGBB[AA]" or "r g b a" in 0..1) as an RGB tuple."""
    value = (value or "").strip()
    try:
        if value.startswith("#") and len(value) in (7, 9):
            return _rgb(value[:7])
        parts = [float(x) for x in value.split()]
        if len(parts) in (3, 4):
            return tuple(max(0, min(255, round(c * 255))) for c in parts[:3])
    except ValueError:
        pass
    return None


def decoration_colors(system_dark, ini=None):
    """(active, inactive) title bar RGB, the same choice plugin/windeco/src/style.cpp makes."""
    if ini is None:
        from wfde.common.ini import WayfireIni
        ini = WayfireIni()

    def opt(key, default=""):
        v = ini.get("windeco", key)
        return default if v is None else v.strip()
    theme = opt("theme", "auto")
    dark = theme == "dark" or (theme == "auto" and system_dark)
    if opt("style", "win10") == "win11":
        active, inactive = ((0x20, 0x20, 0x20), (0x2B, 0x2B, 0x2B)) if dark else \
            ((0xFF, 0xFF, 0xFF), (0xF3, 0xF3, 0xF3))
    else:
        active, inactive = ((0x00, 0x00, 0x00), (0x2B, 0x2B, 0x2B)) if dark else \
            ((0xFF, 0xFF, 0xFF), (0xFF, 0xFF, 0xFF))
    if opt("accent_titlebar", "false").lower() in ("true", "1", "yes"):
        active = _parse_wf_color(opt("accent_color", "#0078D7FF")) or active
    active = _parse_wf_color(opt("active_titlebar_color")) or active
    inactive = _parse_wf_color(opt("inactive_titlebar_color")) or inactive
    return active, inactive


def _is_dark_bg(rgb):
    # windeco's caption_foreground_for(): Windows' black/white caption text rule.
    r, g, b = rgb
    return 0.25 * r + 0.625 * g + 0.125 * b <= 128.0


def _color(entries, key):
    try:
        return tuple(int(x) for x in entries[key].split(",")[:3])
    except (KeyError, ValueError):
        return None


def apply_decoration(scheme_groups, active, inactive):
    """Header and WM colors set to the title bar colors; header text flips to
    white/black where the scheme's text would not be readable on them."""
    out = []
    for name, lines in scheme_groups:
        lines = list(lines)
        bg = {"Colors:Header": active, "Colors:Header][Inactive": inactive}.get(name)
        if bg:
            entries = [(name, lines)]
            old = dict(_entries(entries, name))
            _set_key(entries, name, "BackgroundNormal", _fmt(bg))
            fg = _color(old, "ForegroundNormal")
            if fg is None or _is_dark_bg(fg) == _is_dark_bg(bg):
                caption = (255, 255, 255) if _is_dark_bg(bg) else (0, 0, 0)
                dim = tuple(round(c * 0.6 + b * 0.4) for c, b in zip(caption, bg))
                _set_key(entries, name, "ForegroundNormal", _fmt(caption))
                _set_key(entries, name, "ForegroundInactive", _fmt(dim))
        elif name == "WM":
            entries = [(name, lines)]
            for key, bg in (("active", active), ("inactive", inactive)):
                caption = (255, 255, 255) if _is_dark_bg(bg) else (0, 0, 0)
                if key == "inactive":  # windeco draws it at 0x66 alpha
                    caption = tuple(round(c * 0.4 + b * 0.6) for c, b in zip(caption, bg))
                _set_key(entries, name, f"{key}Background", _fmt(bg))
                _set_key(entries, name, f"{key}Foreground", _fmt(caption))
                _set_key(entries, name, f"{key}Blend", _fmt(caption))
        out.append((name, lines))
    return out


def compose_scheme(scheme_text, accent_hex=None, decoration=None):
    """Parsed .colors content with wfde's accent and title bar colors applied."""
    scheme = parse(scheme_text)
    if accent_hex:
        scheme = apply_accent(scheme, accent_hex)
    if decoration:
        scheme = apply_decoration(scheme, *decoration)
    return scheme


def merge(kdeglobals_text, scheme_id, scheme_text, accent_hex=None, icon_theme=None, decoration=None,
          fonts=None, ui_scheme_id=None):
    """kdeglobals contents with the scheme's colors copied in. decoration:
    (active, inactive) title bar RGB to match the header area to. fonts:
    {[General] key: QFont string}, see kde_fonts(). ui_scheme_id points KDE
    apps' KColorSchemeManager at a generated .colors file with the same
    accent/decorations."""
    groups = [(g, list(lines)) for g, lines in parse(kdeglobals_text) if not _owned(g)]
    scheme = compose_scheme(scheme_text, accent_hex, decoration)
    # Plain keys first, so the color groups always end up last (stable output).
    _set_key(groups, "General", "ColorScheme", scheme_id)
    if ui_scheme_id:
        _set_key(groups, "UiSettings", "ColorScheme", ui_scheme_id)
    for key, value in (fonts or {}).items():
        _set_key(groups, "General", key, value)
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
        if isinstance(sid, str) and sid in found:
            return sid, found[sid][1]
    return None, None


def _entry_map(text):
    """{group: {key: value}} as KConfigWatcher sees the file."""
    out = {}
    for group, lines in parse(text):
        if group is not None:
            out[group] = dict(_entries([(group, lines)], group))
    return out


def changed_groups(old, new):
    """Groups and keys that differ, for KConfigWatcher's ConfigChanged signal.
    A missing group maps to an empty key list, i.e. all of it changed."""
    before, after = _entry_map(old), _entry_map(new)
    changed = {}
    for group, entries in after.items():
        if group not in before:
            changed[group] = []
            continue
        keys = [key.encode() for key, value in entries.items() if before[group].get(key) != value]
        keys += [key.encode() for key in before[group] if key not in entries]
        if keys:
            changed[group] = keys
    for group in before:
        if group not in after:
            changed[group] = []
    return changed


_GENERATED_MARK = "X-WFDE-Generated"


def generated_scheme_path(scheme_id):
    return os.path.join(GLib.get_user_data_dir(), "color-schemes", scheme_id + ".colors")


def _generated_scheme_text(scheme, scheme_id, name):
    groups = [("General", [f"Name={name}", f"ColorScheme={scheme_id}", f"{_GENERATED_MARK}=true"])]
    groups += [(g, list(lines)) for g, lines in scheme if _owned(g)]
    contrast = dict(_entries(scheme, "KDE")).get("contrast")
    if contrast:
        groups.append(("KDE", [f"contrast={contrast}"]))
    return serialize(groups)


def write_generated_scheme(scheme, scheme_id, name):
    """A .colors file KColorSchemeManager can activate, carrying the merged
    colors (including accent and title bar match). A user file with that id
    is left alone and used instead."""
    path = generated_scheme_path(scheme_id)
    text = _generated_scheme_text(scheme, scheme_id, name)
    try:
        if os.path.exists(path) and _GENERATED_MARK not in _read(path):
            return  # the user's own scheme with this id wins
        old = _read(path) if os.path.exists(path) else ""
        if old != text:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = path + ".wfde-tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                f.write(text)
            os.replace(tmp, path)
    except (OSError, UnicodeDecodeError):
        pass


def _remove_old_generated_schemes(keep_id):
    directory = os.path.dirname(generated_scheme_path(keep_id))
    try:
        names = os.listdir(directory)
    except OSError:
        return
    for fn in names:
        path = os.path.join(directory, fn)
        if not fn.endswith(".colors") or fn[:-len(".colors")] == keep_id:
            continue
        try:
            if _GENERATED_MARK in _read(path):
                os.remove(path)
        except (OSError, UnicodeDecodeError):
            continue


def apply(dark, light_id=DEFAULT_LIGHT, dark_id=DEFAULT_DARK, accent_hex=None, icon_theme=None,
          path=None, bus=None, decoration=None, fonts=None):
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
    scheme_text = _read(scheme_path)
    scheme = compose_scheme(scheme_text, accent_hex, decoration)
    name = dict(_entries(parse(scheme_text), "General")).get("Name") or sid
    write_generated_scheme(scheme, sid, name)
    new = merge(old, sid, scheme_text, accent_hex, icon_theme, decoration, fonts, sid)
    if new == old:
        _remove_old_generated_schemes(sid)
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
    _remove_old_generated_schemes(sid)
    notify(changed_groups(old, new), bus=bus)
    return True


def notify(changed, bus=None):
    """Broadcast the signals Plasma sends after changing kdeglobals. changed is
    changed_groups(); nested groups use KConfig's separator."""
    try:
        bus = bus or Gio.bus_get_sync(Gio.BusType.SESSION, None)
    except GLib.Error:
        return
    changed = {group.replace("][", "\x1d"): keys for group, keys in changed.items()}
    general = changed.get("General", [])
    fonts_changed = any(key.decode() in FONT_KEYS for key in general)
    palette_changed = any(group.startswith(("Colors:", "ColorEffects:")) or group in ("WM", "KDE")
                          for group in changed)
    icons_changed = "Icons" in changed
    signals = []
    if changed:
        # KConfigWatcher (apps watching kdeglobals directly)
        signals.append(("/kdeglobals", "org.kde.kconfig.notify", "ConfigChanged",
                        GLib.Variant("(a{saay})", (changed,))))
    if palette_changed or fonts_changed:
        # KGlobalSettings (older KDE apps, and Plasma's own reload path)
        signals.append(("/KGlobalSettings", "org.kde.KGlobalSettings", "notifyChange",
                        GLib.Variant("(ii)", (PALETTE_CHANGED, 0))))
    if fonts_changed:
        signals.append(("/KGlobalSettings", "org.kde.KGlobalSettings", "notifyChange",
                        GLib.Variant("(ii)", (FONT_CHANGED, 0))))
    if icons_changed:
        signals.append(("/KIconLoader", "org.kde.KIconLoader", "iconChanged", GLib.Variant("(i)", (0,))))
    for obj, iface, name, args in signals:
        try:
            bus.emit_signal(None, obj, iface, name, args)
        except GLib.Error:
            pass


class Sync:
    """Keeps kdeglobals in step with wfde's mode, schemes, accent, icon theme and fonts.
    Runs in the shell, so changes made anywhere (quick settings, Settings,
    gsettings) reach Qt apps."""

    def __init__(self, cfg):
        from wfde.common import theme
        self._theme = theme
        self._cfg = cfg
        self._settings = Gio.Settings.new(theme.IFACE)
        self._pending = 0
        for key in ("color-scheme", "icon-theme", "accent-color", "font-name", "monospace-font-name"):
            if key in self._settings.props.settings_schema.list_keys():
                self._settings.connect(f"changed::{key}", lambda *_: self.queue())
        cfg.connect("changed", lambda c, k: k.startswith("appearance.qt_") and self.queue())
        # Frame style/colors live in wayfire.ini (Settings -> Themes -> Window frames).
        from wfde.common.ini import wayfire_config_path
        self._ini_monitor = Gio.File.new_for_path(wayfire_config_path()).monitor_file(
            Gio.FileMonitorFlags.NONE, None)
        self._ini_monitor.connect("changed", lambda *_: self.queue())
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
            dark = theme.is_dark()
            apply(dark, cfg["appearance.qt_light_scheme"], cfg["appearance.qt_dark_scheme"],
                  accent, self._settings.get_string("icon-theme") or None,
                  decoration=decoration_colors(dark),
                  fonts=kde_fonts(self._settings.get_string("font-name"),
                                  self._settings.get_string("monospace-font-name")))
        except (OSError, UnicodeError) as e:
            print(f"wfde: cannot update kdeglobals: {e}", file=sys.stderr)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv == ["--has-platformtheme"]:
        return 0 if platform_theme_available() else 1
    print("usage: python3 -m wfde.common.qt_theme --has-platformtheme", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
