"""Thumbnail cache, using temporary files only."""
from pathlib import Path
import os
import tempfile
import unittest
from unittest.mock import patch

from gi.repository import GdkPixbuf

from intide.common import thumbnails as T


class ThumbnailTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = Path(self.dir.name)
        patcher = patch.object(T, "cache_dir", lambda size: str(self.root / "cache" / size))
        patcher.start()
        self.addCleanup(patcher.stop)
        self.image = self.root / "wall.png"
        GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, 1200, 600).savev(str(self.image), "png", [], [])

    def test_scales_and_caches(self):
        pb = T.thumbnail(str(self.image), "large")
        self.assertEqual((pb.get_width(), pb.get_height()), (256, 128))
        cached = Path(T.cache_path(str(self.image), "large"))
        self.assertTrue(cached.exists())
        self.assertEqual(cached.stat().st_mode & 0o777, 0o600)
        saved = GdkPixbuf.Pixbuf.new_from_file(str(cached))
        self.assertEqual(saved.get_option("tEXt::Thumb::MTime"), str(int(self.image.stat().st_mtime)))
        self.assertTrue(saved.get_option("tEXt::Thumb::URI").startswith("file://"))

    def test_stale_cache_is_replaced(self):
        T.thumbnail(str(self.image), "large")
        os.utime(self.image, (1, 1))
        T.thumbnail(str(self.image), "large")
        saved = GdkPixbuf.Pixbuf.new_from_file(T.cache_path(str(self.image), "large"))
        self.assertEqual(saved.get_option("tEXt::Thumb::MTime"), "1")

    def test_missing_or_broken_file(self):
        self.assertIsNone(T.thumbnail(str(self.root / "gone.png")))
        bad = self.root / "bad.png"
        bad.write_bytes(b"not an image")
        self.assertIsNone(T.thumbnail(str(bad)))


if __name__ == "__main__":
    unittest.main()
