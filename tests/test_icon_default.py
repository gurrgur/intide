"""Intide's icons are the default in Intide sessions, and only there."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = "org.gnome.desktop.interface.gschema.xml"

SCRIPT = """
import sys
sys.path.insert(0, sys.argv[1])
from intide.common import theme
settings = theme.settings()
if sys.argv[2]:
    settings.set_string("icon-theme", sys.argv[2])
seen = [settings.get_string("icon-theme")]
for dark in (True, False):
    theme.set_dark(dark)
    seen.append(settings.get_string("icon-theme"))
print(*seen, settings.get_user_value("icon-theme") is not None)
"""


class IconDefaultTest(unittest.TestCase):
    def setUp(self):
        dirs = os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share"
        schemas = next((d for d in (Path(p) / "glib-2.0/schemas" for p in dirs.split(":")) if (d / SCHEMA).exists()), None)
        if schemas is None:
            self.skipTest("gsettings-desktop-schemas is not installed")
        temp = tempfile.TemporaryDirectory(prefix="intide-icon-default-")
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        for file in (schemas / SCHEMA, schemas / "org.gnome.desktop.enums.xml", ROOT / "data/10_intide.gschema.override"):
            shutil.copy(file, self.dir)
        subprocess.run(["glib-compile-schemas", "--strict", self.dir], check=True, capture_output=True)
        self.ini = self.dir / "gtk-3.0/settings.ini"
        self.ini.parent.mkdir()
        self.ini.write_text("[Settings]\ngtk-icon-theme-name=Other\n")

    def toggle(self, desktop, chosen=""):
        """The icon theme before, in dark mode and in light mode, and whether it is stored."""
        env = {**os.environ, "HOME": str(self.dir), "XDG_CONFIG_HOME": str(self.dir), "XDG_DATA_HOME": str(self.dir),
               "GSETTINGS_BACKEND": "memory", "GSETTINGS_SCHEMA_DIR": str(self.dir),
               "XDG_CURRENT_DESKTOP": desktop, "INTIDE_HELPER": "true"}
        result = subprocess.run([sys.executable, "-c", SCRIPT, str(ROOT), chosen],
                                env=env, capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.split()

    def test_default_is_never_stored(self):
        self.assertEqual(self.toggle("intide"), ["Intide", "Intide", "Intide", "False"])
        self.assertIn("gtk-icon-theme-name=Other", self.ini.read_text())

    def test_other_desktops_keep_their_default(self):
        self.assertEqual(self.toggle("GNOME"), ["Adwaita", "Adwaita", "Adwaita", "False"])

    def test_chosen_theme_wins_and_follows_the_mode(self):
        self.assertEqual(self.toggle("intide", "Other"), ["Other", "Other", "Other", "True"])
        self.assertEqual(self.toggle("intide", "Papirus"), ["Papirus", "Papirus-Dark", "Papirus", "True"])
        self.assertEqual(self.toggle("intide", "Intide"), ["Intide", "Intide-Dark", "Intide", "True"])
        self.assertIn("gtk-icon-theme-name=Intide", self.ini.read_text())


if __name__ == "__main__":
    unittest.main()
