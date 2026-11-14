"""Isolate GTK4 imports from GTK3 lock tests; no display server is needed."""
import os
from pathlib import Path
import subprocess
import sys
import unittest


class DisplayTest(unittest.TestCase):
    def test_display_settings(self):
        root = Path(__file__).resolve().parent.parent
        subprocess.run([sys.executable, "tests/display_settings_checks.py", "-v"], cwd=root,
                       check=True, env={**os.environ, "PYTHONPATH": str(root), "WFDE_COMPOSITOR": "wayfire",
                                        "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":9999"})


if __name__ == "__main__":
    unittest.main()
