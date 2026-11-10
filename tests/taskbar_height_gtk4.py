"""Run with GDK_BACKEND=broadway BROADWAY_DISPLAY=:N python tests/taskbar_height_gtk4.py."""
import copy
import os
from pathlib import Path
import sys
import unittest
from contextlib import ExitStack
from types import SimpleNamespace
from unittest.mock import MagicMock, Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK4 Broadway display")

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, GLib, Gtk
from wfde.common.config import Config, DEFAULTS
from wfde.shell import taskbar, surface
from wfde.shell.clock import Clock, NotificationServer
from wfde.shell.tasks import TaskButton
from wfde.shell.tray import TrayModel


class TaskbarHeightTest(unittest.TestCase):
    def test_allocations(self):
        for alignment in ("left", "center"):
            for overflow in (False, True):
                with self.subTest(alignment=alignment, overflow=overflow):
                    self.check_allocation(alignment, overflow)

    def check_allocation(self, alignment, overflow):
        settings = Gtk.Settings.get_default()
        # Pin default metrics; host font scaling/theme must not change this regression.
        for key, value in (("gtk-font-name", "Sans 11"), ("gtk-xft-dpi", 96 * 1024),
                           ("gtk-theme-name", "Adwaita")):
            old = settings.get_property(key)
            settings.set_property(key, value)
            self.addCleanup(settings.set_property, key, old)
        cfg = MagicMock()
        values = copy.deepcopy(DEFAULTS)
        values["taskbar"].update(alignment=alignment, tray_overflow=overflow)
        cfg.__getitem__.side_effect = lambda key: (values[key] if "." not in key else
                                                  values[key.split(".")[0]][key.split(".")[1]])
        cfg.lookup.return_value = []
        tray_item = Mock(title="Tray", status="Active", props={"Id": "test"})
        tray_item.paintable.return_value = None
        model = Mock()
        model.visible_items.return_value = [tray_item, copy.copy(tray_item)]
        provider = Gtk.CssProvider()
        provider.load_from_path(str(Path(__file__).resolve().parents[1] / "data/shell.css"))
        display = Gdk.Display.get_default()
        Gtk.StyleContext.add_provider_for_display(display, provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        self.addCleanup(Gtk.StyleContext.remove_provider_for_display, display, provider)
        with ExitStack() as stack:
            for target, attr, result in ((Config, "get", cfg), (TrayModel, "get", model),
                                         (NotificationServer, "get", Mock(history=[1], dnd=False)),
                                         (taskbar.Network, "get", Mock()), (taskbar.Audio, "get", Mock()),
                                         (taskbar.Power, "get", Mock())):
                stack.enter_context(patch.object(target, attr, return_value=result))
            layer = stack.enter_context(patch.object(surface, "Layer"))
            stack.enter_context(patch.object(taskbar, "TaskList", side_effect=lambda _: Gtk.Box()))
            stack.enter_context(patch.object(taskbar.StatusButton, "update"))
            stack.enter_context(patch.object(Clock, "tick"))
            with patch.object(taskbar.Taskbar, "present"):
                bar = taskbar.Taskbar(SimpleNamespace(app=None), Mock())
            self.addCleanup(bar.destroy)
            bar.set_decorated(False)
            layer.auto_exclusive_zone_enable.assert_called_once_with(bar)
            bar.set_default_size(1400, surface.TASKBAR_HEIGHT)
            bar.clock.time.set_text("23:59:59")
            bar.clock.date.set_text("Wed 30 Sep")
            with patch.object(TaskButton, "update"):
                task = TaskButton(SimpleNamespace(), SimpleNamespace())
            task.icon.set_from_icon_name("application-x-executable")
            task.label.set_text("Application")
            task.label.set_visible(True)
            task.add_css_class("labeled")
            task.add_css_class("running")
            task.add_css_class("active")
            bar.tasklist.append(task)
            for image in (bar.status.net_icon, bar.status.vol_icon, bar.status.bat_icon):
                image.set_from_icon_name("image-missing")
            for icon in self.children(bar.tray.inline):
                icon.image.set_from_icon_name("image-missing")
            bar.present()
            self.assertEqual(surface.TASKBAR_HEIGHT, 40)
            loop = GLib.MainLoop()
            GLib.timeout_add(80, lambda: (loop.quit(), False)[1])
            loop.run()
            self.assertEqual(bar.get_height(), 40)
            self.assertEqual(bar.bar.get_height(), 40)
            for widget in (bar.start_btn, bar.taskview, task,
                           bar.tray, bar.status, bar.clock, bar.show_desktop):
                if widget.get_visible():
                    self.assertLessEqual(widget.measure(Gtk.Orientation.VERTICAL, -1)[0], 40)
                    ok, bounds = widget.compute_bounds(bar.bar)
                    self.assertTrue(ok)
                    self.assertEqual(bounds.origin.y, 0, widget.get_css_classes())
                    self.assertEqual(bounds.size.height, 40, widget.get_css_classes())
            for label in (bar.clock.time, bar.clock.date):
                self.assertGreaterEqual(label.get_height(), label.measure(Gtk.Orientation.VERTICAL, -1)[0])
            self.check_icon_pitch(bar)
            bar.destroy()

    @staticmethod
    def children(box):
        child = box.get_first_child()
        while child:
            yield child
            child = child.get_next_sibling()

    def check_icon_pitch(self, bar):
        """Quick settings icons continue the tray's icon spacing."""
        def centre(image):
            ok, b = image.compute_bounds(bar.bar)
            self.assertTrue(ok)
            return b.origin.x + b.size.width / 2
        icons = [i.image for i in self.children(bar.tray.inline)]
        icons += [bar.status.net_icon, bar.status.vol_icon, bar.status.bat_icon]
        if len(icons) < 5:  # tray icons moved to the overflow
            icons = icons[-3:]
        xs = [centre(i) for i in icons]
        self.assertEqual({round(b - a, 1) for a, b in zip(xs, xs[1:])}, {30.0}, xs)


if __name__ == "__main__":
    unittest.main()
