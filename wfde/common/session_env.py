"""Session environment variables from ~/.config/wfde/environment.

wfde-session loads the file before starting the compositor, so the variables reach the
compositor (e.g. WLR_RENDERER=vulkan) and, through wfde-session-start, the
session services and the apps started from the shell.

Format, one variable per line:

    # comment
    WLR_RENDERER=vulkan
    export MOZ_ENABLE_WAYLAND=1        # "export" is optional
    PATH=$HOME/.local/bin:${PATH}      # $VAR and ${VAR} are expanded
    GREETING="hello world"             # quotes are removed
    LITERAL='$NOT_EXPANDED'            # single quotes: no expansion

Nothing is executed: the file is parsed here and printed as shell-quoted export
statements for wfde-session to evaluate. Variables the session itself owns are
refused with a warning (shown in the journal).
"""

import os
import re
import shlex
import sys

_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*$")
_VAR = re.compile(r"\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))")

# The session sets these, or they select WFDE's policy; overriding them breaks the session.
RESERVED = {"WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_SESSION_ID", "DBUS_SESSION_BUS_ADDRESS",
            "WFDE_WAYFIRE_CONFIG", "WFDE_LABWC_CONFIG", "WFDE_COMPOSITOR",
            "WFDE_SESSION_VARS", "WAYFIRE_SOCKET",
            "QT_STYLE_OVERRIDE", "UNION_STYLE_NAME", "QT_QUICK_CONTROLS_STYLE"}
RESERVED_PREFIXES = ("WAYFIRE_", "LABWC_")


def _reserved(name):
    return name in RESERVED or name.startswith(RESERVED_PREFIXES)


def parse(text, environ=None):
    """Return ([(name, value), ...], [warning, ...]) for the file's contents."""
    env = dict(os.environ if environ is None else environ)
    result, warnings = [], []
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("export "):
            line = line[len("export "):].lstrip()
        name, sep, value = line.partition("=")
        name, value = name.strip(), value.strip()
        if not sep or not _NAME.match(name):
            warnings.append(f"line {number}: expected NAME=VALUE, ignored")
            continue
        if _reserved(name):
            warnings.append(f"line {number}: {name} is managed by the wfde session, ignored")
            continue
        if len(value) >= 2 and value[0] == value[-1] == "'":
            value = value[1:-1]
        else:
            if len(value) >= 2 and value[0] == value[-1] == '"':
                value = value[1:-1]
            value = _VAR.sub(lambda m: env.get(m.group(1) or m.group(2), ""), value)
        env[name] = value
        result.append((name, value))
    return result, warnings


def shell(variables):
    """Shell statements exporting the variables, plus WFDE_SESSION_VARS listing them."""
    lines = [f"export {name}={shlex.quote(value)}" for name, value in variables]
    names = " ".join(dict.fromkeys(name for name, _ in variables))
    lines.append(f"export WFDE_SESSION_VARS={shlex.quote(names)}")
    return "\n".join(lines)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 1:
        print("usage: python3 -m wfde.common.session_env FILE", file=sys.stderr)
        return 2
    try:
        with open(argv[0], encoding="utf-8") as stream:
            text = stream.read()
    except FileNotFoundError:
        text = ""
    except (OSError, UnicodeDecodeError) as error:
        print(f"wfde-session: cannot read {argv[0]}: {error}", file=sys.stderr)
        text = ""
    variables, warnings = parse(text)
    for warning in warnings:
        print(f"wfde-session: {argv[0]}: {warning}", file=sys.stderr)
    print(shell(variables))
    return 0


if __name__ == "__main__":
    sys.exit(main())
