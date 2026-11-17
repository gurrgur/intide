"""Rollback packages must build against stock wlroots, without cached VulkanFX."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ArchRendererRollbackTest(unittest.TestCase):
    def build(self, package, requirements="wlroots-0.20"):
        with tempfile.TemporaryDirectory() as directory:
            record = Path(directory) / "flags"
            script = '''
source "$1"
arch-meson() { printf '%s\\n' "$@" > "$RECORD"; }
meson() { :; }
pkg-config() { printf '%s\\n' "$REQUIREMENTS"; }
error() { printf '%s\\n' "$*" >&2; }
build
'''
            result = subprocess.run(["bash", "-c", script, "test", str(ROOT / package)],
                                    env={**os.environ, "RECORD": str(record), "REQUIREMENTS": requirements,
                                         "startdir": str(ROOT / "packaging/arch")},
                                    capture_output=True, text=True)
            return result, record.read_text().splitlines() if record.exists() else []

    def test_compositor_disables_vulkanfx_and_clears_cached_options(self):
        result, flags = self.build("packaging/arch-wayfire/PKGBUILD")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("-Dvulkan_effects=false", flags)
        self.assertIn("-Duse_system_wlroots=enabled", flags)
        self.assertIn("--wipe", flags)

    def test_wfde_rejects_vulkanfx_headers(self):
        result, flags = self.build("packaging/arch/PKGBUILD", "wlroots-vkfx-0.20")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("non-VulkanFX", result.stderr)
        self.assertEqual(flags, [])

    def test_wfde_accepts_stock_wayfire_and_clears_cached_dependencies(self):
        result, flags = self.build("packaging/arch/PKGBUILD")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--wipe", flags)

    def test_session_does_not_force_a_renderer(self):
        self.assertNotIn("export WLR_RENDERER=", (ROOT / "bin/wfde-session").read_text())


if __name__ == "__main__":
    unittest.main()
