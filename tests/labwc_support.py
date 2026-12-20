"""Test support for the labwc profile editor in intide-helper."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def helper():
    """intide-helper from the environment or the source tree's cargo build."""
    path = os.environ.get("INTIDE_HELPER")
    if not path:
        # Source tree: (re)build so tests never run a stale helper.
        subprocess.run(["cargo", "build", "-q", "-p", "intide-helper"], cwd=ROOT, check=True)
        path = str(ROOT / "target" / "debug" / "intide-helper")
    os.environ["INTIDE_HELPER"] = path
    return path


class FakeLabwc:
    """A process standing in for labwc: counts the SIGHUPs that ask it to reconfigure."""

    def __init__(self):
        self._dir = tempfile.TemporaryDirectory()
        self.log = Path(self._dir.name) / "hup"
        self.log.write_text("")
        code = ("import signal, sys, time\n"
                "signal.signal(signal.SIGHUP, lambda *a: open(sys.argv[1], 'a').write('hup\\n'))\n"
                "print('ready', flush=True)\n"
                "time.sleep(120)\n")
        self.process = subprocess.Popen([sys.executable, "-c", code, str(self.log)], stdout=subprocess.PIPE, text=True)
        self.process.stdout.readline()
        self.pid = str(self.process.pid)

    def hups(self):
        time.sleep(0.05)
        return self.log.read_text().count("hup")

    def close(self):
        self.process.kill()
        self.process.wait()
        self.process.stdout.close()
        self._dir.cleanup()


def fake_helper(directory, log_name="LOG", kanshi=None, lifetime_probe=None):
    """A intide-helper stand-in for session script tests: logs commands with
    side effects, runs run-kanshi as @kanshi, optionally replaces
    session-lifetime with @lifetime_probe, and hands the rest to the real one."""
    real = helper()
    lines = ['#!/bin/sh', 'case "$1" in',
             f' display-init) printf "displays init\\n" >> "${log_name}"; exit 0;;',
             f' theme-init-labwc) printf "theme init-labwc\\n" >> "${log_name}"; exit 0;;',
             f' session-styles) printf "styles %s\\n" "$2" >> "${log_name}"; exit 0;;']
    if kanshi:
        lines.append(f' run-kanshi) exec "{kanshi}";;')
    if lifetime_probe:
        lines.append(f' session-lifetime) {lifetime_probe};;')
    lines += ['esac', f'exec "{real}" "$@"', '']
    path = Path(directory) / "intide-helper"
    path.write_text("\n".join(lines))
    path.chmod(0o755)
    return path


def session_env(text, environ):
    """(variables, warnings) as `intide-helper session-env` reports them."""
    import shlex
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "environment"
        path.write_text(text)
        result = subprocess.run([helper(), "session-env", str(path)], env=environ,
                                capture_output=True, text=True, check=True)
    variables = []
    for line in result.stdout.splitlines():
        name, value = shlex.split(line)[1].split("=", 1)
        if name != "INTIDE_SESSION_VARS":
            variables.append((name, value))
    prefix = f"intide-session: {path}: "
    warnings = [w[len(prefix):] for w in result.stderr.splitlines() if w.startswith(prefix)]
    return variables, warnings
