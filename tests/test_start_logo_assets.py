"""Taskbar SVGs stay reproducible and retain the supplied matte geometry."""
import importlib.util
from pathlib import Path
import unittest
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("wayfire_icons", ROOT / "design/generate_wayfire.py")
icons = importlib.util.module_from_spec(spec)
spec.loader.exec_module(icons)
NS = {"svg": "http://www.w3.org/2000/svg"}


class StartLogoAssetsTest(unittest.TestCase):
    def test_generated_assets(self):
        for mode in ("dark", "light"):
            with self.subTest(mode=mode):
                path = icons.DEST / f"wfde-logo-{mode}.svg"
                self.assertEqual(path.read_text(), icons.make(mode))
                root = ET.fromstring(path.read_text())
                self.assertEqual(root.get("viewBox"), icons.VIEWBOX)
                self.assertEqual(len(root.findall(".//svg:linearGradient", NS)), 3)
                self.assertEqual(len(root.findall(".//svg:stop", NS)), 9)
                parts = root.findall("svg:g", NS)
                self.assertEqual(len(parts), 3)
                self.assertEqual(parts[2].get("transform"), icons.T)
                for part, geometry in zip(parts, (icons.L, icons.R, icons.C)):
                    surface = part.find("svg:path", NS)
                    self.assertEqual(surface.get("d"), geometry)
                    self.assertEqual(surface.get("fill-opacity"), "1")
                self.assertNotIn("symbolic", path.name)

    def test_palette_adjustments(self):
        for mode, original, direction in (("dark", icons.GLACIER, -1),
                                           ("light", icons.ELECTRIC, 1)):
            palette = icons.VARIANTS[mode][2]
            for key in ("l", "r", "c"):
                for before, after in zip(original[key], palette[key]):
                    for channel in (1, 3, 5):
                        self.assertGreater(direction * (int(after[channel:channel + 2], 16)
                                                       - int(before[channel:channel + 2], 16)), 0)


if __name__ == "__main__":
    unittest.main()
