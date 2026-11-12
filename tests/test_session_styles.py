import os
from pathlib import Path
import re
import tempfile
import unittest

from wfde.common import session_styles as S

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "data"


class SessionStylesTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        root = Path(self.dir.name)
        self.home = root / "home"
        self.config = self.home / ".config"
        self.session = root / "run" / "wfde"
        self.gtk4 = self.config / "gtk-4.0" / "gtk.css"
        self.gtk3 = self.config / "gtk-3.0" / "gtk.css"

    def tearDown(self):
        self.dir.cleanup()

    def enable(self):
        return S.enable(DATA, self.session, self.config, self.home)

    def disable(self):
        return S.disable(self.session, self.config)

    def profile(self, root, name="abc.default", relative=True):
        base = self.home / root
        base.mkdir(parents=True, exist_ok=True)
        path = base / name if relative else Path(self.dir.name) / name
        path.mkdir(parents=True)
        (base / "profiles.ini").write_text(
            f"[General]\nVersion=2\n\n[Profile0]\nName=x\nIsRelative={int(relative)}\nPath={name if relative else path}\n")
        return path

    def test_session_files_import_installed_stylesheets(self):
        self.assertEqual(self.enable(), [])
        for name, stylesheets in S.SESSION_FILES.items():
            self.assertEqual((self.session / name).read_text(), "".join(
                f'@import url("{(DATA / sheet).resolve().as_uri()}");\n' for sheet in stylesheets))
            for sheet in stylesheets:
                self.assertTrue((DATA / sheet).is_file())

    def test_gtk_imports_added_and_removed(self):
        self.enable()
        self.assertEqual(self.gtk4.read_text(), S.import_line(self.session / "gtk-4.0.css") + "\n")
        self.assertEqual(self.gtk3.read_text(), S.import_line(self.session / "gtk-3.0.css") + "\n")
        self.assertEqual(self.disable(), [])
        self.assertFalse(self.gtk4.exists())
        self.assertFalse(self.gtk3.exists())
        self.assertFalse(any(self.session.iterdir()))

    def test_keeps_user_rules_and_mode(self):
        self.gtk4.parent.mkdir(parents=True)
        original = '@import url("mine.css");\nwindow { color: red; }\n'
        self.gtk4.write_text(original)
        os.chmod(self.gtk4, 0o600)
        self.enable()
        self.assertEqual(self.gtk4.read_text().splitlines()[1:], original.splitlines())
        self.assertEqual(self.gtk4.stat().st_mode & 0o777, 0o600)
        self.disable()
        self.assertEqual(self.gtk4.read_text(), original)
        self.assertEqual(self.gtk4.stat().st_mode & 0o777, 0o600)

    def test_idempotent_and_replaces_old_imports(self):
        self.gtk4.parent.mkdir(parents=True)
        old = '@import url("file:///x/gtk4-chromium.css"); ' + S.OLD_MARKERS[0]
        self.gtk4.write_text("a {}\n" + old + "\n")
        self.enable()
        first = self.gtk4.read_text()
        self.assertEqual(first.splitlines(), [S.import_line(self.session / "gtk-4.0.css"), "a {}"])
        self.enable()
        self.assertEqual(self.gtk4.read_text(), first)

    def test_mozilla_profiles_get_import_and_prefs(self):
        firefox = self.profile(".mozilla/firefox")
        thunderbird = self.profile(".thunderbird", "abs.default", relative=False)
        (firefox / "user.js").write_text('user_pref("a", 1);\n')
        self.assertEqual(self.enable(), [])
        for profile in (firefox, thunderbird):
            chrome = (profile / "chrome" / "userChrome.css").read_text()
            self.assertEqual(chrome, S.import_line(self.session / "mozilla.css") + "\n")
            prefs = (profile / "user.js").read_text()
            for name in S.PREFS:
                self.assertIn(f'user_pref("{name}", true);', prefs)
        self.assertTrue((firefox / "user.js").read_text().startswith('user_pref("a", 1);\n'))
        before = (firefox / "user.js").read_text()
        self.enable()
        self.assertEqual((firefox / "user.js").read_text(), before)
        # Gecko skips the missing session file outside WFDE, so the import stays.
        self.disable()
        self.assertTrue((firefox / "chrome" / "userChrome.css").exists())

    def test_xdg_mozilla_dirs_and_bad_ini(self):
        base = self.config / "mozilla" / "firefox"
        base.mkdir(parents=True)
        (base / "p").mkdir()
        (base / "profiles.ini").write_text("[Profile0]\nPath=p\nIsRelative=1\n[Profile1]\nPath=missing\n")
        bad = self.home / ".thunderbird"
        bad.mkdir()
        (bad / "profiles.ini").write_text("not [ an ini")
        self.assertEqual(S.mozilla_profiles(self.home, self.config), [base / "p"])

    def test_symlinks_left_alone_and_reported(self):
        self.gtk4.parent.mkdir(parents=True)
        target = Path(self.dir.name) / "dotfiles.css"
        target.write_text("x {}\n")
        self.gtk4.symlink_to(target)
        errors = self.enable()
        self.assertEqual(len(errors), 1)
        self.assertIn("symlink", errors[0])
        self.assertEqual(target.read_text(), "x {}\n")
        self.assertTrue(self.gtk3.exists())

    def test_needs_runtime_dir(self):
        env = dict(os.environ)
        try:
            os.environ.pop("XDG_RUNTIME_DIR", None)
            with self.assertRaises(OSError):
                S.session_dir()
        finally:
            os.environ.clear()
            os.environ.update(env)


def selectors(path):
    body = re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)
    for rule in body.split("}"):
        for selector in rule.split("{")[0].split(","):
            if selector.strip():
                yield selector.strip()


class StylesheetTest(unittest.TestCase):
    def test_chromium_rules_only_target_chromium(self):
        # Chromium adds the .chromium class to every GTK node it styles; real
        # GTK widgets never carry it, so every compound selector needs it.
        for selector in selectors(DATA / "chromium.css"):
            for compound in selector.replace(">", " ").split():
                if compound != "image":
                    self.assertIn(".chromium", compound, selector)

    def test_gtk4_rules_skip_chromium(self):
        # Chromium's synthetic frame contexts (window.csd.chromium) belong to
        # chromium.css alone.
        for selector in selectors(DATA / "gtk4-session.css"):
            self.assertTrue(selector.startswith("window"), selector)
            self.assertIn(":not(.chromium)", selector.split()[0], selector)

    def test_gtk3_rules_skip_chromium(self):
        # On GTK 3 (X11, XWayland) Chromium's frame contexts are styled from
        # gtk-3.0.css; its window node must not pick up the GTK 3 app rules.
        for selector in selectors(DATA / "gtk3-session.css"):
            self.assertIn(":not(.chromium)", selector.split()[0], selector)

    def test_chromium_rules_reach_both_gtk_versions(self):
        self.assertIn("chromium.css", S.SESSION_FILES["gtk-4.0.css"])
        self.assertIn("chromium.css", S.SESSION_FILES["gtk-3.0.css"])

    def test_rounded_corners_skip_maximized_and_tiled_windows(self):
        for name in ("gtk3-session.css", "gtk4-session.css"):
            body = re.sub(r"/\*.*?\*/", "", (DATA / name).read_text(), flags=re.S)
            for rule in body.split("}"):
                head, _, decls = rule.partition("{")
                if not re.search(r"radius:\s*[1-9]", decls):
                    continue
                for selector in filter(str.strip, head.split(",")):
                    if " dialog " in selector:
                        continue  # libadwaita dialogs' round close glyph, not a window corner
                    for state in ("maximized", "tiled", "tiled-top", "tiled-left"):
                        self.assertIn(f":not(.{state})", selector, f"{name}: {selector}")

    def test_icons_exist(self):
        for name in ("gtk4-session.css", "chromium.css", "gtk3-session.css", "mozilla-chrome.css"):
            for url in re.findall(r'url\("([^"]+)"\)', (DATA / name).read_text()):
                self.assertTrue((DATA / url).is_file(), url)


if __name__ == "__main__":
    unittest.main()
