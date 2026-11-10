"""Run with GDK_BACKEND=broadway BROADWAY_DISPLAY=:N python tests/taskbar_logo_gtk4.py."""
import os
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK4 Broadway display")

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gtk
from wfde.shell import taskbar


class TaskbarLogoTest(unittest.TestCase):
    def test_wfde_follows_taskbar_background(self):
        for dark in (False, True):
            with self.subTest(dark=dark):
                self.assertEqual(taskbar.start_logo("wfde", dark),
                                 ("icon", "wfde-logo-dark" if dark else "wfde-logo-light"))

    def test_wfde_icons_are_not_symbolic(self):
        theme = Gtk.IconTheme.new()
        theme.set_search_path([str(Path(__file__).resolve().parents[1] / "data/icons")])
        theme.set_theme_name("hicolor")
        for dark in (False, True):
            _, name = taskbar.start_logo("wfde", dark)
            icon = theme.lookup_icon(name, None, 22, 1, Gtk.TextDirection.LTR, Gtk.IconLookupFlags(0))
            self.assertEqual(Path(icon.get_file().get_path()).name, f"{name}.svg")
            self.assertFalse(icon.is_symbolic())

    def test_distro_lookup_and_fallback(self):
        theme = Mock()
        with patch.object(taskbar, "_os_release", return_value={"ID": "test", "LOGO": "test-logo"}), \
                patch.object(Gtk.IconTheme, "get_for_display", return_value=theme), \
                patch.object(taskbar.os.path, "isfile", return_value=False):
            for dark in (False, True):
                for available, expected in (({"test-logo-symbolic", "test-logo"}, "test-logo-symbolic"),
                                            ({"test-logo"}, "test-logo"),
                                            ({"distributor-logo"}, "distributor-logo"),
                                            (set(), "wfde-logo-dark" if dark else "wfde-logo-light")):
                    with self.subTest(dark=dark, available=available):
                        theme.has_icon.side_effect = lambda name: name in available
                        self.assertEqual(taskbar.start_logo("distro", dark), ("icon", expected))

    def test_distro_pixmap(self):
        texture = Mock()
        with patch.object(taskbar, "_os_release", return_value={"LOGO": "test-logo"}), \
                patch.object(Gtk.IconTheme, "get_for_display", return_value=Mock(has_icon=lambda _: False)), \
                patch.object(taskbar.os.path, "isfile", side_effect=lambda p: p == "/usr/share/pixmaps/test-logo.png"), \
                patch.object(taskbar.Gdk.Texture, "new_from_filename", return_value=texture):
            self.assertEqual(taskbar.start_logo("distro", False), ("paintable", texture))

    def test_config_changes_refresh_icon(self):
        bar = SimpleNamespace(cfg={"appearance.start_logo": "wfde", "appearance.dark_shell": True},
                              start_icon=Gtk.Image(pixel_size=22), _apply_config=Mock())
        bar._update_start_icon = lambda: taskbar.Taskbar._update_start_icon(bar)
        bar._update_start_icon()
        self.assertEqual(bar.start_icon.get_icon_name(), "wfde-logo-dark")
        bar.cfg["appearance.dark_shell"] = False
        taskbar.Taskbar._on_config(bar, bar.cfg, "appearance.dark_shell")
        self.assertEqual(bar.start_icon.get_icon_name(), "wfde-logo-light")
        bar.cfg["appearance.start_logo"] = "distro"
        with patch.object(taskbar, "start_logo", return_value=("icon", "test-logo-symbolic")) as logo:
            taskbar.Taskbar._on_config(bar, bar.cfg, "appearance.start_logo")
            logo.assert_called_once_with("distro", False)
        self.assertEqual(bar.start_icon.get_icon_name(), "test-logo-symbolic")
        self.assertEqual(bar.start_icon.get_pixel_size(), 22)
        bar.cfg["appearance.start_logo"] = "wfde"
        taskbar.Taskbar._on_config(bar, bar.cfg, "appearance.start_logo")
        self.assertEqual(bar.start_icon.get_icon_name(), "wfde-logo-light")
        self.assertEqual(bar.start_icon.get_pixel_size(), 24)
        bar._apply_config.assert_not_called()


if __name__ == "__main__":
    unittest.main()
