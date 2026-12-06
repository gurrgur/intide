"""Keep GTK4 widget checks isolated from discovery's GTK3 lock tests."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


class BundledPluginSettingsTest(unittest.TestCase):
    def test_settings_widgets(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix="wfde-plugin-settings-") as directory:
            runtime = Path(directory) / "runtime"
            runtime.mkdir(mode=0o700)
            env = {**os.environ, "PYTHONPATH": str(root),
                   "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": directory,
                   "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":5",
                   "GSETTINGS_BACKEND": "memory",
                   # The Wayfire pages: never the session's labwc config
                   "WFDE_COMPOSITOR": "wayfire",
                   "WFDE_LABWC_CONFIG": str(Path(directory) / "labwc")}
            with tempfile.TemporaryFile() as log:
                server = subprocess.Popen(
                    ["gtk4-broadwayd", "--port=0", "--address=127.0.0.1", ":5"],
                    env=env, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 5
                    while not (runtime / "broadway6.socket").exists():
                        if server.poll() is not None or time.monotonic() > deadline:
                            log.seek(0)
                            self.fail(log.read().decode())
                        time.sleep(.03)
                    subprocess.run([sys.executable, "tests/snapping_settings_gtk4.py", "-v"],
                                   cwd=root, env=env, check=True, timeout=30)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    server.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
