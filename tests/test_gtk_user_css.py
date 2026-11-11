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
        root = Path(self.dir.name)
        self.path = root / "config" / "gtk-4.0" / "gtk.css"
        self.session = root / "run" / "wfde" / "gtk-4.0.css"

    def tearDown(self):
        self.dir.cleanup()

    def enable(self):
        G.enable(CSS, self.path, self.session)

    def disable(self):
        G.disable(self.path, self.session)

    def test_enable_creates_files_and_disable_removes_them(self):
        self.enable()
        self.assertEqual(self.path.read_text(), G.import_line(self.session) + "\n")
        self.assertEqual(self.session.read_text(), f'@import url("{CSS.resolve().as_uri()}");\n')
        self.disable()
        self.assertFalse(self.path.exists())
        self.assertFalse(self.session.exists())

    def test_keeps_user_rules_and_mode(self):
        self.path.parent.mkdir(parents=True)
        original = '@import url("mine.css");\nwindow { color: red; }\n'
        self.path.write_text(original)
        os.chmod(self.path, 0o600)
        self.enable()
        lines = self.path.read_text().splitlines()
        self.assertEqual(lines, [G.import_line(self.session), '@import url("mine.css");', "window { color: red; }"])
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
        self.disable()
        self.assertEqual(self.path.read_text(), original)
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)

    def test_idempotent_and_replaces_old_imports(self):
        self.path.parent.mkdir(parents=True)
        old = '@import url("file:///x/gtk4-chromium.css"); ' + G.OLD_MARKERS[0]
        self.path.write_text("a {}\n" + old + "\n")
        self.enable()
        first = self.path.read_text()
        self.assertEqual(first.splitlines(), [G.import_line(self.session), "a {}"])
        self.enable()
        self.assertEqual(self.path.read_text(), first)

    def test_disable_without_import_changes_nothing(self):
        self.disable()
        self.assertFalse(self.path.exists())
        self.path.parent.mkdir(parents=True)
        self.path.write_text("a {}")
        self.disable()
        self.assertEqual(self.path.read_text(), "a {}")

    def test_leaves_symlinks_alone(self):
        self.path.parent.mkdir(parents=True)
        target = Path(self.dir.name) / "dotfiles.css"
        target.write_text("x {}\n")
        self.path.symlink_to(target)
        with self.assertRaises(OSError):
            self.enable()
        self.assertEqual(target.read_text(), "x {}\n")

    def test_needs_runtime_dir(self):
        env = dict(os.environ)
        try:
            os.environ.pop("XDG_RUNTIME_DIR", None)
            with self.assertRaises(OSError):
                G.session_css_path()
        finally:
            os.environ.clear()
            os.environ.update(env)


class ChromiumStylesheetTest(unittest.TestCase):
    def test_only_targets_chromium_style_contexts(self):
        # Chromium adds the .chromium class to every GTK node it styles; real
        # GTK 4 widgets never carry it, so every compound selector needs it.
        body = re.sub(r"/\*.*?\*/", "", CSS.read_text(), flags=re.S)
        for rule in body.split("}"):
            selectors = rule.split("{")[0]
            for selector in filter(str.strip, selectors.split(",")):
                for compound in selector.replace(">", " ").split():
                    if compound != "image":
                        self.assertIn(".chromium", compound, selector)

    def test_icons_exist(self):
        for url in re.findall(r'url\("([^"]+)"\)', CSS.read_text()):
            self.assertTrue((CSS.parent / url).is_file(), url)


if __name__ == "__main__":
    unittest.main()
