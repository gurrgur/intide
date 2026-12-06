"""kdeglobals merging for Qt/KDE light/dark mode, using temporary files only."""
from pathlib import Path
import os
import tempfile
import unittest
from unittest.mock import patch

from wfde.common import qt_theme as Q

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
        self.assertEqual(found[Q.DEFAULT_LIGHT][0], "WFDE Light")
        self.assertEqual(found[Q.DEFAULT_DARK][0], "WFDE Dark")
        sets = {"Button", "View", "Window", "Selection", "Tooltip", "Complementary", "Header"}
        for sid in (Q.DEFAULT_LIGHT, Q.DEFAULT_DARK):
            text = (SCHEMES / f"{sid}.colors").read_text()
            for name in sets:
                entries = dict(Q._entries(Q.parse(text), f"Colors:{name}"))
                self.assertIn("BackgroundNormal", entries, (sid, name))
                self.assertIn("ForegroundNormal", entries, (sid, name))

    def test_merge_replaces_colors_and_keeps_other_settings(self):
        old = ("[Colors:View]\nBackgroundNormal=1,2,3\n\n[Colors:Button][Inactive]\nBackgroundNormal=1,1,1\n\n"
               "[General]\nfont=Noto Sans,10\nColorScheme=Old\n\n[KFileDialog Settings]\nShow hidden=true\n\n"
               "[WM]\nactiveBackground=0,0,0\n")
        new = Q.merge(old, "WFDEDark", (SCHEMES / "WFDEDark.colors").read_text())
        self.assertNotIn("Colors:Button][Inactive", groups(new))
        self.assertNotIn("BackgroundNormal=1,2,3", new)
        self.assertIn("font=Noto Sans,10", new)
        self.assertIn("Show hidden=true", new)
        self.assertEqual(dict(Q._entries(Q.parse(new), "General"))["ColorScheme"], "WFDEDark")
        self.assertEqual(dict(Q._entries(Q.parse(new), "Colors:Window"))["BackgroundNormal"], "34,34,38")
        self.assertIn("Colors:Header][Inactive", groups(new))
        self.assertEqual(groups(new).count("WM"), 1)
        # Name/shadeSortColumn of the scheme's [General] are not copied.
        self.assertNotIn("Name=WFDE Dark", new)
        # Stable: merging again changes nothing.
        self.assertEqual(Q.merge(new, "WFDEDark", (SCHEMES / "WFDEDark.colors").read_text()), new)

    def test_accent_recolors_selection_and_focus(self):
        new = Q.merge("", "WFDELight", (SCHEMES / "WFDELight.colors").read_text(), accent_hex="#e62d42")
        parsed = Q.parse(new)
        sel = dict(Q._entries(parsed, "Colors:Selection"))
        self.assertEqual(sel["BackgroundNormal"], "230,45,66")
        self.assertEqual(sel["BackgroundAlternate"], "196,38,56")
        self.assertEqual(dict(Q._entries(parsed, "Colors:View"))["DecorationFocus"], "230,45,66")
        self.assertEqual(dict(Q._entries(parsed, "Colors:Window"))["BackgroundNormal"], "250,250,251")

    def test_apply_writes_once_and_notifies(self):
        self.kdeglobals.write_text("[General]\nfont=x\n")
        os.chmod(self.kdeglobals, 0o600)
        bus = FakeBus()
        self.assertTrue(Q.apply(True, icon_theme="Papirus-Dark", path=str(self.kdeglobals), bus=bus))
        self.assertEqual(self.kdeglobals.stat().st_mode & 0o777, 0o600)
        names = [(obj, name) for obj, _, name, _ in bus.signals]
        self.assertIn(("/KGlobalSettings", "notifyChange"), names)
        self.assertIn(("/kdeglobals", "ConfigChanged"), names)
        self.assertIn(("/KIconLoader", "iconChanged"), names)
        notify = next(s for s in bus.signals if s[2] == "notifyChange")
        self.assertEqual(notify[3], (Q.PALETTE_CHANGED, 0))

        bus.signals.clear()
        self.assertFalse(Q.apply(True, icon_theme="Papirus-Dark", path=str(self.kdeglobals), bus=bus))
        self.assertEqual(bus.signals, [])

        # Back to light: palette signal, but no icon signal for an unchanged theme.
        self.assertTrue(Q.apply(False, icon_theme="Papirus-Dark", path=str(self.kdeglobals), bus=bus))
        self.assertEqual([name for _, _, name, _ in bus.signals], ["ConfigChanged", "notifyChange"])
        self.assertIn("ColorScheme=WFDELight", self.kdeglobals.read_text())
        # No scheme choice for KColorSchemeManager: it would pin KDE apps to it.
        self.assertNotIn("[UiSettings]", self.kdeglobals.read_text())
        self.assertFalse((self.root / "data" / "color-schemes").exists())
        # KConfigWatcher subscribers listen per group: every recolored group
        # must be listed, not just [General].
        config = next(s for s in bus.signals if s[2] == "ConfigChanged")
        self.assertIn(b"BackgroundNormal", [bytes(k) for k in config[3][0]["Colors:Window"]])
        self.assertIn(b"BackgroundNormal", [bytes(k) for k in config[3][0]["Colors:View"]])

    def test_qt_font_strings(self):
        self.assertEqual(Q.qt_font("Noto Sans 10"), "Noto Sans,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1")
        self.assertEqual(Q.qt_font("Inter Semi-Bold Italic 11"), "Inter,11,-1,5,600,1,0,0,0,0,0,0,0,0,0,1")
        self.assertEqual(Q.qt_font("Cantarell, Sans 11", 0.8), "Cantarell,9,-1,5,400,0,0,0,0,0,0,0,0,0,0,1")
        self.assertEqual(Q.qt_font("Monospace 10").split(",")[8], "1")
        self.assertIsNone(Q.qt_font(""))
        fonts = Q.kde_fonts("Noto Sans 10", "")
        self.assertEqual(set(fonts), {"font", "menuFont", "toolBarFont", "smallestReadableFont"})

    def test_apply_writes_fonts_and_notifies_font_change(self):
        self.kdeglobals.write_text("[General]\nfont=x\nfoo=bar\n")
        bus = FakeBus()
        fonts = Q.kde_fonts("Inter 10", "JetBrains Mono 10")
        self.assertTrue(Q.apply(True, path=str(self.kdeglobals), bus=bus, fonts=fonts))
        general = dict(Q._entries(Q.parse(self.kdeglobals.read_text()), "General"))
        self.assertEqual(general["font"], "Inter,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1")
        self.assertTrue(general["fixed"].startswith("JetBrains Mono,10,"))
        self.assertEqual(general["foo"], "bar")
        kinds = [s[3][0] for s in bus.signals if s[2] == "notifyChange"]
        self.assertEqual(kinds, [Q.PALETTE_CHANGED, Q.FONT_CHANGED])

        # Colors change, fonts don't: no font signal.
        bus.signals.clear()
        self.assertTrue(Q.apply(False, path=str(self.kdeglobals), bus=bus, fonts=fonts))
        kinds = [s[3][0] for s in bus.signals if s[2] == "notifyChange"]
        self.assertEqual(kinds, [Q.PALETTE_CHANGED])

    def test_apply_removes_kde_scheme_choice_of_earlier_versions(self):
        # Earlier versions pinned KDE apps to a generated scheme, which
        # KColorSchemeManager never switches away from.
        self.kdeglobals.write_text("[General]\nColorScheme=WFDELight\n\n"
                                   "[UiSettings]\nColorScheme=WFDELight\n")
        schemes = self.root / "data" / "color-schemes"
        schemes.mkdir(parents=True)
        generated = schemes / "WFDELight.colors"
        generated.write_text(f"[General]\nName=WFDE Light\n{Q._GENERATED_MARK}=true\n"
                             "[Colors:View]\nBackgroundNormal=1,2,3\n")
        mine = schemes / "Mine.colors"
        mine.write_text("[General]\nName=Mine\n")
        with patch.object(Q, "scheme_dirs", return_value=[str(schemes), str(SCHEMES)]):
            self.assertTrue(Q.apply(False, path=str(self.kdeglobals), bus=FakeBus()))
        text = self.kdeglobals.read_text()
        self.assertNotIn("[UiSettings]", text)
        self.assertFalse(generated.exists())
        self.assertEqual(mine.read_text(), "[General]\nName=Mine\n")
        # The bundled scheme is used, not the stale generated copy.
        self.assertNotEqual(dict(Q._entries(Q.parse(text), "Colors:View"))["BackgroundNormal"], "1,2,3")

    def test_merge_keeps_other_ui_settings(self):
        text = Q.merge("[General]\nColorScheme=WFDEDark\n\n[UiSettings]\nColorScheme=Mine\n",
                       "WFDELight", "[Colors:View]\nBackgroundNormal=1,1,1\n")
        self.assertEqual(dict(Q._entries(Q.parse(text), "UiSettings")), {"ColorScheme": "Mine"})
        text = Q.merge("[General]\nColorScheme=WFDEDark\n\n[UiSettings]\nColorScheme=WFDEDark\nOther=1\n",
                       "WFDELight", "[Colors:View]\nBackgroundNormal=1,1,1\n")
        self.assertEqual(dict(Q._entries(Q.parse(text), "UiSettings")), {"Other": "1"})

    def test_missing_scheme_falls_back_to_bundled(self):
        self.assertEqual(Q.desired(True, "BreezeLight", "Gone")[0], "WFDEDark")
        self.assertEqual(Q.desired(False, "WFDELight", "WFDEDark")[0], "WFDELight")

    def test_invalid_scheme_ids_fall_back_to_bundled(self):
        self.assertEqual(Q.desired(True, "WFDELight", ["WFDEDark"])[0], Q.DEFAULT_DARK)
        self.assertEqual(Q.desired(False, {}, "WFDEDark")[0], Q.DEFAULT_LIGHT)

    def test_user_scheme_overrides_system(self):
        user = self.root / "user"
        user.mkdir()
        (user / "WFDEDark.colors").write_text("[General]\nName=Mine\n[Colors:View]\nBackgroundNormal=0,0,0\n")
        found = Q.schemes([str(user), str(SCHEMES)])
        self.assertEqual(found["WFDEDark"], ("Mine", str(user / "WFDEDark.colors")))

    def test_decoration_colors_follow_windeco_style(self):
        def ini(**opts):
            class Ini:
                def get(self, section, key):
                    return opts.get(key) if section == "windeco" else None
            return Ini()
        white, f3, d20, d2b, black = (255,) * 3, (243,) * 3, (32,) * 3, (43,) * 3, (0,) * 3
        self.assertEqual(Q.decoration_colors(False, ini(style="win11")), (white, f3))
        self.assertEqual(Q.decoration_colors(True, ini(style="win11")), (d20, d2b))
        self.assertEqual(Q.decoration_colors(True, ini(style="win10")), (black, d2b))
        self.assertEqual(Q.decoration_colors(False, ini()), (white, white))  # windeco default: win10
        self.assertEqual(Q.decoration_colors(False, ini(style="win11", theme="dark")), (d20, d2b))
        self.assertEqual(Q.decoration_colors(True, ini(style="win11", theme="light")), (white, f3))
        self.assertEqual(Q.decoration_colors(False, ini(style="win11", accent_titlebar="true",
                                                        accent_color="#0078D7FF"))[0], (0, 120, 215))
        self.assertEqual(Q.decoration_colors(False, ini(style="win11", active_titlebar_color="0.5 0 1 1",
                                                        inactive_titlebar_color="#112233"))
                         , ((128, 0, 255), (17, 34, 51)))
        self.assertEqual(Q.decoration_colors(False, ini(style="win11", active_titlebar_color="bogus"))[0], white)

    def test_header_matches_decoration(self):
        text = (SCHEMES / "WFDELight.colors").read_text()
        new = Q.merge("", "WFDELight", text, decoration=((255, 255, 255), (243, 243, 243)))
        parsed = Q.parse(new)
        header = dict(Q._entries(parsed, "Colors:Header"))
        self.assertEqual(header["BackgroundNormal"], "255,255,255")
        self.assertEqual(header["ForegroundNormal"], "50,50,55")  # scheme text stays readable
        self.assertEqual(dict(Q._entries(parsed, "Colors:Header][Inactive"))["BackgroundNormal"], "243,243,243")
        wm = dict(Q._entries(parsed, "WM"))
        self.assertEqual((wm["activeBackground"], wm["inactiveBackground"]), ("255,255,255", "243,243,243"))
        # Window/View colors are untouched.
        self.assertEqual(dict(Q._entries(parsed, "Colors:Window"))["BackgroundNormal"], "250,250,251")

        # A dark accent title bar on the light scheme flips header text to white.
        new = Q.merge("", "WFDELight", text, decoration=((0, 120, 215), (243, 243, 243)))
        header = dict(Q._entries(Q.parse(new), "Colors:Header"))
        self.assertEqual(header["ForegroundNormal"], "255,255,255")
        self.assertEqual(dict(Q._entries(Q.parse(new), "WM"))["activeForeground"], "255,255,255")

    def test_platform_theme_detection(self):
        plugins = self.root / "plugins" / "platformthemes"
        plugins.mkdir(parents=True)
        with patch.dict(os.environ, {"QT_PLUGIN_PATH": ""}):
            self.assertFalse(Q.platform_theme_available([str(self.root / "plugins")]))
            (plugins / "libwfde-platformtheme.so").write_bytes(b"")
            self.assertTrue(Q.platform_theme_available([str(self.root / "plugins")]))

    def test_platform_theme_status(self):
        plugins = self.root / "plugins" / "platformthemes"
        plugins.mkdir(parents=True)
        # QT_QPA_PLATFORMTHEME too: a wfde session running the tests sets it.
        with patch.dict(os.environ, {"QT_PLUGIN_PATH": "", "QT_QPA_PLATFORMTHEME": ""}), \
                patch.object(Q, "_PLUGIN_DIRS", (str(self.root / "plugins"),)):
            self.assertEqual(Q.platform_theme_status(), ("missing", ""))
            (plugins / "libwfde-platformtheme.so").write_bytes(b"")
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": ""}):
                self.assertEqual(Q.platform_theme_status(), ("relogin", ""))
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": "wfde"}):
                self.assertEqual(Q.platform_theme_status(), ("ok", ""))
            with patch.dict(os.environ, {"QT_QPA_PLATFORMTHEME": "qt6ct"}):
                self.assertEqual(Q.platform_theme_status(), ("other", "qt6ct"))

    def test_session_selects_own_platform_theme(self):
        # The session points Qt at wfde's plugin, not at plasma-integration's.
        launcher = (ROOT / "bin" / "wfde-session").read_text()
        self.assertIn("python3 -m wfde.common.qt_theme --has-platformtheme", launcher)
        self.assertIn("export QT_QPA_PLATFORMTHEME=wfde", launcher)
        self.assertNotIn("QT_QPA_PLATFORMTHEME=kde", launcher)


if __name__ == "__main__":
    unittest.main()
