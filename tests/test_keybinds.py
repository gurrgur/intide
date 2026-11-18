"""Keyboard shortcut parsing and wayfire.ini editing, using temporary files only."""
from pathlib import Path
import tempfile
import unittest

from wfde.common import keybinds as K
from wfde.common.ini import WayfireIni

ROOT = Path(__file__).resolve().parents[1]


class KeybindsTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = Path(self.dir.name) / "wayfire.ini"

    def store(self, text):
        self.path.write_text(text)
        return K.Store(WayfireIni(str(self.path)))

    def test_defaults_match_template(self):
        ini = WayfireIni(str(ROOT / "data" / "wayfire.ini"))
        for section, key, title, default in [i for _, items in K.SHORTCUTS for i in items] + K.RESERVED:
            self.assertEqual(ini.get(section, key), default, f"{section}/{key} ({title})")

    def test_split_keeps_other_alternatives(self):
        self.assertEqual(K.split("<super> KEY_TAB | wfde:taskview"), ("<super> KEY_TAB", ["wfde:taskview"]))
        self.assertEqual(K.split("none"), (None, []))
        self.assertEqual(K.split("<super> BTN_LEFT"), (None, ["<super> BTN_LEFT"]))
        self.assertEqual(K.split("<super>"), ("<super>", []))
        self.assertEqual(K.join(None, ["wfde:taskview"]), "wfde:taskview")
        self.assertEqual(K.join(None, []), "none")

    def test_normalize_orders_modifiers(self):
        self.assertEqual(K.normalize("<shift>   <super> KEY_S"), "<super> <shift> KEY_S")
        self.assertEqual(K.make({"ctrl", "alt"}, "KEY_T"), "<ctrl> <alt> KEY_T")

    def test_key_names_round_trip(self):
        self.assertEqual(K.key_name(30), "KEY_A")
        self.assertEqual(K.key_code("KEY_SYSRQ"), 99)
        self.assertIsNone(K.key_code("KEY_NOPE"))

    def test_set_binding_preserves_activators(self):
        s = self.store("[overview]\ntoggle = <super> KEY_TAB | wfde:taskview\n")
        s.set_binding("overview", "toggle", "<super> <alt> KEY_TAB")
        self.assertEqual(s.ini.get("overview", "toggle"), "<super> <alt> KEY_TAB | wfde:taskview")
        s.set_binding("overview", "toggle", None)
        self.assertEqual(s.ini.get("overview", "toggle"), "wfde:taskview")

    def test_customs_and_conflicts(self):
        s = self.store("[command]\nbinding_files = <super> KEY_E\ncommand_files = wfde-ctl file-manager\n"
                       "binding_trace = <super> KEY_F9\ncommand_trace = trace start\n")
        self.assertEqual(s.customs(), [("trace", "binding_trace", "trace", "trace start", "<super> KEY_F9")])
        cid = s.new_custom_id()
        self.assertEqual(cid, "custom1")
        s.set_custom(cid, "Editor", "gnome-text-editor", "<super> <shift> KEY_E")
        s.ini.save()
        s = K.Store(WayfireIni(str(self.path)))
        self.assertIn(("custom1", "binding_custom1", "Editor", "gnome-text-editor", "<super> <shift> KEY_E"),
                      s.customs())
        self.assertEqual(s.new_custom_id(), "custom2")
        self.assertEqual(s.conflict("<super> KEY_E", ("command", "binding_custom1"))[2], "Files")
        self.assertIsNone(s.conflict("<super> KEY_E", ("command", "binding_files")))
        self.assertEqual(s.conflict("<shift> <super> KEY_E", ("", ""))[2], "Editor")
        s.remove_custom("custom1", "binding_custom1")
        self.assertNotIn("name_custom1", s.ini.items("command"))
        self.assertEqual(len(s.customs()), 1)

    def test_reserved_media_keys_are_not_custom(self):
        s = self.store("[command]\nbinding_mute = KEY_MUTE\ncommand_mute = wfde-ctl volume-mute\n")
        self.assertEqual(s.customs(), [])
        self.assertEqual(s.conflict("KEY_MUTE", ("", ""))[:2], ("command", "binding_mute"))


if __name__ == "__main__":
    unittest.main()
