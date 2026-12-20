"""Config compatibility checks using temporary files, never session settings."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from intide.common import config


class ConfigTest(unittest.TestCase):
    def test_removed_taskbar_search_is_optional_and_legacy_values_survive(self):
        self.assertNotIn("search", config.DEFAULTS["taskbar"])
        for mode in (None, "box", "icon", "hidden"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "shell.json"
                taskbar = {"alignment": "center"}
                if mode is not None:
                    taskbar["search"] = mode
                path.write_text(json.dumps({"taskbar": taskbar}))
                with patch.object(config, "CONFIG_DIR", directory):
                    cfg = config.Config()
                try:
                    self.assertEqual(cfg["taskbar.alignment"], "center")
                    self.assertTrue(cfg["taskbar.task_view"])
                    cfg.set("taskbar.seconds", True)
                    cfg._load()
                    self.assertTrue(cfg["taskbar.seconds"])
                    self.assertEqual(cfg.lookup("taskbar.search"), mode)
                    self.assertEqual(cfg["taskbar.alignment"], "center")
                finally:
                    cfg._monitor.cancel()


if __name__ == "__main__":
    unittest.main()
