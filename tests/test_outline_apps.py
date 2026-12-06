"""Run the outline-only apps page checks in their own GTK4 process."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


class OutlineAppsPageTest(unittest.TestCase):
    def test_outline_apps_page(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix="wfde-outline-apps-") as directory:
            runtime = Path(directory) / "runtime"
            runtime.mkdir(mode=0o700)
            env = {**os.environ, "PYTHONPATH": str(root),
                   "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": directory,
                   "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":7",
                   "GSETTINGS_BACKEND": "memory",
                   # The Wayfire page: never the session's labwc config
                   "WFDE_COMPOSITOR": "wayfire",
                   "WFDE_LABWC_CONFIG": str(Path(directory) / "labwc")}
            with tempfile.TemporaryFile() as log:
                server = subprocess.Popen(
                    ["gtk4-broadwayd", "--port=0", "--address=127.0.0.1", ":7"],
                    env=env, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 5
                    while not (runtime / "broadway8.socket").exists():
                        if server.poll() is not None or time.monotonic() > deadline:
                            log.seek(0)
                            self.fail(log.read().decode())
                        time.sleep(.03)
                    subprocess.run([sys.executable, "tests/outline_apps_gtk4.py", "-v"],
                                   cwd=root, env=env, check=True, timeout=30)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    server.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
