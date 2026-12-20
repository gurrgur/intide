"""Backport preparation checks; optional verified orig enables offline success test."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "packaging/ubuntu/prepare-swayidle.sh"
NAME = "swayidle_1.9.1.orig.tar.xz"


class SwayidlePackagingTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name)
        self.build = self.base / "build"
        self.cache = self.base / "cache"
        self.cache.mkdir()

    def prepare(self):
        return subprocess.run(["bash", str(SCRIPT), str(ROOT), str(self.build), str(self.cache)],
                              capture_output=True, text=True)

    def test_rejects_bad_checksum_before_extracting(self):
        (self.cache / NAME).write_bytes(b"not the pinned archive")
        result = self.prepare()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAILED", result.stdout)
        self.assertFalse((self.build / "swayidle-1.9.1").exists())
        self.assertFalse((self.build / NAME).exists())
        self.assertFalse(list(self.build.glob(".prepare-swayidle.*")))

    def test_existing_tree_is_not_overwritten(self):
        tree = self.build / "swayidle-1.9.1"
        tree.mkdir(parents=True)
        marker = tree / "keep"
        marker.write_text("user data")
        result = self.prepare()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("source tree already exists", result.stderr)
        self.assertEqual(marker.read_text(), "user data")

    def test_logind_is_required_and_runtime_libraries_are_resolved(self):
        debian = ROOT / "packaging/ubuntu/swayidle/debian"
        self.assertIn("libsystemd-dev", (debian / "control").read_text())
        self.assertIn("wayland-protocols (>= 1.40)", (debian / "control").read_text())
        self.assertIn("${shlibs:Depends}", (debian / "control").read_text())
        self.assertIn("-Dlogind=enabled -Dlogind-provider=systemd", (debian / "rules").read_text())
        self.assertTrue((debian / "changelog").read_text().startswith(
            "swayidle (1.9.1-0intide1~26.04.1) resolute;"))

    @unittest.skipUnless(os.environ.get("INTIDE_SWAYIDLE_ORIG"), "set INTIDE_SWAYIDLE_ORIG for offline orig checks")
    def test_prepares_pristine_orig_and_rejects_conflicting_orig(self):
        shutil.copyfile(os.environ["INTIDE_SWAYIDLE_ORIG"], self.cache / NAME)
        result = self.prepare()
        self.assertEqual(result.returncode, 0, result.stderr)
        tree = self.build / "swayidle-1.9.1"
        self.assertTrue((tree / "main.c").is_file())
        self.assertEqual((self.build / NAME).read_bytes(), (self.cache / NAME).read_bytes())
        self.assertEqual((tree / "debian/control").read_bytes(),
                         (ROOT / "packaging/ubuntu/swayidle/debian/control").read_bytes())
        shutil.rmtree(tree)
        (self.build / NAME).write_bytes(b"different orig must not be replaced")
        result = self.prepare()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("existing orig differs", result.stderr)
        self.assertEqual((self.build / NAME).read_bytes(), b"different orig must not be replaced")
        self.assertFalse(tree.exists())


if __name__ == "__main__":
    unittest.main()
