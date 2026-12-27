"""Isolate GTK4 from discovery's GTK3 tests, using existing Broadway pattern."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


class LabwcSettingsGtkTest(unittest.TestCase):
    def test_settings_widgets(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix="intide-labwc-settings-") as directory:
            runtime = Path(directory) / "runtime"
            runtime.mkdir(mode=0o700)
            env = {**os.environ, "PYTHONPATH": str(root),
                   "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": directory,
                   "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":71",
                   "GSETTINGS_BACKEND": "memory"}
            with tempfile.TemporaryFile() as log:
                server = subprocess.Popen(
                    ["gtk4-broadwayd", "--port=0", "--address=127.0.0.1", ":71"],
                    env=env, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 5
                    while not (runtime / "broadway72.socket").exists():
                        if server.poll() is not None or time.monotonic() > deadline:
                            log.seek(0)
                            self.fail(log.read().decode())
                        time.sleep(.03)
                    for suite in ("labwc_settings_gtk4", "background_gtk4"):
                        subprocess.run([sys.executable, f"tests/{suite}.py", "-v"],
                                       cwd=root, env=env, check=True, timeout=30)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    server.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
