"""Isolate GTK4 imports from discovery's GTK3 lock checks."""
import os
from pathlib import Path
import subprocess
import sys
import unittest


class ShellCapabilitiesTest(unittest.TestCase):
    def test_shell_capabilities(self):
        root = Path(__file__).resolve().parents[1]
        result = subprocess.run(
            [sys.executable, str(root / "tests/shell_capabilities_checks.py"), "-v"],
            cwd=root, env={**os.environ, "PYTHONPATH": str(root)},
            capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
