"""The Intide icon theme covers what Intide uses and survives GTK's recoloring."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
THEME = ROOT / "data/icon-themes/Intide"
ICONS = THEME / "symbolic"
SOURCES = [*ROOT.glob("crates/**/*.rs"), *ROOT.glob("intide/**/*.py")]
# Looked up in hicolor by the Union style only.
UNION_ONLY = re.compile(r"intide-(chevron-\w+|close)-symbolic")


class IconThemeTest(unittest.TestCase):
    def test_covers_every_symbolic_icon_intide_uses(self):
        used = set()
        for source in SOURCES:
            used.update(re.findall(r'"([a-z0-9-]+-symbolic)"', source.read_text()))
        self.assertGreater(len(used), 80)
        missing = [n for n in sorted(used) if not UNION_ONLY.fullmatch(n) and not (ICONS / f"{n}.svg").exists()]
        self.assertEqual(missing, [])

    def test_covers_every_battery_state_of_upower(self):
        for level in ("empty", "caution", "low", "good", "full"):
            for suffix in ("", "-charging"):
                self.assertTrue((ICONS / f"battery-{level}{suffix}-symbolic.svg").exists(), level + suffix)
        for name in ("full-charged", "missing"):
            self.assertTrue((ICONS / f"battery-{name}-symbolic.svg").exists(), name)

    def test_icons_are_filled_paths_in_the_text_color(self):
        # GTK fills every plain path, so a stroked outline would become a solid shape.
        for file in ICONS.iterdir():
            with self.subTest(icon=file.name):
                root = ET.parse(file).getroot()
                shapes = [e for e in root if not e.tag.endswith("}style")]
                self.assertTrue(shapes)
                for shape in shapes:
                    self.assertTrue(shape.tag.endswith("}path"))
                    self.assertLessEqual(set(shape.keys()), {"class", "fill", "opacity", "transform", "d"})
                    self.assertEqual((shape.get("class"), shape.get("fill")), ("ColorScheme-Text", "currentColor"))

    def test_settings_lists_icon_themes_but_not_cursor_themes(self):
        import gi
        gi.require_version("Gtk", "4.0")
        gi.require_version("Adw", "1")
        from intide.settings.pages import personalization
        with tempfile.TemporaryDirectory(prefix="intide-icon-theme-") as directory:
            for name, content in (("Intide-Dark", "symbolic"), ("Pointers", "cursors")):
                (Path(directory) / name / content).mkdir(parents=True)
                (Path(directory) / name / "index.theme").touch()
            with mock.patch.object(personalization, "_icon_bases", return_value=[directory, str(THEME.parent)]):
                self.assertEqual(personalization._theme_names("icons"), ["Intide", "Intide-Dark"])

    def test_theme_follows_dark_mode(self):
        script = """
import sys
sys.path.insert(0, sys.argv[1])
from intide.common import theme
settings = theme.settings()
settings.set_string("icon-theme", "Intide")
for dark, name in ((True, "Intide-Dark"), (False, "Intide")):
    theme.set_dark(dark)
    assert settings.get_string("icon-theme") == name, settings.get_string("icon-theme")
"""
        with tempfile.TemporaryDirectory(prefix="intide-icon-theme-") as directory:
            env = {**os.environ, "HOME": directory, "XDG_CONFIG_HOME": directory, "XDG_DATA_HOME": directory,
                   "GSETTINGS_BACKEND": "memory", "INTIDE_HELPER": "true"}
            result = subprocess.run([sys.executable, "-c", script, str(ROOT)],
                                    env=env, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_gtk_finds_the_icons_in_the_theme(self):
        script = """
import sys
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk
theme = Gtk.IconTheme.new()
theme.set_search_path([sys.argv[1]])
theme.set_theme_name("Intide")
for name, direction, file in (
        ("emblem-system-symbolic", Gtk.TextDirection.LTR, "emblem-system-symbolic.svg"),
        ("go-next-symbolic", Gtk.TextDirection.LTR, "go-next-symbolic.svg"),
        ("go-next-symbolic", Gtk.TextDirection.RTL, "go-next-symbolic-rtl.svg")):
    icon = theme.lookup_icon(name, None, 16, 1, direction, 0)
    assert icon.is_symbolic(), name
    assert icon.get_file().get_basename() == file, icon.get_file().get_path()
"""
        with tempfile.TemporaryDirectory(prefix="intide-icon-theme-") as directory:
            env = {**os.environ, "HOME": directory, "XDG_DATA_HOME": directory,
                   "XDG_DATA_DIRS": directory, "XDG_CACHE_HOME": directory}
            result = subprocess.run([sys.executable, "-c", script, str(THEME.parent)],
                                    env=env, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
