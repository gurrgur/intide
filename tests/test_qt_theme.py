"""kdeglobals merging for Qt/KDE light/dark mode, using temporary files only."""
from pathlib import Path
import os
import tempfile
import unittest
from unittest.mock import patch

from intide.common import qt_theme as Q

ROOT = Path(__file__).resolve().parents[1]
SCHEMES = ROOT / "data" / "color-schemes"


class FakeBus:
    def __init__(self):
        self.signals = []

    def emit_signal(self, dest, obj, iface, name, args):
        self.signals.append((obj, iface, name, args.unpack()))


def groups(text):
    return [g for g, _ in Q.parse(text) if g]


class QtThemeTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        self.kdeglobals = self.root / "kdeglobals"
        patcher = patch.object(Q, "scheme_dirs", return_value=[str(SCHEMES)])
        patcher.start()
        self.addCleanup(patcher.stop)
        patcher = patch.object(Q.GLib, "get_user_data_dir", return_value=str(self.root / "data"))
        patcher.start()
        self.addCleanup(patcher.stop)

    def tearDown(self):
        self.dir.cleanup()

    def test_bundled_schemes_are_complete(self):
        found = Q.schemes()
        self.assertEqual(found[Q.DEFAULT_LIGHT][0], "Intide Light")
        self.assertEqual(found[Q.DEFAULT_DARK][0], "Intide Dark")
        sets = {"Button", "View", "Window", "Selection", "Tooltip", "Complementary", "Header"}
        for sid in (Q.DEFAULT_LIGHT, Q.DEFAULT_DARK):
            text = (SCHEMES / f"{sid}.colors").read_text()
            for name in sets:
                entries = dict(Q._entries(Q.parse(text), f"Colors:{name}"))
                self.assertIn("BackgroundNormal", entries, (sid, name))
                self.assertIn("ForegroundNormal", entries, (sid, name))

    def test_user_scheme_overrides_system(self):
        user = self.root / "user"
        user.mkdir()
        (user / "IntideDark.colors").write_text("[General]\nName=Mine\n[Colors:View]\nBackgroundNormal=0,0,0\n")
        found = Q.schemes([str(user), str(SCHEMES)])
        self.assertEqual(found["IntideDark"], ("Mine", str(user / "IntideDark.colors")))

    def test_platform_theme_detection(self):
        plugins = self.root / "plugins" / "platformthemes"
        plugins.mkdir(parents=True)
        with patch.dict(os.environ, {"QT_PLUGIN_PATH": ""}):
            self.assertFalse(Q.platform_theme_available([str(self.root / "plugins")]))
            (plugins / "libintide-platformtheme.so").write_bytes(b"")
            self.assertTrue(Q.platform_theme_available([str(self.root / "plugins")]))

    def test_platform_theme_status(self):
        plugins = self.root / "plugins" / "platformthemes"
        plugins.mkdir(parents=True)
        # QT_QPA_PLATFORMTHEME too: a intide session running the tests sets it.
        with patch.dict(os.environ, {"QT_PLUGIN_PATH": "", "QT_QPA_PLATFORMTHEME": ""}), \
                patch.object(Q, "_PLUGIN_DIRS", (str(self.root / "plugins"),)):
            self.assertEqual(Q.platform_theme_status(), ("missing", ""))
            (plugins / "libintide-platformtheme.so").write_bytes(b"")
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": ""}):
                self.assertEqual(Q.platform_theme_status(), ("relogin", ""))
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": "intide"}):
                self.assertEqual(Q.platform_theme_status(), ("ok", ""))
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": "qt6ct"}):
                self.assertEqual(Q.platform_theme_status(), ("other", "qt6ct"))

    def test_session_selects_own_platform_theme(self):
        # The session points Qt at intide's plugin, not at plasma-integration's.
        launcher = (ROOT / "bin" / "intide-session").read_text()
        self.assertIn('"$helper" qt-has-platformtheme', launcher)
        self.assertIn("export QT_QPA_PLATFORMTHEME=intide", launcher)
        self.assertNotIn("QT_QPA_PLATFORMTHEME=kde", launcher)


if __name__ == "__main__":
    unittest.main()
