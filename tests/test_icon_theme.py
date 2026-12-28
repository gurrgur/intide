"""The Intide icon theme covers what Intide uses and survives GTK's recoloring."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))  # not an installed intide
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

    def test_app_icons_stay_in_color_and_toolbar_icons_are_thin(self):
        # GLib adds NAME-symbolic to the names of an app's icon, and GTK tries
        # all names in one theme before it turns to the next.
        script = """
import sys
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gio, Gtk
theme = Gtk.IconTheme.new()
theme.set_search_path([sys.argv[1]])
for name in ("Intide", "Intide-Dark"):
    theme.set_theme_name(name)
    for icon, size, scale, file in (
            ("preferences-system", 32, 1, "32x32/apps/preferences-system.svg"),
            ("folder", 32, 1, "folders/32/folder.svg"),
            ("folder-download", 48, 1, "folders/48/folder-download.svg"),
            ("folder", 24, 2, "folders/24@2x/folder.svg"),
            ("folder", 16, 1, "plain/16/folder.svg"),
            ("org.kde.dolphin", 16, 1, "folders/16/org.kde.dolphin.svg"),
            ("org.kde.dolphin", 32, 1, "folders/32/org.kde.dolphin.svg"),
            # The Open button of Qt apps.
            ("folder-open", 24, 2, "plain/24@2x/folder-open.svg"),
            ("folder-symbolic", 32, 1, "symbolic/folder-symbolic.svg"),
            # Toolbars and menus of Qt apps.
            ("edit-copy", 16, 1, "plain/16/edit-copy.svg"),
            ("edit-copy", 22, 1, "plain/22/edit-copy.svg"),
            ("edit-copy", 22, 2, "plain/22@2x/edit-copy.svg")):
        found = theme.lookup_by_gicon(Gio.ThemedIcon.new(icon), size, scale, 0, 0).get_file()
        assert found.get_path().endswith("/" + file), f"{name}: {found.get_path()}"
"""
        with tempfile.TemporaryDirectory(prefix="intide-icon-theme-") as directory:
            icons = Path(directory)
            for name, parent in (("Intide", "Papirus"), ("Intide-Dark", "Papirus-Dark")):
                shutil.copytree(THEME.parent / name, icons / name)
                shutil.copytree(ICONS, icons / name / "symbolic", dirs_exist_ok=True)
                (icons / name / "papirus").symlink_to(f"../{parent}")
                for file in ("32x32/apps/preferences-system.svg", "32x32/places/folder.svg",
                             "22x22/actions/edit-copy.svg"):
                    path = icons / parent / file
                    path.parent.mkdir(parents=True)
                    path.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32"/>')
            subprocess.run([sys.executable, ROOT / "tools/icon-theme/install_plain.py", directory], check=True, timeout=15,
                           env={k: v for k, v in os.environ.items() if k != "DESTDIR"})
            env = {**os.environ, "HOME": directory, "XDG_DATA_HOME": directory,
                   "XDG_DATA_DIRS": directory, "XDG_CACHE_HOME": directory}
            result = subprocess.run([sys.executable, "-c", script, directory],
                                    env=env, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(Path("/usr/share/icons/Papirus/index.theme").exists(), "needs Papirus")
    def test_every_folder_exists_in_papirus(self):
        with tempfile.TemporaryDirectory(prefix="intide-icon-theme-") as directory:
            icons = Path(directory)
            subprocess.run([sys.executable, ROOT / "tools/icon-theme/install_plain.py", directory], check=True, timeout=15,
                           env={k: v for k, v in os.environ.items() if k != "DESTDIR"})
            for name, parent in (("Intide", "Papirus"), ("Intide-Dark", "Papirus-Dark")):
                (icons / name / "papirus").symlink_to(f"/usr/share/icons/{parent}")
                links = list((icons / name / "folders").glob("*/*.svg"))
                self.assertGreater(len(links), 1000)
                self.assertEqual([str(link) for link in links if not link.exists()], [])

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
