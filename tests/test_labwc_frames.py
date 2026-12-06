"""Native frame/theme/rule contracts; temporary profiles only."""
import ctypes
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from wfde.common.labwc_config import LabwcConfig, DEFAULT_OUTLINE_PATTERNS
from wfde.common import theme, view_rules

ROOT = Path(__file__).resolve().parents[1]


class FrameConfigTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        self.path = self.directory / "rc.xml"
        self.path.write_text('<labwc_config><!-- user comment --><keyboard><keybind key="W-x">'
                            '<action name="Execute" command="user-command"/></keybind></keyboard>'
                            '<mouse><default/></mouse><windowRules><windowRule identifier="custom*" '
                            'serverDecoration="no"/></windowRules></labwc_config>')
        self.env = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_LABWC_CONFIG": str(self.directory)})
        self.env.start()
        self.addCleanup(self.env.stop)
        self.reload = patch("wfde.common.labwc_config.reconfigure").start()
        self.addCleanup(patch.stopall)

    def test_initial_defaults_and_user_data_survive(self):
        ini = LabwcConfig()
        ini.initialize_preferences()
        ini.save(reload_compositor=False)
        root = ET.parse(self.path).getroot()
        self.assertEqual(root.findtext("theme/name"), "WFDE")
        self.assertEqual(root.findtext("theme/dropShadows"), "yes")
        self.assertEqual(root.findtext("theme/font[@place='ActiveWindow']/size"), "9")
        self.assertEqual(root.findtext("theme/font[@place='OnScreenDisplay']/size"), "10")
        self.assertEqual(root.find("windowSwitcher/osd").get("style"), "thumbnail")
        self.assertEqual(root.find("keyboard/keybind/action").get("command"), "user-command")
        self.assertIsNotNone(root.find("mouse/default"))
        self.assertEqual(root.find("windowRules/windowRule").get("serverDecoration"), "no")
        self.assertIn("user comment", self.path.read_text())
        # Broad patterns precede exact app IDs, which win in labwc.
        self.assertEqual(ini.outline_rules(), [(value, True) for value in
                         sorted(DEFAULT_OUTLINE_PATTERNS, key=lambda value: "*" not in value)])
        ini.set_outline_rules([])
        ini.save(reload_compositor=False)
        ini.initialize_preferences()
        self.assertEqual(ini.outline_rules(), [])  # Never resurrect removed defaults.
        self.reload.assert_not_called()

    def test_existing_switcher_font_theme_and_external_outlines_preserved(self):
        self.path.write_text('<labwc_config><theme><name>Custom</name><dropShadows>no</dropShadows>'
            '<font><name>My Font</name><size>14</size></font></theme>'
            '<windowSwitcher preview="yes"><osd style="classic" output="all"/></windowSwitcher>'
            '<windowRules><windowRule identifier="custom*" outlineFrame="yes"/></windowRules></labwc_config>')
        with patch.object(theme, "accent", return_value="red"):
            theme._sync_labwc(True, reload_compositor=False)
        ini = LabwcConfig()
        self.assertEqual(ini.get("labwc", "theme_name"), "Custom")
        self.assertEqual(ini.get("windeco", "shadows"), "false")
        self.assertEqual(ini.root.findtext("theme/font/name"), "My Font")
        self.assertEqual(ini.root.find("windowSwitcher").get("preview"), "yes")
        self.assertEqual(ini.get("labwc", "switcher_style"), "classic")
        self.assertEqual(ini.root.find("windowRules/windowRule").attrib,
                         {"identifier": "custom*", "outlineFrame": "yes"})
        self.assertEqual(ini.outline_rules(), [])
        self.assertFalse((self.directory / "themerc-override").exists())

    def test_native_outline_toggles_opt_out_last_and_leave_custom_rule(self):
        ini = LabwcConfig()
        exact = view_rules.labwc_exact('org.Example[1]?*\\app&"')
        ini.set_outline_rules([(exact, False), ("org.Example*", True)])
        ini.save()
        root = ET.parse(self.path).getroot()
        rules = root.findall("windowRules/windowRule")
        self.assertEqual(rules[0].attrib, {"identifier": "custom*", "serverDecoration": "no"})
        self.assertEqual(rules[1].attrib, {"identifier": "org.Example*", "outlineFrame": "yes"})
        self.assertEqual(rules[2].attrib, {"identifier": exact, "outlineFrame": "no"})
        self.assertNotIn("serverDecoration", rules[1].attrib)
        self.assertEqual(LabwcConfig().outline_rules(), [("org.Example*", True), (exact, False)])
        ini.set_outline_rules([])
        ini.save()
        self.assertEqual(len(ET.parse(self.path).findall("windowRules/windowRule")), 1)
        self.assertEqual(self.reload.call_count, 2)

    def test_app_rules_round_trip_and_keep_settings(self):
        ini = LabwcConfig()
        ini.set_app_rules([
            {"identifier": "foot", "frame": "no-titlebar", "titlebar": "dark", "vrr": "default"},
            {"identifier": "*chrome-*", "frame": "outline", "vrr": "never"},
            {"identifier": "code"},
        ])
        ini.save(reload_compositor=False)
        root = ET.parse(self.path).getroot()
        rules = root.findall("windowRules/windowRule")
        self.assertEqual(rules[1].attrib, {"identifier": "*chrome-*", "outlineFrame": "yes",
                                           "adaptiveSync": "no"})
        self.assertEqual(rules[2].attrib, {"identifier": "foot", "serverDecoration": "no",
                                           "outlineFrame": "yes", "titlebarTheme": "dark"})
        self.assertEqual(rules[3].attrib, {"identifier": "code"})
        ini = LabwcConfig()
        self.assertEqual([rule["identifier"] for rule in ini.app_rules()], ["*chrome-*", "foot", "code"])
        self.assertEqual(ini.app_rules()[1], {"identifier": "foot", "frame": "no-titlebar",
                                              "titlebar": "dark", "vrr": "default"})
        # The outline editor keeps a rule's other settings.
        ini.set_outline_rules([("foot", False)])
        self.assertEqual(ini.app_rules(), [
            {"identifier": "foot", "frame": "normal", "titlebar": "dark", "vrr": "default"},
            {"identifier": "code", "frame": "default", "titlebar": "default", "vrr": "default"}])
        for bad in ({"identifier": "x", "titlebar": "blue"}, {"identifier": "x", "frame": "none"}):
            with self.assertRaises(ValueError):
                ini.set_app_rules([bad])
        with self.assertRaises(ValueError):
            ini.set_app_rules([{"identifier": "x"}, {"identifier": "X"}])

    def test_malformed_managed_block_and_invalid_patterns_fail_closed(self):
        ini = LabwcConfig()
        for pattern in ("", "bad\napp", "app[abc", "app\\"):
            with self.assertRaises(ValueError):
                ini.set_outline_rules([(pattern, True)])
        ini.set_outline_rules([("app", True)])
        ini.save(reload_compositor=False)
        text = self.path.read_text().replace('outlineFrame="yes"', 'outlineFrame="yes" title="custom"')
        self.path.write_text(text)
        with self.assertRaisesRegex(ValueError, "Custom content"):
            LabwcConfig().set_outline_rules([])
        self.assertEqual(self.path.read_text(), text)
        for content in ('<!--wfde:outline:start-->',
                        '<!--wfde:outline:start--><!--wfde:outline:start--><!--wfde:outline:end-->'):
            self.path.write_text('<labwc_config><windowRules>' + content + '</windowRules></labwc_config>')
            with self.assertRaises(ValueError):
                LabwcConfig().set_outline_rules([])

    def test_exact_patterns_match_literals_with_native_fnmatch_engine(self):
        fnmatch = ctypes.CDLL(None).fnmatch
        fnmatch.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
        for identifier in ('app*wild', 'app?wild', 'app[abc]', 'app\\name', 'app<&"', '.app/a'):
            pattern = view_rules.labwc_exact(identifier).encode()
            self.assertEqual(fnmatch(pattern, identifier.encode(), 16), 0)  # glibc FNM_CASEFOLD
            self.assertEqual(fnmatch(pattern, identifier.upper().encode(), 16), 0)
            self.assertNotEqual(fnmatch(pattern, (identifier + 'other').encode(), 16), 0)
        self.assertEqual(fnmatch(b'org.*', b'ORG.Example', 16), 0)

    def test_switcher_attribute_editor_preserves_preview_and_fields(self):
        self.path.write_text('<labwc_config><windowSwitcher preview="no"><osd output="focused"/>'
            '<fields><field content="title" width="100%"/></fields></windowSwitcher></labwc_config>')
        ini = LabwcConfig()
        ini.set("labwc", "switcher_style", "classic")
        ini.save()
        self.assertEqual(ini.get("labwc", "switcher_style"), "classic")
        self.assertEqual(ini.root.find("windowSwitcher").get("preview"), "no")
        self.assertIsNotNone(ini.root.find("windowSwitcher/fields/field"))
        self.assertEqual(ini.root.find("windowSwitcher/osd").get("output"), "focused")
        with self.assertRaises(ValueError):
            ini.set("labwc", "switcher_style", "overview")
        ini.remove("labwc", "switcher_style")
        self.assertIsNotNone(ini.root.find("windowSwitcher/osd"))

    def test_switching_to_custom_theme_removes_only_owned_palette(self):
        override = self.directory / 'themerc-override'
        user_lines = '# user override\nmenu.border.width:7\nwindow.active.title.bg.color:#abcdef\n'
        override.write_text(user_lines)
        with patch.object(theme, 'accent', return_value='red'):
            theme._sync_labwc(True, reload_compositor=False)
        self.assertEqual(LabwcConfig().get('labwc', 'active_title_color'), '#abcdef')
        self.assertIn('# wfde:palette ', override.read_text())
        ini = LabwcConfig()
        ini.set('labwc', 'theme_name', 'Custom')
        ini.save(reload_compositor=False)
        # A user-edited owned entry and an unmarked duplicate must both survive cleanup.
        text = override.read_text().replace('\nosd.bg.color:#2b2b2b\n', '\nosd.bg.color:#123456\n')
        text += 'window.inactive.border.color: #112233\n'
        override.write_text(text)
        theme._sync_labwc(False)
        expected = user_lines + 'osd.bg.color:#123456\nwindow.inactive.border.color: #112233\n'
        self.assertEqual(override.read_text(), expected)
        self.assertEqual(LabwcConfig().get('labwc', 'theme_name'), 'Custom')
        self.reload.assert_called_once()
        # Repeated synchronization must neither delete user values nor reconfigure again.
        theme._sync_labwc(True)
        self.assertEqual(override.read_text(), expected)
        self.reload.assert_called_once()

    def test_unmarked_legacy_palette_is_not_claimed_or_deleted(self):
        override = self.directory / 'themerc-override'
        ini = LabwcConfig()
        for key, value in theme.labwc_palette(True, 'red').items():
            ini.set('labwc', key, value)  # Earlier port wrote these without ownership metadata.
        ini.save(reload_compositor=False)
        legacy = override.read_text()
        with patch.object(theme, 'accent', return_value='purple'):
            theme._sync_labwc(False, reload_compositor=False)
        self.assertEqual(override.read_text(), legacy)
        ini = LabwcConfig()
        ini.set('labwc', 'theme_name', 'Custom')
        ini.save(reload_compositor=False)
        theme._sync_labwc(False, reload_compositor=False)
        self.assertEqual(override.read_text(), legacy)
        self.assertEqual(LabwcConfig().get('labwc', 'theme_name'), 'Custom')

    def test_explicit_same_value_override_relinquishes_generated_ownership(self):
        with patch.object(theme, 'accent', return_value='red'):
            theme._sync_labwc(True, reload_compositor=False)
        ini = LabwcConfig()
        key = 'classic_selection_background_color'  # Last generated entry: same-value adjacency matters.
        value = ini.get('labwc', key)
        ini.set('labwc', key, value)
        ini.set('labwc', 'theme_name', 'Custom')
        ini.save(reload_compositor=False)
        theme._sync_labwc(False, reload_compositor=False)
        self.assertEqual((self.directory / 'themerc-override').read_text(),
                         'osd.window-switcher.style-classic.item.active.bg.color:' + value + '\n')

    def test_editing_generated_value_turns_it_into_user_override(self):
        override = self.directory / 'themerc-override'
        with patch.object(theme, 'accent', return_value='red'):
            theme._sync_labwc(True, reload_compositor=False)
        text = override.read_text().replace('\nwindow.active.title.bg.color:#202020\n',
                                            '\nwindow.active.title.bg.color:#123456\n')
        override.write_text(text)
        with patch.object(theme, 'accent', return_value='purple'):
            theme._sync_labwc(False, reload_compositor=False)
        ini = LabwcConfig()
        self.assertEqual(ini.get('labwc', 'active_title_color'), '#123456')
        self.assertEqual(ini.get('labwc', 'inactive_title_color'), '#f3f3f3')
        self.assertEqual(ini.get('labwc', 'switcher_selection_color'), theme.ACCENT_HEX['purple'])
        self.assertNotIn('# wfde:palette window.active.title.bg.color:', override.read_text())
        self.assertEqual(override.read_text().count('window.active.title.bg.color:'), 1)

    def test_palette_modes_and_light_dark_asset_selection(self):
        for dark, name, background, inactive, border, foreground in (
                (False, 'WFDE', '#ffffff', '#f3f3f3', '#2626265c', '#000000'),
                (True, 'WFDE-Dark', '#202020', '#2b2b2b', '#5a5a5ac0', '#ffffff')):
            with self.subTest(dark=dark), patch.object(theme, "accent", return_value="purple"):
                theme._sync_labwc(dark, reload_compositor=False)
                ini = LabwcConfig()
                self.assertEqual(ini.get('labwc', 'theme_name'), name)
                self.assertEqual(ini.get('labwc', 'active_title_color'), background)
                self.assertEqual(ini.get('labwc', 'inactive_title_color'), inactive)
                self.assertEqual(ini.get('labwc', 'active_border_color'), border)
                self.assertEqual(ini.get('labwc', 'inactive_text_color'), foreground + '66')
                self.assertEqual(ini.get('labwc', 'switcher_selection_color'), theme.ACCENT_HEX['purple'])
        self.reload.assert_not_called()


class ThemeAssetTest(unittest.TestCase):
    def test_metrics_and_glyph_only_asset_contract(self):
        for name in ('WFDE', 'WFDE-Dark'):
            directory = ROOT / 'data/labwc/themes' / name / 'labwc'
            values = dict(line.split(':', 1) for line in (directory / 'themerc').read_text().splitlines()
                          if line and not line.startswith('#'))
            values = {key: value.strip() for key, value in values.items()}
            for key, expected in {'window.titlebar.height': '30', 'window.titlebar.height.maximized': '23',
                    'window.button.width': '46', 'window.button.icon.size': '10',
                    'window.button.close.hover.bg.color': '#c42b1c',
                    'window.button.close.pressed.bg.color': '#c42b1ce6',
                    'window.active.shadow.size': '50', 'window.inactive.shadow.size': '28'}.items():
                self.assertEqual(values[key], expected)
            for button in ('iconify', 'max', 'max_toggled', 'close'):
                for state in ('active', 'inactive'):
                    for hover in ('', '_hover'):
                        svg = ET.parse(directory / f'{button}{hover}-{state}.svg').getroot()
                        self.assertEqual(svg.get('viewBox'), '0 0 10 10')
                        self.assertEqual(svg.get('width'), '10')
                        self.assertEqual(svg.get('height'), '10')
                        if button == 'close' and hover:
                            self.assertEqual(next(iter(svg)).get('fill'), '#ffffff')
                            self.assertEqual(len(svg), 1)  # No full-button red background.
                        if state == 'inactive' and not hover:
                            self.assertEqual(next(iter(svg)).get('opacity'), '0.4')
            self.assertEqual(len(list(directory.glob('*.svg'))), 16)


class TitleFontTest(unittest.TestCase):
    """Title bars follow the interface font unless a custom font is chosen."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        self.path = self.directory / "rc.xml"
        self.path.write_text('<labwc_config><theme><font name="sans" size="9"/>'
                             '</theme></labwc_config>')
        patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc",
                                "WFDE_LABWC_CONFIG": str(self.directory)}).start()
        patch("wfde.common.labwc_config.reconfigure").start()
        self.addCleanup(patch.stopall)

    def fonts(self):
        return [(f.get("place"), f.findtext("name"), f.findtext("size"), f.findtext("weight"),
                 f.findtext("slant")) for f in ET.parse(self.path).getroot().findall("theme/font")]

    def test_title_font_follows_generic_font_and_is_idempotent(self):
        ini = LabwcConfig()
        ini.set_title_font("Roboto", 9.5, "semibold", "italic")
        ini.save(reload_compositor=False)
        self.assertEqual(self.fonts(), [
            (None, None, None, None, None),  # the generic attribute font stays first
            ("ActiveWindow", "Roboto", "9.5", "semibold", "italic"),
            ("InactiveWindow", "Roboto", "9.5", "semibold", "italic")])
        ini = LabwcConfig()
        ini.set_title_font("Roboto", 9.5, "semibold", "italic")
        self.assertEqual(ini.dirty, set())

    def test_title_font_rejects_invalid_values(self):
        ini = LabwcConfig()
        for args in (("", 9), ("A", 0), ("A", 9, "fat"), ("A", 9, "normal", "upright")):
            with self.subTest(args=args), self.assertRaises(ValueError):
                ini.set_title_font(*args)

    def test_font_fields_from_pango_strings(self):
        self.assertEqual(theme.font_fields("Roboto 9"), ("Roboto", 9.0, "normal", "normal"))
        self.assertEqual(theme.font_fields("Segoe UI Semi-Bold Italic 10.5"),
                         ("Segoe UI", 10.5, "semibold", "italic"))
        self.assertEqual(theme.font_fields("Inter Heavy Oblique 12"),
                         ("Inter", 12.0, "heavy", "oblique"))

    def test_title_font_follows_interface_unless_custom(self):
        cfg = {"appearance.title_font_follow": True, "appearance.title_font": "Inter Bold 11"}
        fake = type("Cfg", (), {"lookup": lambda self, k, d=None: cfg.get(k, d)})()
        settings = type("S", (), {"get_string": lambda self, k: "Roboto 9"})()
        with patch("wfde.common.config.Config.get", return_value=fake), \
                patch.object(theme, "_settings", return_value=settings):
            self.assertEqual(theme.title_font(), "Roboto 9")
            cfg["appearance.title_font_follow"] = False
            self.assertEqual(theme.title_font(), "Inter Bold 11")
            cfg["appearance.title_font"] = ""
            self.assertEqual(theme.title_font(), "Roboto 9")


if __name__ == '__main__':
    unittest.main()
