"""Keep native-frame GTK4 checks separate from GTK3 test discovery."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


class NativeFramesGtkTest(unittest.TestCase):
    def test_native_frame_widgets(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix='intide-labwc-frames-') as directory:
            runtime = Path(directory) / 'runtime'
            runtime.mkdir(mode=0o700)
            env = {**os.environ, 'PYTHONPATH': str(root), 'XDG_RUNTIME_DIR': str(runtime),
                   'XDG_CONFIG_HOME': directory, 'GDK_BACKEND': 'broadway',
                   'BROADWAY_DISPLAY': ':73', 'GSETTINGS_BACKEND': 'memory'}
            with tempfile.TemporaryFile() as log:
                server = subprocess.Popen(['gtk4-broadwayd', '--port=0', '--address=127.0.0.1', ':73'],
                                          env=env, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 5
                    while not (runtime / 'broadway74.socket').exists():
                        if server.poll() is not None or time.monotonic() > deadline:
                            log.seek(0)
                            self.fail(log.read().decode())
                        time.sleep(.03)
                    subprocess.run([sys.executable, 'tests/labwc_frames_gtk4.py', '-v'],
                                   cwd=root, env=env, check=True, timeout=30)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    server.wait(timeout=5)


if __name__ == '__main__':
    unittest.main()
