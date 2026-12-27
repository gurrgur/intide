"""Missing icons fall back to Intide's bundled placeholder instead of recursing."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ICONS = ROOT / "data/icons"

class ShellIconsTest(unittest.TestCase):
    def test_symbolic_icons_have_no_strokes(self):
        # GTK fills every plain path, so a stroked outline becomes a solid shape.
        icons = list(ICONS.glob("**/*-symbolic.svg"))
        self.assertTrue(icons)
        for icon in icons:
            self.assertNotIn("stroke", icon.read_text(), icon.name)

    def test_missing_icon_lookup_terminates_with_placeholder(self):
        script = """
import sys
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk
theme = Gtk.IconTheme.new()
theme.set_search_path([sys.argv[1]])
paintable = theme.lookup_icon("input-keyboard-symbolic", None, 16, 1,
                              Gtk.TextDirection.NONE, 0)
assert paintable is not None
assert paintable.get_file().get_path() == "%s" % sys.argv[2]
"""
        with tempfile.TemporaryDirectory(prefix="intide-shell-icons-") as directory:
            env = {**os.environ, "HOME": directory, "XDG_DATA_HOME": directory,
                   "XDG_DATA_DIRS": directory, "XDG_CACHE_HOME": directory}
            expected = ICONS / "hicolor/scalable/actions/image-missing.svg"
            result = subprocess.run([sys.executable, "-c", script, str(ICONS), str(expected)],
                                    env=env, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)

if __name__ == "__main__":
    unittest.main()
