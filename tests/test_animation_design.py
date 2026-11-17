"""Keep the Wayfire defaults aligned with the labwc window-motion design."""
import unittest
from pathlib import Path
import xml.etree.ElementTree as ET


class AnimationDesignTests(unittest.TestCase):
    def test_window_motion_defaults(self):
        root = ET.parse(Path(__file__).resolve().parents[1] / "plugin/metadata/kinetic.xml")
        defaults = {o.attrib["name"]: o.findtext("default") for o in root.findall(".//option")}
        expected = dict(open_duration="250", open_curve="window-open", open_fade_duration="250",
                        open_fade_curve="out-circ", open_scale="1.0", open_offset="20",
                        close_duration="120", close_curve="window-close", close_fade_duration="120",
                        close_fade_curve="window-close", close_scale="1.0", close_offset="6")
        for key, value in expected.items():
            self.assertEqual(defaults[key], value, key)


if __name__ == "__main__":
    unittest.main()
