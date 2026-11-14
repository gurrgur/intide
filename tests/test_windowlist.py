"""Isolate GTK4 hover-list widget checks from GTK3 test discovery."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


class WindowListGtkTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("gtk4-broadwayd"), "GTK4 Broadway required")
    def test_window_list_widgets(self):
        with tempfile.TemporaryDirectory(prefix="wfde-windowlist-gtk-") as tmp:
            runtime = Path(tmp) / "runtime"
            runtime.mkdir(mode=0o700)
            env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": tmp,
                   "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":84",
                   "GSETTINGS_BACKEND": "memory"}
            with tempfile.TemporaryFile() as log:
                server = subprocess.Popen(["gtk4-broadwayd", "--port=0", "--address=127.0.0.1", ":84"],
                                          env=env, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 5
                    while not (runtime / "broadway85.socket").exists():
                        if server.poll() is not None or time.monotonic() > deadline:
                            log.seek(0)
                            self.fail(log.read().decode())
                        time.sleep(.03)
                    subprocess.run([sys.executable, str(Path(__file__).with_name("windowlist_gtk4.py"))],
                                   env=env, check=True, timeout=30)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    server.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
