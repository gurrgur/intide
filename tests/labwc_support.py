"""Test support for the labwc profile editor in wfde-helper."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def helper():
    """wfde-helper from the environment or the source tree's cargo build."""
    path = os.environ.get("WFDE_HELPER")
    if not path:
        # Source tree: (re)build so tests never run a stale helper.
        subprocess.run(["cargo", "build", "-q", "-p", "wfde-helper"], cwd=ROOT, check=True)
        path = str(ROOT / "target" / "debug" / "wfde-helper")
    os.environ["WFDE_HELPER"] = path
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
