"""Native frame/theme/rule contracts through the wfde-helper editor; temporary
profiles only. Palette ownership and title font rules are tested in Rust."""
import ctypes
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from wfde.common.labwc_config import LabwcConfig
from wfde.common import theme, view_rules
from tests.labwc_support import FakeLabwc, helper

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
        self.labwc = FakeLabwc()
        self.addCleanup(self.labwc.close)
        self.env = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_LABWC_CONFIG": str(self.directory),
                                           "WFDE_HELPER": helper(), "LABWC_PID": self.labwc.pid, "WAYLAND_DISPLAY": ""})
        self.env.start()
        self.addCleanup(self.env.stop)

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
        self.assertEqual(self.labwc.hups(), 2)

    def test_app_rules_round_trip_and_keep_settings(self):
        ini = LabwcConfig()
        ini.set_app_rules([
            {"identifier": "foot", "frame": "no-titlebar", "titlebar": "dark", "vrr": "default", "touchpad_scroll": 1.0},
            {"identifier": "*chrome-*", "frame": "outline", "vrr": "never", "touchpad_scroll": 1.0},
            {"identifier": "code", "tearing": "no"},
        ])
        ini.save(reload_compositor=False)
        root = ET.parse(self.path).getroot()
        rules = root.findall("windowRules/windowRule")
        self.assertEqual(rules[1].attrib, {"identifier": "*chrome-*", "outlineFrame": "yes",
                                           "adaptiveSync": "no"})
        self.assertEqual(rules[2].attrib, {"identifier": "foot", "serverDecoration": "no",
                                           "outlineFrame": "yes", "titlebarTheme": "dark"})
        self.assertEqual(rules[3].attrib, {"identifier": "code", "allowTearing": "no"})
        ini = LabwcConfig()
        self.assertEqual([rule["identifier"] for rule in ini.app_rules()], ["*chrome-*", "foot", "code"])
        self.assertEqual(ini.app_rules()[1], {"identifier": "foot", "frame": "no-titlebar",
                                              "titlebar": "dark", "vrr": "default", "tearing": "default",
                                              "touchpad_scroll": 1.0, "outline_radius": None})
        # The outline editor keeps a rule's other settings, also when its frame goes.
        ini.set_outline_rules([("foot", False)])
        self.assertEqual(ini.app_rules(), [
            {"identifier": "*chrome-*", "frame": "default", "titlebar": "default", "vrr": "never",
             "tearing": "default", "touchpad_scroll": 1.0, "outline_radius": None},
            {"identifier": "foot", "frame": "normal", "titlebar": "dark", "vrr": "default",
             "tearing": "default", "touchpad_scroll": 1.0, "outline_radius": None},
            {"identifier": "code", "frame": "default", "titlebar": "default", "vrr": "default",
             "tearing": "no", "touchpad_scroll": 1.0, "outline_radius": None}])
        for bad in ({"identifier": "x", "titlebar": "blue"}, {"identifier": "x", "frame": "none"}):
            with self.assertRaises(ValueError):
                ini.set_app_rules([bad])
        with self.assertRaises(ValueError):
            ini.set_app_rules([{"identifier": "x"}, {"identifier": "X"}])

    def test_outline_radius_round_trip(self):
        ini = LabwcConfig()
        ini.set_app_rules([{"identifier": "foot", "frame": "outline", "outline_radius": 12},
                           {"identifier": "square", "outline_radius": 0},
                           {"identifier": "code", "frame": "outline"}])
        ini.save(reload_compositor=False)
        rules = ET.parse(self.path).getroot().findall("windowRules/windowRule")
        self.assertEqual(rules[1].attrib, {"identifier": "foot", "outlineFrame": "yes", "outlineRadius": "12"})
        self.assertEqual(rules[2].attrib, {"identifier": "square", "outlineRadius": "0"})
        self.assertNotIn("outlineRadius", rules[3].attrib)
        ini = LabwcConfig()
        self.assertEqual([r["outline_radius"] for r in ini.app_rules()], [12, 0, None])
        # Dropping the frames keeps the rules that set a radius.
        ini.set_outline_rules([])
        self.assertEqual([r["identifier"] for r in ini.app_rules()], ["foot", "square"])
        for bad in (33, -1, 1.5, "8", True):
            with self.assertRaises(ValueError):
                ini.set_app_rules([{"identifier": "x", "outline_radius": bad}])

    def test_touchpad_scroll_factor_round_trip(self):
        ini = LabwcConfig()
        ini.set_app_rules([{"identifier": "foot", "touchpad_scroll": 0.5},
                           {"identifier": "code", "frame": "outline"}])
        ini.save(reload_compositor=False)
        rules = ET.parse(self.path).getroot().findall("windowRules/windowRule")
        self.assertEqual(rules[1].attrib, {"identifier": "foot", "touchpadScrollFactor": "0.5"})
        self.assertNotIn("touchpadScrollFactor", rules[2].attrib)
        ini = LabwcConfig()
        self.assertEqual(ini.app_rules()[0]["touchpad_scroll"], 0.5)
        self.assertEqual(ini.app_rules()[1]["touchpad_scroll"], 1.0)
        # Dropping the frames keeps a rule that only changes scrolling.
        ini.set_outline_rules([])
        self.assertEqual([r["identifier"] for r in ini.app_rules()], ["foot"])
        for bad in (0, 11, "fast", True):
            with self.assertRaises(ValueError):
                ini.set_app_rules([{"identifier": "foot", "touchpad_scroll": bad}])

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
        root = ET.parse(self.path).getroot()
        self.assertEqual(root.find("windowSwitcher").get("preview"), "no")
        self.assertIsNotNone(root.find("windowSwitcher/fields/field"))
        self.assertEqual(root.find("windowSwitcher/osd").get("output"), "focused")
        with self.assertRaises(ValueError):
            ini.set("labwc", "switcher_style", "overview")
        ini.remove("labwc", "switcher_style")
        ini.save()
        self.assertIsNone(LabwcConfig().get("labwc", "switcher_style"))
        self.assertIsNotNone(ET.parse(self.path).getroot().find("windowSwitcher/osd"))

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
        self.addCleanup(patch.stopall)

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
