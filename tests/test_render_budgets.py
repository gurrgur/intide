"""Apply distributable Wayfire patches and exercise their actual scheduler helper.

Run: python -m unittest discover -s tests -p test_render_budgets.py
Requires C++17, wayland-server development files, patch, and the upstream tarball
(downloaded by makepkg into packaging/arch-wayfire).
"""

import hashlib
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
PATCH = "0003-schedule-client-and-compositor-render-budgets.patch"


class RenderBudgetTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        archive = ROOT / "packaging/arch-wayfire/wayfire-0.11.0.tar.xz"
        if not archive.exists():
            raise unittest.SkipTest("Download Wayfire 0.11.0 tarball with makepkg first")
        for tool in ("c++", "pkg-config", "patch", "tar"):
            if not shutil.which(tool):
                raise unittest.SkipTest(f"Missing {tool}")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.source = Path(cls.temp.name) / "wayfire-0.11.0"
        subprocess.run(["tar", "-xf", str(archive), "-C", cls.temp.name], check=True)
        for patch in sorted((ROOT / "packaging/patches/wayfire").glob("*.patch")):
            subprocess.run(["patch", "--batch", "-p1", "-i", str(patch)],
                           cwd=cls.source, check=True, capture_output=True)

    def test_deadlines_and_timer_lifecycle(self):
        flags = subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "wayland-server"], text=True)
        binary = Path(self.temp.name) / "render-budget-test"
        subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(self.source / "src/output"),
                        str(ROOT / "tests/render_budget_fixture.cpp"), "-o", str(binary),
                        *shlex.split(flags)], check=True)
        subprocess.run([str(binary)], check=True, timeout=10)

    def test_opt_in_defaults_and_single_scheduler(self):
        metadata = ET.parse(self.source / "metadata/core.xml")
        for name in ("compositor_render_budget", "client_render_budget"):
            option = metadata.find(f".//option[@name='{name}']")
            self.assertEqual(option.get("type"), "double")
            self.assertEqual(option.findtext("default"), "-1")
            self.assertEqual(option.findtext("min"), "-1")
            self.assertEqual(option.findtext("max"), "1000")
        source = (self.source / "src/output/render-manager.cpp").read_text()
        self.assertIsNone(metadata.find(".//option[@name='max_render_time']"))
        self.assertNotIn("max_render_time", source)
        self.assertNotIn("repaint_delay_manager_t", source)
        self.assertIn('dynamic_repaint_delay{"workarounds/dynamic_repaint_delay"}', source)
        self.assertIn("delay_manager->effective_budget", source)
        self.assertIn("schedule_budget_frame();", source)

    def test_arch_patch_matches_shared_patch_and_checksum(self):
        pkgbuild = (ROOT / "packaging/arch-wayfire/PKGBUILD").read_text()
        for patch in (PATCH, "0005-accept-near-future-presentation-estimates.patch",
                      "0006-support-fractional-render-budgets.patch",
                      "0007-adapt-compositor-render-budget.patch"):
            shared = (ROOT / "packaging/patches/wayfire" / patch).read_bytes()
            self.assertEqual(shared, (ROOT / "packaging/arch-wayfire" / patch).read_bytes())
            self.assertIn(patch, pkgbuild)
            self.assertIn(hashlib.blake2b(shared).hexdigest(), pkgbuild)


if __name__ == "__main__":
    unittest.main()
