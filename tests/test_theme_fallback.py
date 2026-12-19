"""Theme helpers survive missing GSettings schemas without aborting."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class ThemeFallbackTest(unittest.TestCase):
    def test_missing_schemas_use_defaults(self):
        script = """
import sys
sys.path.insert(0, sys.argv[1])
from wfde.common import theme
assert theme.settings() is None
assert theme.is_dark() is False
assert theme.accent() == "blue"
assert theme.title_font() == "Segoe UI 9"
theme.set_accent("red")
theme.set_dark(True)
"""
        with tempfile.TemporaryDirectory(prefix="wfde-theme-fallback-") as directory:
            env = {**os.environ, "HOME": directory, "XDG_CONFIG_HOME": directory,
                   "XDG_DATA_HOME": directory, "XDG_DATA_DIRS": directory,
                   "XDG_CACHE_HOME": directory, "GSETTINGS_BACKEND": "memory",
                   "WFDE_COMPOSITOR": "wayfire"}
            env.pop("GSETTINGS_SCHEMA_DIR", None)
            result = subprocess.run([sys.executable, "-c", script, str(ROOT)],
                                    env=env, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)

if __name__ == "__main__":
    unittest.main()
