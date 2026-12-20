"""Qt and KDE color schemes, for Settings.

The shell (Rust) keeps ~/.config/kdeglobals in step with Intide's mode,
schemes, accent, icons, fonts and frame colors. Settings lists the schemes
and reports whether Intide's Qt platform theme is in use.
"""

import os

from gi.repository import GLib

from intide import data_path

DEFAULT_LIGHT = "IntideLight"
DEFAULT_DARK = "IntideDark"

# intide's Qt platform theme plugin (theme/platformtheme.cpp), installed next to
# Qt's own plugins. Qt loads it when QT_QPA_PLATFORMTHEME=intide.
_PLUGIN_NAME = "libintide-platformtheme.so"
_PLUGIN_DIRS = ("/usr/lib/qt6/plugins", "/usr/lib64/qt6/plugins",
                "/usr/lib/x86_64-linux-gnu/qt6/plugins", "/usr/lib/aarch64-linux-gnu/qt6/plugins")


# ---- discovery -------------------------------------------------------------------

def scheme_dirs():
    """Search order: user data dir first (it overrides), then system dirs, then
    the copy shipped in intide's data dir (for source checkouts)."""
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
    """True when intide's Qt 6 platform theme plugin is installed."""
    search = [p for p in os.environ.get("QT_PLUGIN_PATH", "").split(":") if p]
    search += list(dirs or _PLUGIN_DIRS)
    return any(os.path.isfile(os.path.join(d, "platformthemes", _PLUGIN_NAME)) for d in search)


def platform_theme_status():
    """("ok" | "missing" | "other" | "relogin", detail) for the settings page:
    in use, the plugin not installed, another platform theme chosen
    (detail = its name), or installed but not active until the next login."""
    current = os.environ.get("QT_QPA_PLATFORMTHEME", "")
    if current == "intide":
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
