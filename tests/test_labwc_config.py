"""Labwc settings never write the legacy profile or replace native bindings."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from wfde.common.ini import compositor_config, set_options
from tests.labwc_support import FakeLabwc, helper


PROFILE = '''<labwc_config><!-- keep this -->
<keyboard><default/><keybind key="W-i"><action name="Execute" command="wfde-ctl settings"/></keybind></keyboard>
<mouse><default/></mouse><desktops number="4"/>
<windowRules><windowRule identifier="custom*" serverDecoration="no"/></windowRules>
<libinput><device category="My mouse"><pointerSpeed>0.7</pointerSpeed></device></libinput>
</labwc_config>'''


class LabwcConfigTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.rc = self.directory / "rc.xml"
        self.rc.write_text(PROFILE)
        self.legacy = self.directory / "wayfire.ini"
        self.legacy.write_text("[input]\nmouse_cursor_speed = 0.8\n")
        self.labwc = FakeLabwc()
        self.addCleanup(self.labwc.close)
        self.env = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_HELPER": helper(),
            "WFDE_LABWC_CONFIG": str(self.directory), "WFDE_WAYFIRE_CONFIG": str(self.legacy),
            "LABWC_PID": self.labwc.pid, "WAYLAND_DISPLAY": ""})
        self.env.start()
        self.addCleanup(self.env.stop)

    def test_input_translations_and_preserved_bindings(self):
        options = {"input/mouse_cursor_speed": "0.2", "input/touchpad_cursor_speed": "-0.3",
                   "input/mouse_scroll_speed": "1.5", "input/touchpad_scroll_speed": "0.5",
                   "input/left_handed_mode": "true", "input/middle_emulation": "true",
                   "input/mouse_natural_scroll": "false", "input/natural_scroll": "true",
                   "input/disable_touchpad_while_typing": "true",
                   "input/disable_touchpad_while_mouse": "true", "input/tap_to_click": "true",
                   "input/tap_and_drag": "false", "input/drag_lock": "true",
                   "input/click_method": "button-areas", "input/scroll_method": "two-finger",
                   "input/3fg_drag": "3fg-drag-enabled-4fg",
                   "input/mouse_accel_profile": "flat", "input/touchpad_accel_profile": "adaptive",
                   "input/kb_repeat_rate": "35", "input/kb_repeat_delay": "450",
                   "input/kb_numlock_default_state": "true"}
        set_options(options)
        root = ET.parse(self.rc).getroot()
        for category, expected in {
            "non-touch": {"pointerSpeed": "0.2", "scrollFactor": "1.5", "leftHanded": "yes",
                          "middleEmulation": "yes", "naturalScroll": "no", "accelProfile": "flat"},
            "touchpad": {"pointerSpeed": "-0.3", "scrollFactor": "0.5", "naturalScroll": "yes",
                         "disableWhileTyping": "yes", "sendEventsMode": "disabledOnExternalMouse",
                         "tap": "yes", "tapAndDrag": "no", "dragLock": "yes", "clickMethod": "buttonAreas",
                         "scrollMethod": "twofinger", "accelProfile": "adaptive", "threeFingerDrag": "4"},
        }.items():
            device = root.find(f"libinput/device[@category='{category}']")
            self.assertEqual({node.tag: node.text for node in device}, expected)
        self.assertEqual(root.findtext("keyboard/repeatRate"), "35")
        self.assertEqual(root.findtext("keyboard/repeatDelay"), "450")
        self.assertEqual(root.findtext("keyboard/numlock"), "on")
        self.assertIsNotNone(root.find("keyboard/default"))
        self.assertEqual(root.find("keyboard/keybind/action").get("command"), "wfde-ctl settings")
        self.assertIsNotNone(root.find("mouse/default"))
        self.assertEqual(root.find("windowRules/windowRule").get("identifier"), "custom*")
        self.assertEqual(root.findtext("libinput/device[@category='My mouse']/pointerSpeed"), "0.7")
        self.assertIn("keep this", self.rc.read_text())
        for option, expected in options.items():
            self.assertEqual(compositor_config().get(*option.split("/")), expected)
        self.assertEqual(self.labwc.hups(), 1)
        self.assertEqual(self.legacy.read_text(), "[input]\nmouse_cursor_speed = 0.8\n")

    def test_seeded_session_bindings_survive_settings_save(self):
        seed = Path(__file__).resolve().parents[1] / "data/labwc/rc.xml"
        self.rc.write_bytes(seed.read_bytes())
        original = ET.parse(self.rc).getroot()
        bindings = [ET.tostring(node) for node in original.findall("keyboard/keybind")]
        set_options({"input/kb_repeat_delay": 500, "input/xkb_layout": "us",
                     "windeco/shadows": "true", "labwc/border_width": 2})
        current = ET.parse(self.rc).getroot()
        self.assertEqual([ET.tostring(node) for node in current.findall("keyboard/keybind")], bindings)
        self.assertIsNotNone(current.find("mouse/default"))
        self.assertEqual(current.find("desktops").attrib, original.find("desktops").attrib)

    def test_startup_retires_only_obsolete_inspector_preset_binding(self):
        self.rc.write_text(PROFILE.replace("</keyboard>", '''
<keybind key="C-S-i"><action name="PerformanceInspector"/></keybind>
<keybind key="C-S-i"><action name="Execute" command="custom-tool"/></keybind>
<keybind key="C-S-i" onRelease="yes"><action name="PerformanceInspector"/></keybind>
<keybind key="C-S-i"><action name="PerformanceInspector"/><action name="Execute" command="custom-tool"/></keybind>
</keyboard>'''))
        def bindings(root):
            return [(dict(node.attrib), [(child.tag, dict(child.attrib)) for child in node])
                    for node in root.findall("keyboard/keybind[@key='C-S-i']")]
        expected = bindings(ET.parse(self.rc).getroot())[1:]
        env = {**os.environ, "GSETTINGS_BACKEND": "memory"}
        for _ in range(2):
            subprocess.run([helper(), "theme-init-labwc"], env=env, check=True)
            root = ET.parse(self.rc).getroot()
            self.assertEqual(bindings(root), expected)
            self.assertEqual(root.find("keyboard/keybind[@key='W-i']/action").get("command"), "wfde-ctl settings")
            saved = self.rc.read_bytes() if _ == 0 else saved
        self.assertEqual(self.rc.read_bytes(), saved)
        self.assertIn("keep this", self.rc.read_text())
        self.assertEqual(self.labwc.hups(), 0)

    def test_environment_and_theme_preserve_unknown_keys(self):
        (self.directory / "environment").write_text("# custom\nOTHER=value\nXKB_DEFAULT_LAYOUT=us\n")
        (self.directory / "themerc-override").write_text("# custom theme\nmenu.border.width: 7\n")
        set_options({"input/xkb_layout": "de,us", "input/xkb_variant": ",intl",
                     "input/xkb_options": "grp:win_space_toggle", "input/cursor_size": 32,
                     "input/cursor_theme": "Adwaita", "labwc/border_width": 3,
                     "labwc/active_border_color": "#123abc", "labwc/corner_radius": 6,
                     "windeco/shadows": "true"})
        environment = (self.directory / "environment").read_text()
        self.assertIn("OTHER=value", environment)
        self.assertIn("# custom", environment)
        self.assertIn("XKB_DEFAULT_LAYOUT=de,us", environment)
        self.assertIn("XCURSOR_SIZE=32", environment)
        self.assertIn("XCURSOR_THEME=Adwaita", environment)
        self.assertIn("menu.border.width: 7", (self.directory / "themerc-override").read_text())
        ini = compositor_config()
        self.assertEqual(ini.get("labwc", "border_width"), "3")
        self.assertEqual(ini.get("windeco", "shadows"), "true")
        self.assertEqual(ini.get("input", "xkb_variant"), ",intl")

    def test_category_creation_copies_fallback_without_changing_it(self):
        for category_attribute in (' category="default"', ''):
            with self.subTest(category_attribute=category_attribute):
                self.rc.write_text(PROFILE.replace("<libinput>", f'''<libinput><device{category_attribute}>
                    <naturalScroll>yes</naturalScroll><tapAndDrag>no</tapAndDrag>
                    <pointerSpeed>0.1</pointerSpeed><accelProfile>flat</accelProfile>
                    <scrollFactor>1.7</scrollFactor></device>'''))
                ini = compositor_config()
                self.assertEqual(ini.get("input", "natural_scroll"), "true")
                self.assertEqual(ini.get("input", "mouse_cursor_speed"), "0.1")
                self.assertEqual(ini.get("input", "mouse_accel_profile"), "flat")
                fallback = ET.parse(self.rc).getroot().find("libinput/device")
                original = ET.tostring(fallback)
                ini.set("input", "touchpad_cursor_speed", "0.4")
                ini.set("input", "mouse_cursor_speed", "0.6")
                ini.save()
                root = ET.parse(self.rc).getroot()
                self.assertEqual(ET.tostring(root.find("libinput/device")), original)
                for category, speed in (("touchpad", "0.4"), ("non-touch", "0.6")):
                    device = root.find(f"libinput/device[@category='{category}']")
                    self.assertEqual(device.findtext("pointerSpeed"), speed)
                    self.assertEqual(device.findtext("naturalScroll"), "yes")
                    self.assertEqual(device.findtext("tapAndDrag"), "no")
                    self.assertEqual(device.findtext("scrollFactor"), "1.7")
                    self.assertEqual(device.findtext("accelProfile"), "flat")
                self.assertEqual(root.findtext("libinput/device[@category='My mouse']/pointerSpeed"), "0.7")

    def test_removing_fallback_option_materializes_category_not_mutates_default(self):
        self.rc.write_text(PROFILE.replace("<libinput>", '''<libinput><device category="default">
            <accelProfile>flat</accelProfile><naturalScroll>yes</naturalScroll></device>'''))
        ini = compositor_config()
        ini.set("input", "mouse_accel_profile", "default")
        ini.save()
        root = ET.parse(self.rc).getroot()
        self.assertEqual(root.findtext("libinput/device[@category='default']/accelProfile"), "flat")
        self.assertEqual(root.findtext("libinput/device[@category='default']/naturalScroll"), "yes")
        self.assertIsNone(root.find("libinput/device[@category='non-touch']/accelProfile"))
        self.assertEqual(root.findtext("libinput/device[@category='non-touch']/naturalScroll"), "yes")
        self.assertEqual(ini.get("input", "mouse_accel_profile", "default"), "default")

    def test_three_finger_drag_yes_alias(self):
        self.rc.write_text(PROFILE.replace("<libinput>", '''<libinput><device category="touchpad">
            <threeFingerDrag>yes</threeFingerDrag></device>'''))
        self.assertEqual(compositor_config().get("input", "3fg_drag"), "3fg-drag-enabled-3fg")

    def test_startup_palette_cli_reads_existing_gsettings_without_display_or_reload(self):
        env = {**os.environ, "GSETTINGS_BACKEND": "keyfile", "XDG_CONFIG_HOME": str(self.directory),
               "DISPLAY": "", "WAYLAND_DISPLAY": "", "LABWC_PID": "invalid"}
        preset = '''from gi.repository import Gio
s = Gio.Settings.new("org.gnome.desktop.interface")
s.set_string("color-scheme", "prefer-dark")
accent = "red" if "accent-color" in s.props.settings_schema.list_keys() else "blue"
if accent == "red":
    s.set_string("accent-color", accent)
Gio.Settings.sync()
print(accent)
'''
        accent = subprocess.run([sys.executable, "-c", preset], env=env, check=True,
                                capture_output=True, text=True).stdout.strip()
        for existing_override in (None, "# existing theme\nmenu.border.width:7\nwindow.active.title.bg.color:#ffffff\n"):
            with self.subTest(existing_override=existing_override):
                override_path = self.directory / "themerc-override"
                if existing_override is not None:
                    override_path.write_text(existing_override)
                result = subprocess.run([helper(), "theme-init-labwc"], env=env, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                override = override_path.read_text()
                expected_title = "#ffffff" if existing_override is not None else "#202020"
                self.assertIn("window.active.title.bg.color:" + expected_title, override)
                self.assertIn("window.inactive.title.bg.color:#2b2b2b", override)
                self.assertIn("window.active.label.text.color:#ffffff", override)
                self.assertIn("window.inactive.label.text.color:#ffffff66", override)
                self.assertIn("window.active.border.color:#000000a8", override)
                self.assertIn("window.active.border.inner.color:#ffffff26", override)
                self.assertIn("window.active.border.thin.color:#00000073", override)
                self.assertIn("window.active.border.inner.thin.color:#ffffff1a", override)
                self.assertIn("osd.window-switcher.style-thumbnail.item.active.border.color:" +
                              ("#e62d42" if accent == "red" else "#3584e4"), override)
                if existing_override is not None:
                    self.assertIn("menu.border.width:7", override)
                    self.assertIn("# existing theme", override)
                root = ET.parse(self.rc).getroot()
                self.assertEqual(root.findtext("theme/name"), "WFDE-Dark")
                self.assertEqual(root.find("keyboard/keybind/action").get("command"), "wfde-ctl settings")
                self.assertEqual(root.find("windowRules/windowRule").get("identifier"), "custom*")
        self.assertEqual(self.labwc.hups(), 0)

    def test_defaults_remove_override_not_other_profiles(self):
        ini = compositor_config()
        ini.set("input", "mouse_accel_profile", "flat")
        ini.save()
        ini.set("input", "mouse_accel_profile", "default")
        ini.save()
        self.assertIsNone(ET.parse(self.rc).find("libinput/device[@category='non-touch']/accelProfile"))
        self.assertEqual(ini.get("input", "mouse_accel_profile", "default"), "default")

    def test_unsupported_and_invalid_values_do_not_mutate(self):
        ini = compositor_config()
        for section, key, value in [("windeco", "outline_views", "app_id is foo"),
                                    ("overview", "fingers", "3"), ("idle", "dpms_timeout", "10"),
                                    ("output:DP-1", "scale", "2"), ("windeco", "style", "win11")]:
            with self.assertRaises(NotImplementedError):
                ini.set(section, key, value)
        for section, key, value in [("input", "mouse_cursor_speed", "nan"),
                                    ("input", "touchpad_scroll_speed", "-1"),
                                    ("input", "click_method", "bogus"),
                                    ("input", "cursor_theme", "theme\nOTHER=x"),
                                    ("input", "tap_to_click", "bogus"),
                                    ("labwc", "active_border_color", "bogus")]:
            with self.assertRaises(ValueError):
                ini.set(section, key, value)
        ini.save()
        self.assertEqual(self.rc.read_text(), PROFILE)
        self.assertEqual(self.labwc.hups(), 0)

    def test_malformed_or_missing_xml_never_replaced(self):
        self.rc.write_text("<broken")
        with self.assertRaisesRegex(ValueError, "Invalid labwc"):
            compositor_config()
        self.assertEqual(self.rc.read_text(), "<broken")
        self.rc.unlink()
        with self.assertRaisesRegex(FileNotFoundError, "not initialized"):
            compositor_config()

    def test_concurrent_writer_and_symlink_rejected(self):
        ini = compositor_config()
        ini.set("input", "kb_repeat_rate", 30)
        self.rc.write_text(PROFILE + "\n")
        with self.assertRaisesRegex(OSError, "changed"):
            ini.save()
        self.assertEqual(self.rc.read_text(), PROFILE + "\n")
        self.rc.unlink()
        self.rc.symlink_to(self.legacy)
        with self.assertRaisesRegex(ValueError, "symlink"):
            compositor_config()

    def test_atomic_replace_failure_keeps_original_and_cleans_temp(self):
        ini = compositor_config()
        ini.set("input", "kb_repeat_rate", 30)
        self.directory.chmod(0o555)  # no temporary file can be created
        try:
            with self.assertRaisesRegex(OSError, "Could not save"):
                ini.save()
        finally:
            self.directory.chmod(0o755)
        self.assertEqual(self.rc.read_text(), PROFILE)
        self.assertEqual(sorted(p.name for p in self.directory.iterdir()), ["rc.xml", "wayfire.ini"])
        self.assertEqual(self.labwc.hups(), 0)

    def test_missing_pid_is_explicit_saved_not_applied_error(self):
        with patch.dict(os.environ, {"LABWC_PID": ""}):
            with self.assertRaisesRegex(OSError, "saved.*not reconfigured"):
                set_options({"input/kb_repeat_rate": 31})
        self.assertEqual(compositor_config().get("input", "kb_repeat_rate"), "31")
        for pid in ("0", "1", "-1", "bad"):
            with patch.dict(os.environ, {"LABWC_PID": pid}), self.assertRaises(OSError):
                set_options({"input/kb_repeat_rate": 32})
        self.assertEqual(self.labwc.hups(), 0)


if __name__ == "__main__":
    unittest.main()
