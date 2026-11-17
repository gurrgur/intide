"""Exercise Arch build flags/ABI guard without building or installing packages."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ArchVulkanFXTest(unittest.TestCase):
    def build(self, package, requirements="wlroots-vkfx-0.20"):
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

    def test_compositor_builds_bundled_vulkanfx_by_default(self):
        result, flags = self.build("packaging/arch-wayfire/PKGBUILD")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("-Dvulkan_effects=true", flags)
        self.assertIn("-Duse_system_wlroots=disabled", flags)
        self.assertIn("-Dwf-touch:tests=disabled", flags)
        metadata = subprocess.check_output([
            "bash", "-c", 'source "$1"; printf "%s\\n" "${source[@]}" "${depends[@]}"',
            "test", str(ROOT / "packaging/arch-wayfire/PKGBUILD")], text=True)
        self.assertIn("wlroots-vkfx-4c89d4b687826641b37e65441ad1cdd1eca40551.tar.gz", metadata)
        self.assertIn("vulkan-driver\n", metadata)
        self.assertNotIn("wlroots0.20\n", metadata)

    def test_wfde_rejects_plain_wayfire_before_build(self):
        result, flags = self.build("packaging/arch/PKGBUILD", "wlroots-0.20")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("VulkanFX-enabled", result.stderr)
        self.assertEqual(flags, [])

    def test_wfde_accepts_vulkanfx_wayfire(self):
        result, flags = self.build("packaging/arch/PKGBUILD")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("build", flags)
        self.assertIn("--wipe", flags)


if __name__ == "__main__":
    unittest.main()
