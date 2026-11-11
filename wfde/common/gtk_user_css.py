"""WFDE's GTK 4 tweaks (Chromium's frame), applied only inside a WFDE session.

GTK 4 applies the user stylesheet ($XDG_CONFIG_HOME/gtk-4.0/gtk.css) on top
of any theme, but that file is shared by every desktop the user logs into. So
it only gets one marked @import of a session file in $XDG_RUNTIME_DIR, which
wfde-session writes when it starts and removes, together with the import, when
it ends:

    python3 -m wfde.common.gtk_user_css enable /usr/share/wfde/gtk4-chromium.css
    python3 -m wfde.common.gtk_user_css disable

Other sessions (GNOME, ...) never see WFDE's rules: normally the import is gone,
and after a crash it points at a runtime file that no longer exists (the
runtime directory is emptied at logout), which GTK skips with a warning.

The import is the first line of the file (GTK, like CSS, wants imports before
rules) and carries a marker comment so it can be found again. Everything else
in the file is kept. A symlinked gtk.css belongs to another tool and is left
alone.
"""

import json
import os
from pathlib import Path
import sys
import tempfile

MARKER = "/* wfde session styling, removed when the session ends */"
# Imports written by earlier versions, which applied in every session.
OLD_MARKERS = ("/* wfde: Windows 11 caption buttons for Chromium */",)


def _import(path):
    return f"@import url({json.dumps(Path(path).resolve().as_uri())});"


def _is_ours(line):
    return any(marker in line for marker in (MARKER, *OLD_MARKERS))


def import_line(session_css):
    return f"{_import(session_css)} {MARKER}"


def with_import(text, session_css):
    """The file's new text, or None if it already imports `session_css`."""
    line = import_line(session_css)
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


def user_css_path():
    config = os.environ.get("XDG_CONFIG_HOME", "")
    base = Path(config) if config.startswith("/") else Path.home() / ".config"
    return base / "gtk-4.0" / "gtk.css"


def session_css_path():
    runtime = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime.startswith("/"):
        raise OSError("XDG_RUNTIME_DIR is not set")
    return Path(runtime) / "wfde" / "gtk-4.0.css"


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


def _read(path):
    if path.is_symlink():
        raise OSError(f"{path} is a symlink, not changing it")
    try:
        return path.read_text(encoding="utf-8"), path.stat().st_mode & 0o7777
    except FileNotFoundError:
        return None, 0o644


def enable(stylesheet, user_css=None, session_css=None):
    """Apply `stylesheet` to GTK 4 apps of this session."""
    user_css = Path(user_css or user_css_path())
    session_css = Path(session_css or session_css_path())
    _write(session_css, _import(stylesheet) + "\n", 0o644)
    text, mode = _read(user_css)
    new = with_import(text or "", session_css)
    if new is not None:
        _write(user_css, new, mode)


def disable(user_css=None, session_css=None):
    """Undo enable(). A gtk.css that held only WFDE's import is removed."""
    user_css = Path(user_css or user_css_path())
    try:
        session_css = Path(session_css or session_css_path())
        session_css.unlink(missing_ok=True)
    except OSError:
        pass
    text, mode = _read(user_css)
    new = without_import(text) if text is not None else None
    if new == "":
        user_css.unlink()
    elif new is not None:
        _write(user_css, new, mode)


def main(argv):
    try:
        if len(argv) == 3 and argv[1] == "enable":
            if not Path(argv[2]).is_file():
                raise OSError(f"{argv[2]} not found")
            enable(argv[2])
        elif len(argv) == 2 and argv[1] == "disable":
            disable()
        else:
            print("usage: python3 -m wfde.common.gtk_user_css enable STYLESHEET | disable",
                  file=sys.stderr)
            return 2
    except (OSError, UnicodeDecodeError) as error:
        print(f"wfde: GTK user stylesheet unchanged: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
