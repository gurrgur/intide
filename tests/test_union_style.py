"""The Intide Win11 Union style.

Union reports few mistakes in a stylesheet: it keeps the first definition of a
variable, drops rules that use one defined later, and swaps the two values of
the `padding: vertical horizontal` shorthand, all without a warning.
"""
from pathlib import Path
import re
import unittest

DATA = Path(__file__).resolve().parents[1] / "data/union"
CSS = DATA / "styles/intide-win11/contents/css"
ICONS = DATA / "icons/hicolor/scalable/actions"


def read(name):
    return re.sub(r"/\*.*?\*/", "", (CSS / name).read_text(), flags=re.S)


class UnionStyleTests(unittest.TestCase):
    def setUp(self):
        self.imports = re.findall(r'@import "([^"]+)"', read("style.css"))
        self.sheets = {name: read(name) for name in self.imports}

    def test_imports_exactly_its_own_files(self):
        local = {path.name for path in CSS.glob("*.css")} - {"style.css"}
        self.assertEqual(sorted(self.imports), sorted(local))

    def test_variables_are_defined_once_and_before_use(self):
        defined = set()
        for name, text in self.sheets.items():
            for match in re.finditer(r"(--[\w-]+)(\s*:)?", text):
                variable, definition = match.groups()
                if definition:
                    self.assertNotIn(variable, defined, f"{variable} redefined in {name}")
                    defined.add(variable)
                else:
                    self.assertIn(variable, defined, f"{variable} used too early in {name}")

    def test_no_two_value_box_shorthands(self):
        for name, text in self.sheets.items():
            for match in re.finditer(r"\b(?:padding|inset|margin)\s*:\s*([^;}]+)", text):
                values = re.findall(r"\w+\([^)]*\)|\S+", match.group(1))
                self.assertNotEqual(len(values), 2, f"{match.group(0)!r} in {name}")

    def test_referenced_images_and_icons_exist(self):
        for name, text in self.sheets.items():
            for image in re.findall(r'url\("([^"]+)"\)', text):
                self.assertTrue((CSS / image).is_file(), f"{image} in {name}")
            for icon in re.findall(r"\bintide-[\w-]+-symbolic\b", text):
                self.assertTrue((ICONS / f"{icon}.svg").is_file(), f"{icon} in {name}")


if __name__ == "__main__":
    unittest.main()
