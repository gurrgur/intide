"""Run existing display persistence/rollback checks on an automatically migrated profile."""
from pathlib import Path
import unittest

from display_settings_checks import DisplayTest as BaseDisplayTest
from wfde.common.managed_config import migrate
from wfde.settings.widgets import IniKey


class ManagedDisplayTest(BaseDisplayTest):
    def setUp(self):
        super().setUp()
        self.path.write_text(self.original + "[core]\nplugins = custom move\n[move]\nenable_snap = false\n")
        migrate(self.path, Path(__file__).resolve().parent.parent / "data/wayfire.ini")
        self.original = self.path.read_text()

    def test_ini_key_rejects_policy_and_preserves_live_preferences(self):
        for option in ("core/plugins", "workarounds/auto_reload_config"):
            with self.assertRaisesRegex(ValueError, "WFDE owns"):
                IniKey(option).set("custom")
        self.assertEqual(self.path.read_text(), self.original)
        IniKey("input/xkb_layout").set("de")
        self.assertEqual(IniKey("input/xkb_layout").get(), "de")


# Only collect the managed variant, not the imported base class.
def load_tests(loader, tests, pattern):
    return loader.loadTestsFromTestCase(ManagedDisplayTest)


if __name__ == "__main__":
    unittest.main()
