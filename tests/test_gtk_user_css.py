import os
import re
from pathlib import Path
import tempfile
import unittest

from wfde.common import gtk_user_css as G

ROOT = Path(__file__).resolve().parents[1]
CSS = ROOT / "data" / "gtk4-chromium.css"


class GtkUserCssTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = Path(self.dir.name) / "gtk-4.0" / "gtk.css"

    def tearDown(self):
        self.dir.cleanup()

    def test_creates_file(self):
        self.assertTrue(G.ensure_import(CSS, self.path))
        self.assertEqual(self.path.read_text(), G.import_line(CSS) + "\n")

    def test_prepends_and_keeps_user_rules(self):
        self.path.parent.mkdir()
        self.path.write_text('@import url("mine.css");\nwindow { color: red; }\n')
        os.chmod(self.path, 0o600)
        self.assertTrue(G.ensure_import(CSS, self.path))
        lines = self.path.read_text().splitlines()
        self.assertEqual(lines, [G.import_line(CSS), '@import url("mine.css");', "window { color: red; }"])
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)

    def test_idempotent_and_updates_moved_path(self):
        self.assertTrue(G.ensure_import(CSS, self.path))
        self.assertFalse(G.ensure_import(CSS, self.path))
        other = Path(self.dir.name) / "other.css"
        other.write_text("")
        self.path.write_text("a {}\n" + G.import_line(CSS) + "\n")
        self.assertTrue(G.ensure_import(other, self.path))
        self.assertEqual(self.path.read_text().splitlines(), [G.import_line(other), "a {}"])

    def test_leaves_symlinks_alone(self):
        self.path.parent.mkdir()
        target = Path(self.dir.name) / "dotfiles.css"
        target.write_text("x {}\n")
        self.path.symlink_to(target)
        with self.assertRaises(OSError):
            G.ensure_import(CSS, self.path)
        self.assertEqual(target.read_text(), "x {}\n")


class ChromiumStylesheetTest(unittest.TestCase):
    def test_only_targets_chromium_style_contexts(self):
        # Real GTK 4 headerbars have windowhandle/box between headerbar and
        # windowcontrols and no .header-bar class, so every rule must use one
        # of those Chromium-only shapes.
        body = re.sub(r"/\*.*?\*/", "", CSS.read_text(), flags=re.S)
        for rule in body.split("}"):
            selectors = rule.split("{")[0]
            for selector in filter(str.strip, selectors.split(",")):
                self.assertTrue("headerbar.titlebar > windowcontrols" in selector
                                or "headerbar.header-bar" in selector, selector)

    def test_icons_exist(self):
        for url in re.findall(r'url\("([^"]+)"\)', CSS.read_text()):
            self.assertTrue((CSS.parent / url).is_file(), url)


if __name__ == "__main__":
    unittest.main()
