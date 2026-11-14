"""Keep GTK4 and session environment out of unittest discovery."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


class NightLightTest(unittest.TestCase):
    def test_nightlight_and_shell_startup(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix="wfde-nightlight-", dir="/tmp") as home:
            env = {"PATH": "/usr/bin", "HOME": home, "XDG_CONFIG_HOME": home + "/config",
                   "XDG_RUNTIME_DIR": home, "PYTHONPATH": str(root),
                   "PYTHONDONTWRITEBYTECODE": "1", "GSETTINGS_BACKEND": "memory",
                   "DBUS_SESSION_BUS_ADDRESS": "unix:path=" + home + "/no-session-bus",
                   "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=" + home + "/no-system-bus"}
            result = subprocess.run(
                [sys.executable, str(root / "tests/nightlight_checks.py"), "-v"],
                cwd=root, env=env, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
