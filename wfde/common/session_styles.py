"""WFDE's app styling, applied only inside a WFDE session.

wfde-session writes the session's stylesheets into $XDG_RUNTIME_DIR/wfde/ when
it starts (`enable`) and removes them when it ends (`disable`). Each one only
imports a stylesheet installed with WFDE:

    gtk-4.0.css   gtk4-session.css    GTK 4 corners and caption buttons
                  chromium.css        Chromium's and Chrome's frame and caption
                                      buttons (GTK 4 on Wayland)
    gtk-3.0.css   gtk3-session.css    GTK 3 corners and caption buttons (and
                                      Firefox/Thunderbird corners)
                  chromium.css        the same, for Chromium on GTK 3 (X11/XWayland
                                      or --gtk-version=3)
    mozilla.css   mozilla-chrome.css  Firefox/Thunderbird caption buttons

Apps find them through one marked @import in files they always read:

- $XDG_CONFIG_HOME/gtk-{3,4}.0/gtk.css, the user stylesheets of GTK. They are
  shared by every desktop, so the import is added by `enable` and removed by
  `disable`. After a crash it points at a runtime file that no longer exists
  (the runtime directory is emptied at logout), which GTK skips with a warning.
- chrome/userChrome.css of every Firefox and Thunderbird profile. Gecko skips
  a missing import silently, so this import stays. The profile's user.js turns
  on userChrome.css and Gecko's own rounded bottom corners (the radius comes
  from the GTK theme, so outside WFDE it matches that desktop).

Imports go first (GTK, like CSS, wants imports before rules) and carry a marker
comment so they can be found again; everything else in the files is kept.
Symlinked files belong to another tool and are left alone.

    python3 -m wfde.common.session_styles enable /usr/share/wfde
    python3 -m wfde.common.session_styles disable
"""

import configparser
import json
import os
from pathlib import Path
import sys
import tempfile

MARKER = "/* wfde session styling */"
# Imports written by earlier versions of this module.
OLD_MARKERS = ("/* wfde: Windows 11 caption buttons for Chromium */",
               "/* wfde session styling, removed when the session ends */")
PREFS_MARKER = "// wfde: userChrome.css, rounded bottom corners"
PREFS = {
    "toolkit.legacyUserProfileCustomizations.stylesheets": "true",
    "widget.gtk.rounded-bottom-corners.enabled": "true",
}

# Session file name -> installed stylesheets it imports, in cascade order.
SESSION_FILES = {
    "gtk-4.0.css": ("gtk4-session.css", "chromium.css"),
    "gtk-3.0.css": ("gtk3-session.css", "chromium.css"),
    "mozilla.css": ("mozilla-chrome.css",),
}
# GTK user stylesheet directory -> session file it imports.
GTK_USER_CSS = {"gtk-4.0": "gtk-4.0.css", "gtk-3.0": "gtk-3.0.css"}
# Directories holding profiles.ini, relative to $HOME or $XDG_CONFIG_HOME.
MOZILLA_HOME_DIRS = (".mozilla/firefox", ".thunderbird")
MOZILLA_CONFIG_DIRS = ("mozilla/firefox", "thunderbird")


def _uri(path):
    return Path(path).resolve().as_uri()


def _import(path):
    return f"@import url({json.dumps(_uri(path))});"


def import_line(path):
    return f"{_import(path)} {MARKER}"


def _is_ours(line):
    return any(marker in line for marker in (MARKER, *OLD_MARKERS))


def with_import(text, path):
    """The file's new text, or None if it already imports `path` first."""
    line = import_line(path)
    lines = text.splitlines()
    kept = [old for old in lines if not _is_ours(old)]
    if lines[:1] == [line] and len(kept) == len(lines) - 1:
        return None
    return "\n".join([line, *kept]) + "\n"


def without_import(text):
    """The file's text without WFDE's import, or None if it has none."""
    lines = text.splitlines()
    kept = [old for old in lines if not _is_ours(old)]
    if len(kept) == len(lines):
        return None
    return "\n".join(kept) + "\n" if kept else ""


def with_prefs(text):
    """user.js with WFDE's prefs, or None if it already has them."""
    lines = text.splitlines()
    kept = [old for old in lines if PREFS_MARKER not in old]
    ours = [f'user_pref("{name}", {value}); {PREFS_MARKER}' for name, value in PREFS.items()]
    if lines[len(kept):] == ours and kept == lines[:len(kept)]:
        return None
    return "\n".join([*kept, *ours]) + "\n"


def _config_home():
    config = os.environ.get("XDG_CONFIG_HOME", "")
    return Path(config) if config.startswith("/") else Path.home() / ".config"


def session_dir():
    runtime = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime.startswith("/"):
        raise OSError("XDG_RUNTIME_DIR is not set")
    return Path(runtime) / "wfde"


def mozilla_profiles(home=None, config_home=None):
    """Profile directories listed in Firefox's and Thunderbird's profiles.ini."""
    home = Path(home or Path.home())
    config_home = Path(config_home or _config_home())
    roots = [home / d for d in MOZILLA_HOME_DIRS] + [config_home / d for d in MOZILLA_CONFIG_DIRS]
    profiles = []
    for root in roots:
        ini = configparser.ConfigParser(interpolation=None, strict=False)
        try:
            if not ini.read(root / "profiles.ini", encoding="utf-8"):
                continue
        except configparser.Error:
            continue
        for section in ini.sections():
            path = ini[section].get("Path")
            if not section.startswith("Profile") or not path:
                continue
            relative = ini[section].get("IsRelative", "1") == "1"
            profile = (root / path) if relative else Path(path)
            if profile.is_dir() and profile not in profiles:
                profiles.append(profile)
    return profiles


def _read(path):
    if path.is_symlink():
        raise OSError(f"{path} is a symlink, not changing it")
    try:
        return path.read_text(encoding="utf-8"), path.stat().st_mode & 0o7777
    except FileNotFoundError:
        return None, 0o644


def _write(path, text, mode):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    except BaseException:
        os.unlink(tmp)
        raise


def _update(path, change):
    """Apply change(text) -> new text | None | "" (delete) to a file."""
    text, mode = _read(path)
    new = change(text)
    if new == "":
        path.unlink()
    elif new is not None:
        _write(path, new, mode)


def enable(datadir, session=None, config_home=None, home=None):
    """Apply WFDE's styling to apps started in this session. Returns errors."""
    session = Path(session or session_dir())
    config_home = Path(config_home or _config_home())
    errors = []
    for name, stylesheets in SESSION_FILES.items():
        text = "".join(_import(Path(datadir) / sheet) + "\n" for sheet in stylesheets)
        _write(session / name, text, 0o644)
    targets = [(config_home / d / "gtk.css", session / f) for d, f in GTK_USER_CSS.items()]
    for profile in mozilla_profiles(home, config_home):
        targets.append((profile / "chrome" / "userChrome.css", session / "mozilla.css"))
        try:
            _update(profile / "user.js", lambda text: with_prefs(text or ""))
        except (OSError, UnicodeDecodeError) as error:
            errors.append(str(error))
    for path, imported in targets:
        try:
            _update(path, lambda text, imported=imported: with_import(text or "", imported))
        except (OSError, UnicodeDecodeError) as error:
            errors.append(str(error))
    return errors


def disable(session=None, config_home=None):
    """Undo enable() for other sessions. Returns errors.

    Mozilla profiles keep their import, which finds nothing outside WFDE.
    A gtk.css that held only WFDE's import is removed."""
    config_home = Path(config_home or _config_home())
    errors = []
    try:
        session = Path(session or session_dir())
        for name in SESSION_FILES:
            (session / name).unlink(missing_ok=True)
    except OSError as error:
        errors.append(str(error))
    for directory in GTK_USER_CSS:
        try:
            _update(config_home / directory / "gtk.css",
                    lambda text: without_import(text) if text is not None else None)
        except (OSError, UnicodeDecodeError) as error:
            errors.append(str(error))
    return errors


def main(argv):
    try:
        if len(argv) == 3 and argv[1] == "enable":
            if not Path(argv[2]).is_dir():
                raise OSError(f"{argv[2]} not found")
            errors = enable(argv[2])
        elif len(argv) == 2 and argv[1] == "disable":
            errors = disable()
        else:
            print("usage: python3 -m wfde.common.session_styles enable DATADIR | disable",
                  file=sys.stderr)
            return 2
    except OSError as error:
        errors = [str(error)]
    for error in errors:
        print(f"wfde: session styling: {error}", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
