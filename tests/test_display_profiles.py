"""Profile persistence never replaces other topologies or malformed files."""
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from wfde.common.display_profiles import save, topology


class DisplayProfilesTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.path = Path(temporary.name) / "wayfire.ini.outputs.json"
        env = patch.dict(os.environ, WFDE_WAYFIRE_CONFIG=str(self.path)[:-13])
        env.start()
        self.addCleanup(env.stop)

    def test_replace_only_matching_topology(self):
        single = [{"name": "eDP-1", "x": 0}]
        docked = [{"name": "eDP-1", "x": 1920}, {"name": "DP-1", "x": 0}]
        save(single)
        save(docked)
        replacement = [{"name": "DP-1", "x": 2000}, {"name": "eDP-1", "x": 0}]
        save(replacement)
        self.assertEqual(json.loads(self.path.read_text()), [single, replacement])

    def test_unreadable_or_invalid_existing_data_not_overwritten(self):
        for text in ("broken", "{}", "[[]]", '[ [{"name": "eDP-1"}, {"name": "eDP-1"}] ]'):
            self.path.write_text(text)
            with self.assertRaises((ValueError, KeyError, TypeError)):
                save([{"name": "eDP-1"}])
            self.assertEqual(self.path.read_text(), text)

    def test_failed_atomic_replace_preserves_file(self):
        self.path.write_text("[]")
        with patch("wfde.common.display_profiles.os.replace", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                save([{"name": "eDP-1"}])
        self.assertEqual(self.path.read_text(), "[]")
        self.assertFalse(list(self.path.parent.glob(".outputs-*")))

    def test_invalid_names_and_nonfinite_values(self):
        for outputs in ([], [{"name": ""}], [{"name": "a"}, {"name": "a"}]):
            with self.assertRaises(ValueError):
                topology(outputs)
        with self.assertRaises(ValueError):
            save([{"name": "eDP-1", "scale": float("nan")}])
        self.assertFalse(self.path.exists())


if __name__ == "__main__":
    unittest.main()
