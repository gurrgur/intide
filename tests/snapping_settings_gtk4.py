"""Snapping GTK4 bindings; run under disposable Broadway, as bundled_plugin_settings_gtk4.py."""
from pathlib import Path
import unittest
import xml.etree.ElementTree as ET

import bundled_plugin_settings_gtk4 as bundled
from wfde.common.ini import WayfireIni


class SnappingSettingsTest(bundled.BundledPluginSettingsTest):
    def test_snap_switches_match_metadata_and_write_only_snapping(self):
        self.build()
        root = Path(__file__).resolve().parents[1]
        metadata = ET.parse(root / "plugin/metadata/snapping.xml")
        for option in ("enable_snap",):
            row, binding, _ = self.controls[f"snapping/{option}"]
            self.assertTrue(binding.default)
            self.assertTrue(row.get_active())
            self.assertEqual(metadata.findtext(f".//option[@name='{option}']/default"), "true")
            row.set_active(False)
            self.assertFalse(binding.get())
            self.assertIsNone(WayfireIni().get("move", option))
            self.assertTrue(self.path.read_text().startswith(self.original))
        self.assertFalse(any(key.startswith("move/") for key in self.controls))
        # Dragging a snapped window off always restores it, as in Windows and GNOME.
        self.assertNotIn("snapping/enable_snap_off", self.controls)


if __name__ == "__main__":
    unittest.main()
