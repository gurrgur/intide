"""Keep GTK4 imports separate from GTK3 tests; no display server needed."""
import os
from pathlib import Path
import subprocess
import sys
import unittest


class LabwcDisplayTest(unittest.TestCase):
    def test_labwc_display_callbacks(self):
        root = Path(__file__).resolve().parent.parent
        subprocess.run([sys.executable, "tests/display_labwc_checks.py", "-v"], cwd=root, check=True,
                       env={**os.environ, "PYTHONPATH": str(root), "GDK_BACKEND": "broadway",
                            "BROADWAY_DISPLAY": ":9999"})


if __name__ == "__main__":
    unittest.main()
