"""Keyboard shortcuts as labwc keybinds, edited through intide-helper in temporary profiles."""
from pathlib import Path
import tempfile
import unittest

from intide.common import keybinds as K
from intide.common.labwc_config import LabwcConfig
from tests.labwc_support import ROOT, helper


PROFILE = '''<labwc_config><keyboard>
<keybind key="W-e"><action name="Execute" command="intide-ctl file-manager"/></keybind>
<keybind key="W-s"><action name="Execute" command="intide-ctl search"/></keybind>
<keybind key="XF86AudioMute"><action name="Execute" command="intide-ctl volume-mute"/></keybind>
<keybind key="S-W-x"><action name="Execute" command="mine"/></keybind>
</keyboard></labwc_config>'''


class KeybindsTest(unittest.TestCase):
    def setUp(self):
        helper()
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.rc = self.directory / "rc.xml"
        self.rc.write_text(PROFILE)

    def config(self, overview=False):
        return LabwcConfig(self.directory, overview_available=overview)

    def test_titles_match_editor(self):
        self.rc.write_text((ROOT / "data" / "labwc" / "rc.xml").read_text())
        shortcuts = self.config(overview=True).shortcuts()
        self.assertEqual(set(K.TITLES), set(shortcuts))
        # The shipped profile binds each shortcut to its defaults.
        for sid, shortcut in shortcuts.items():
            if sid != "task_view":  # Installed after overview negotiation.
                self.assertEqual(shortcut["keys"], shortcut["default"], sid)
                self.assertTrue(shortcut["is_default"], sid)
        self.assertEqual(shortcuts["start_menu"]["default"], ["Super_L", "Super_R"])
        self.assertNotIn("task_view", self.config().shortcuts())

    def test_key_syntax(self):
        self.assertEqual(K.make({"S", "W"}, "s"), "W-S-s")
        self.assertEqual(K.parse("C-A-Delete"), (["C", "A"], "Delete"))
        self.assertEqual(K.parse("W--"), (["W"], "-"))
        self.assertEqual(K.parse("w-W"), (["W"], "w"))
        self.assertEqual(K.parse("Mod5-x"), (["Mod5"], "x"))

    def test_recorded_keys(self):
        self.assertEqual(K.recorded("s", {"S", "W"}), "W-S-s")
        self.assertEqual(K.recorded("Delete", {"A", "C"}), "C-A-Delete")
        self.assertEqual(K.recorded("minus", {"W"}), "W-minus")
        # Keys that type need a modifier; others need none.
        self.assertIsNone(K.recorded("e", set()))
        self.assertIsNone(K.recorded("Fn", set()))
        for key in ("Print", "F5", "XF86AudioMute"):
            self.assertEqual(K.recorded(key, set()), key)

    def test_rebind_and_conflicts(self):
        c = self.config()
        self.assertEqual(c.shortcuts()["file_manager"], {"keys": ["W-e"], "default": ["W-e"], "is_default": True})
        found = c.conflicts(["W-e", "W-e", "S-W-x", "Mod4-S-x", "XF86AudioMute", "W-q"], shortcut="search")
        self.assertEqual(found[0]["shortcut"], "file_manager")
        self.assertEqual(found[2], {"key": "S-W-x", "shortcut": None, "custom": None, "labwc_default": False,
                                    "action": "mine"})
        self.assertEqual(found[3]["key"], "S-W-x")  # Keys compare as labwc reads them.
        self.assertEqual(found[4]["action"], "intide-ctl volume-mute")
        self.assertIsNone(found[5])
        self.assertEqual(c.conflicts(["W-e"], shortcut="file_manager"), [None])
        c.set_shortcut("file_manager", ["W-f"])
        c.set_shortcut("search", [])
        self.assertEqual(c.shortcuts()["file_manager"]["keys"], ["W-f"])
        c.save(reload_compositor=False)
        c = self.config()
        self.assertEqual(c.shortcuts()["file_manager"], {"keys": ["W-f"], "default": ["W-e"], "is_default": False})
        self.assertEqual(c.shortcuts()["search"]["keys"], [])
        text = self.rc.read_text()
        self.assertIn('key="S-W-x"', text)
        self.assertIn('key="XF86AudioMute"', text)
        with self.assertRaises(ValueError):
            c.set_shortcut("search", ["W-s s"])
        with self.assertRaises(ValueError):
            c.set_shortcut("bogus", ["W-s"])
        with self.assertRaises(NotImplementedError):
            c.set_shortcut("task_view", ["W-Tab"])
        with self.assertRaises(ValueError):
            c.conflicts(["W-S"])
        self.assertFalse(c.dirty)

    def test_unsupported_shortcut_keys_are_not_replaceable(self):
        self.rc.write_text('<labwc_config><keyboard><keybind key="W-Tab"><action name="ToggleOverview"/>'
                           '</keybind></keyboard></labwc_config>')
        self.assertEqual(self.config(overview=True).conflicts(["W-Tab"])[0]["shortcut"], "task_view")
        c = self.config()
        self.assertNotIn("task_view", c.shortcuts())
        self.assertEqual(c.conflicts(["W-Tab"]), [{"key": "W-Tab", "shortcut": None, "custom": None,
                                                    "labwc_default": False, "action": "ToggleOverview"}])
        with self.assertRaises(ValueError):
            c.conflicts(["W-Tab"], shortcut="bogus")

    def test_labwc_default_keybinds(self):
        self.rc.write_text("<labwc_config><keyboard><default/></keyboard></labwc_config>")
        c = self.config()
        self.assertEqual(c.shortcuts()["close"]["keys"], ["A-F4"])
        self.assertEqual(c.shortcuts()["snap_left"], {"keys": ["W-Left"], "default": ["W-Left"], "is_default": True})
        clash = c.conflicts(["W-Return"], shortcut="terminal")[0]
        self.assertEqual((clash["labwc_default"], clash["action"]), (True, "lab-sensible-terminal"))
        c.unbind_default("W-Return")
        c.set_shortcut("terminal", ["W-Return"])
        c.set_shortcut("close", [])
        c.save(reload_compositor=False)
        c = self.config()
        self.assertEqual(c.shortcuts()["terminal"]["keys"], ["W-Return"])
        self.assertEqual(c.shortcuts()["close"]["keys"], [])
        self.assertEqual(c.conflicts(["A-F4"]), [None])
        with self.assertRaises(ValueError):
            c.unbind_default("A-F4")

    def test_custom_shortcuts(self):
        c = self.config()
        c.set_custom_shortcuts([{"name": "Editor", "command": "gedit", "key": "W-S-e"},
                                {"name": "Unbound", "command": "true"}])
        c.save(reload_compositor=False)
        c = self.config()
        self.assertEqual(c.custom_shortcuts(), [{"name": "Editor", "command": "gedit", "key": "W-S-e"},
                                                {"name": "Unbound", "command": "true", "key": None}])
        self.assertEqual(c.conflicts(["S-W-e"])[0]["custom"], 0)
        self.assertEqual(c.conflicts(["W-S-e"], custom=0), [None])
        with self.assertRaises(ValueError):
            c.set_custom_shortcuts([{"name": "a--b", "command": "x"}])
        with self.assertRaises(ValueError):
            c.set_custom_shortcuts([{"name": "x", "command": "y" * 5000}])
        c.set_custom_shortcuts(c.custom_shortcuts()[1:])
        c.save(reload_compositor=False)
        self.assertEqual(self.config().custom_shortcuts(), [{"name": "Unbound", "command": "true", "key": None}])
        self.assertNotIn("W-S-e", self.rc.read_text())
        self.assertIn('key="S-W-x"', self.rc.read_text())


if __name__ == "__main__":
    unittest.main()
