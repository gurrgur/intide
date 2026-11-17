"""Vulkan smoke checks must reject fallback or mixed wlroots runtimes."""
from pathlib import Path
import unittest
from unittest.mock import Mock, patch

import render_backend


class RenderBackendTest(unittest.TestCase):
    def check(self, renderer="vulkan", log="The vulkan renderer is only experimental", maps=""):
        with patch.object(render_backend, "RENDERER", renderer), \
                patch.object(Path, "read_text", return_value=maps):
            render_backend.check_renderer(Mock(pid=123), Mock(read_text=lambda: log))

    def test_accepts_only_vulkanfx(self):
        self.check(maps="0000 /opt/lib/libwlroots-vkfx-0.20.so\n0001 /opt/lib/libwlroots-vkfx-0.20.so")

    def test_rejects_missing_or_mixed_libraries(self):
        for maps in ("", "0000 /usr/lib/libwlroots-0.20.so",
                     "0000 /opt/lib/libwlroots-vkfx-0.20.so\n0001 /usr/lib/libwlroots-0.20.so"):
            with self.assertRaises(AssertionError):
                self.check(maps=maps)

    def test_rejects_fallback_renderer(self):
        with self.assertRaisesRegex(AssertionError, "Vulkan was not initialized"):
            self.check(log="Using GLES2", maps="0000 /opt/lib/libwlroots-vkfx-0.20.so")

    def test_gles_runs_do_not_require_vulkanfx(self):
        self.check(renderer="gles2", log="", maps="")


if __name__ == "__main__":
    unittest.main()
