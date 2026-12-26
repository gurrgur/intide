"""The Intide Win11 Union style's variables.

Union keeps the first definition of a variable and drops rules that use one
defined later, both without a warning. So overrides of Breeze's variables have
to come before Breeze and be self-contained, and Intide's own after it.
"""
from pathlib import Path
import re
import unittest

CSS = Path(__file__).resolve().parents[1] / "data/union/styles/intide-win11/contents/css"
BREEZE = "../../../breeze/contents/css/style.css"


def read(name):
    return re.sub(r"/\*.*?\*/", "", (CSS / name).read_text(), flags=re.S)


def definitions(text):
    return re.findall(r"(--[\w-]+)\s*:\s*([^;]*);", text)


class UnionStyleTests(unittest.TestCase):
    def setUp(self):
        self.imports = re.findall(r'@import "([^"]+)"', read("style.css"))
        self.assertIn(BREEZE, self.imports)
        at = self.imports.index(BREEZE)
        self.before, self.after = self.imports[:at], self.imports[at + 1:]

    def test_all_files_are_imported(self):
        local = {path.name for path in CSS.glob("*.css")} - {"style.css"}
        self.assertEqual(local, set(self.before + self.after))

    def test_overrides_are_self_contained(self):
        for name in self.before:
            self.assertNotIn("var(", read(name), name)

    def test_only_overrides_redefine_breeze_variables(self):
        for name in self.after:
            for variable, _ in definitions(read(name)):
                self.assertTrue(variable.startswith("--intide-"), f"{variable} in {name} has no effect")

    def test_intide_variables_are_defined_once_and_before_use(self):
        defined = set()
        for name in self.after:
            for match in re.finditer(r"(--intide-[\w-]+)(\s*:)?", read(name)):
                variable, definition = match.groups()
                if definition:
                    self.assertNotIn(variable, defined, f"{variable} redefined in {name}")
                    defined.add(variable)
                else:
                    self.assertIn(variable, defined, f"{variable} used too early in {name}")


if __name__ == "__main__":
    unittest.main()
