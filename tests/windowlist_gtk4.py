"""Run only on an explicitly isolated GTK display (Broadway or headless labwc)."""
import os
from pathlib import Path
import sys
import time
import unittest
from types import SimpleNamespace
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if os.environ.get("GDK_BACKEND") != "broadway" and os.environ.get("WLR_BACKENDS") != "headless":
    raise SystemExit("isolated display required")

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, GLib, Gtk
from wfde.shell.windowlist import WindowList


def drain():
    context = GLib.MainContext.default()
    while context.pending():
        context.iteration(False)


class WindowListTests(unittest.TestCase):
    def setUp(self):
        self.root = Gtk.Window()
        self.button = Gtk.Button(label="Task")
        self.root.set_child(self.button)
        self.root.present()
        drain()
        self.root.set_focus(self.button)
        self.tracker = Mock(windows={})
        self.button.tasklist = SimpleNamespace(tracker=self.tracker, taskbar=SimpleNamespace(
            monitor=SimpleNamespace(get_geometry=lambda: SimpleNamespace(width=1280, height=720))))
        self.button.group = SimpleNamespace(name="App", windows=[])
        self.manager = Mock(timer=GLib)
        self.popup = WindowList(self.manager)
        self.manager.cancel.side_effect = self.popup.close
        self.addCleanup(self.root.destroy)
        self.addCleanup(self.popup.close)

    def window(self, wid, **kwargs):
        w = SimpleNamespace(id=wid, title=f"Title {wid}", minimized=False, activated=False, **kwargs)
        self.tracker.windows[wid] = w
        self.button.group.windows.append(w)
        return w

    def test_live_rows_opaque_ids_minimized_and_no_focus_steal(self):
        a = self.window("epoch:1")
        b = self.window("epoch:2")
        b.minimized = True
        self.popup.show(self.button)
        drain()
        self.assertFalse(self.popup.popover.get_autohide())
        self.assertIs(self.root.get_focus(), self.button)
        self.assertEqual(len(self.popup.rows), 2)
        self.assertIn("Minimized", self.popup.rows[b.id][2].get_text())
        a.title = "Renamed " * 20
        a.activated = True
        old_row = self.popup.rows[a.id][0]
        self.popup.update()
        self.assertIs(self.popup.rows[a.id][0], old_row)
        self.assertEqual(self.popup.rows[a.id][1].get_tooltip_text(), a.title)
        self.popup.rows[a.id][3].emit("clicked")
        self.tracker.close.assert_called_once_with(a)
        del self.tracker.windows[a.id]
        self.button.group.windows.remove(a)
        self.popup.update()
        self.assertNotIn(a.id, self.popup.rows)
        self.popup._action(a.id)
        self.tracker.activate.assert_not_called()
        self.popup.rows[b.id][1].emit("clicked")
        self.tracker.activate.assert_called_once_with(b)
        self.tracker.toggle.assert_not_called()
        self.assertIsNone(self.popup.popover)

    @unittest.skipUnless(os.environ.get("WLR_BACKENDS") == "headless",
                         "geometry updates need a compositor producing frames")
    def test_allocated_geometry_short_long_few_and_many_to_one(self):
        def settle():
            end = time.monotonic() + .15
            while time.monotonic() < end:
                drain()
                time.sleep(.002)

        def tight():
            settle()
            scroll, box, pop = self.popup.scroll, self.popup.box, self.popup.popover
            natural_width = box.measure(Gtk.Orientation.HORIZONTAL, -1).natural
            natural_height = box.measure(Gtk.Orientation.VERTICAL, scroll.get_width()).natural
            self.assertEqual(scroll.get_width(), min(340, natural_width))
            self.assertEqual(scroll.get_height(), natural_height)
            self.assertLessEqual(pop.get_width() - scroll.get_width(), 40)
            self.assertLessEqual(pop.get_height() - scroll.get_height(), 40)
            adjustment = scroll.get_vadjustment()
            self.assertEqual(adjustment.get_upper(), adjustment.get_page_size())
            return pop.get_width(), pop.get_height()

        a = self.window("epoch:short")
        a.title = "Hi"
        self.popup.show(self.button)
        short_size = tight()
        self.assertLess(short_size[0], 200)
        a.title = "Long title " * 100
        self.popup.update()
        long_size = tight()
        self.assertGreater(long_size[0], short_size[0])
        self.assertEqual(self.popup.rows[a.id][1].get_tooltip_text(), a.title)
        label = self.popup.rows[a.id][2]
        self.assertTrue(label.get_layout().is_ellipsized())
        self.window("epoch:second")
        self.popup.update()
        tight()
        for i in range(99):
            self.window(f"epoch:{i}")
        self.popup.update()
        settle()
        adjustment = self.popup.scroll.get_vadjustment()
        self.assertGreater(adjustment.get_upper(), adjustment.get_page_size())
        self.assertLessEqual(self.popup.scroll.get_height(), 624)
        self.assertGreater(self.popup.popover.get_height(), long_size[1])
        adjustment.set_value(adjustment.get_upper() - adjustment.get_page_size())
        settle()
        self.assertGreater(adjustment.get_value(), 0)
        self.button.group.windows = [a]
        a.title = "Hi"
        self.popup.update()
        self.assertEqual(tight(), short_size)
        self.assertEqual(adjustment.get_value(), 0)
        # The cap follows the output too, not only the ordinary 340px limit.
        self.button.tasklist.taskbar.monitor = SimpleNamespace(
            get_geometry=lambda: SimpleNamespace(width=240, height=200))
        a.title = "Long title " * 100
        self.button.group.windows = list(self.tracker.windows.values())
        self.popup.update()
        settle()
        self.assertEqual(self.popup.scroll.get_width(), 144)
        self.assertLessEqual(self.popup.scroll.get_height(), 104)
        self.assertLessEqual(self.popup.popover.get_width(), 240)
        self.assertLessEqual(self.popup.popover.get_height(), 200)
        self.assertGreater(adjustment.get_upper(), adjustment.get_page_size())
        close = self.popup.rows[a.id][3]
        ok, bounds = close.compute_bounds(self.popup.scroll)
        self.assertTrue(ok)
        self.assertLessEqual(bounds.origin.x + bounds.size.width, 144)

    def test_many_rows_height_and_unmap_teardown(self):
        for i in range(100):
            self.window(f"epoch:{i}")
        self.popup.show(self.button)
        drain()
        self.assertEqual(len(self.popup.rows), 100)
        self.assertEqual(self.popup.scroll.get_max_content_height(), 624)
        self.popup.popover.set_visible(False)
        drain()
        self.manager.cancel.assert_called_once()
        self.assertIsNone(self.popup.popover)

    def test_observable_focus_and_grab_teardown_cancel(self):
        self.window("epoch:1")
        for kind in (Gdk.EventType.FOCUS_CHANGE, Gdk.EventType.GRAB_BROKEN):
            self.popup.show(self.button)
            self.popup.leave()
            event = Mock()
            event.get_event_type.return_value = kind
            event.get_in.return_value = False
            self.assertFalse(self.popup._event(None, event))
            self.assertIsNone(self.popup.popover)
            self.assertEqual(self.popup.leave_source, 0)
        self.assertEqual(self.manager.cancel.call_count, 2)

    def test_reparent_destroys_old_popup_and_cancels_leave(self):
        self.window("epoch:1")
        self.popup.show(self.button)
        old = self.popup.popover
        self.popup.leave()
        other = Gtk.Button(label="Other")
        self.root.set_child(other)
        other.tasklist = self.button.tasklist
        other.group = self.button.group
        self.popup.show(other)
        self.assertIsNone(old.get_parent())
        self.assertEqual(self.popup.leave_source, 0)
        self.assertIs(self.popup.popover.get_parent(), other)


if __name__ == "__main__":
    unittest.main()
