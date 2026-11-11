"""Imports WFDE's app styling into the user's GTK 4 stylesheet.

Chromium paints its caption buttons from GTK 4 style contexts when its
appearance is set to GTK. GTK applies the user stylesheet
($XDG_CONFIG_HOME/gtk-4.0/gtk.css) on top of any theme, so a single @import
there gives Chromium Windows 11 caption buttons without a wrapper or a
different GTK theme. The imported rules only match Chromium's style contexts.

The import is the first line of the file (GTK, like CSS, wants imports
before rules) and carries a marker comment, so it can be recognised and
updated when the installed path changes. Everything else in the file is kept.
A symlinked gtk.css belongs to another tool and is left alone.

    python3 -m wfde.common.gtk_user_css /usr/share/wfde/gtk4-chromium.css
"""

import json
import os
from pathlib import Path
import sys
import tempfile

MARKER = "/* wfde: Windows 11 caption buttons for Chromium */"


def import_line(stylesheet):
    return f"@import url({json.dumps(Path(stylesheet).resolve().as_uri())}); {MARKER}"


def updated(text, stylesheet):
    """The file's new text, or None if it already imports `stylesheet`."""
    line = import_line(stylesheet)
    lines = text.splitlines()
    kept = [old for old in lines if MARKER not in old]
    if lines[:1] == [line] and len(kept) == len(lines) - 1:
        return None
    return "\n".join([line, *kept]) + "\n"


def default_path():
    config = os.environ.get("XDG_CONFIG_HOME", "")
    base = Path(config) if config.startswith("/") else Path.home() / ".config"
    return base / "gtk-4.0" / "gtk.css"


def ensure_import(stylesheet, path=None):
    """Make `path` import `stylesheet`. Returns True if the file was written."""
    path = Path(path or default_path())
    if path.is_symlink():
        raise OSError(f"{path} is a symlink, not changing it")
    try:
        text = path.read_text(encoding="utf-8")
        mode = path.stat().st_mode & 0o7777
    except FileNotFoundError:
        text, mode = "", 0o644
    new = updated(text, stylesheet)
    if new is None:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=".gtk.css.")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(new)
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    except BaseException:
        os.unlink(tmp)
        raise
    return True


def main(argv):
    if len(argv) != 2:
        print("usage: python3 -m wfde.common.gtk_user_css STYLESHEET", file=sys.stderr)
        return 2
    if not Path(argv[1]).is_file():
        print(f"wfde: {argv[1]} not found, GTK user stylesheet unchanged", file=sys.stderr)
        return 1
    try:
        ensure_import(argv[1])
    except (OSError, UnicodeDecodeError) as error:
        print(f"wfde: GTK user stylesheet unchanged: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
