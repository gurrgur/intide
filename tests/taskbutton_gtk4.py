"""Isolated GTK4 taskbutton input checks; never launches apps or contacts IPC."""
import os
from pathlib import Path
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK4 Broadway display")

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, Gio, Gtk
from wfde.shell import tasks
from wfde.shell.taskbar import Taskbar
from wfde.shell.surface import FlyoutManager


class TaskButtonTest(unittest.TestCase):
    def setUp(self):
        self.manager = Mock()
        self.tracker = Mock()
        for target, name, value in ((tasks.PreviewManager, "_instance", self.manager),
                                    (tasks.WindowTracker, "get", self.tracker),
                                    (tasks, "icon_for", Gio.ThemedIcon.new("application-x-executable"))):
            p = patch.object(target, name, return_value=value) if name != "_instance" else patch.object(target, name, value)
            p.start()
            self.addCleanup(p.stop)
        self.tasklist = Mock(show_labels=False)
        self.group = tasks.Group("app", None, "Example")
        self.group.windows = [SimpleNamespace(id=i, title=f"Window {i}", activated=False,
                                             minimized=False, focus_ts=0) for i in (1, 2)]
        self.button = tasks.TaskButton(self.tasklist, self.group)
        self.button._launch = Mock()
        self.addCleanup(self.button.run_dispose)

    def click(self, button=1, state=0):
        gesture = Mock()
        gesture.get_current_button.return_value = button
        gesture.get_current_event_state.return_value = state
        self.button._on_click(gesture, 1, 0, 0)

    def test_grouped_click_never_uses_legacy_list(self):
        self.click()
        self.click()
        self.assertEqual(self.manager.toggle.call_count, 2)
        self.manager.cancel.assert_not_called()
        self.tasklist.show_window_list.assert_not_called()
        self.assertFalse(hasattr(tasks.TaskList, "show_window_list"))
        self.tracker.toggle.assert_not_called()

    def test_single_retains_tracker_toggle_and_launch_modifiers(self):
        self.group.windows = self.group.windows[:1]
        self.click()
        self.tracker.toggle.assert_called_once_with(self.group.windows[0])
        self.group.windows *= 2
        self.click(state=Gdk.ModifierType.SHIFT_MASK)
        self.click(button=2)
        self.assertEqual(self.button._launch.call_count, 2)
        self.click(button=3)
        self.tasklist.show_context_menu.assert_called_once_with(self.button)
        self.group.windows = []
        self.click()
        self.assertEqual(self.button._launch.call_count, 3)
        self.manager.toggle.assert_not_called()

    def test_pointer_and_keyboard_tooltips_and_accessible_name(self):
        self.assertTrue(Gtk.test_accessible_has_property(self.button, Gtk.AccessibleProperty.LABEL))
        tip = Mock()
        for count in (1, 2):
            self.group.windows = self.group.windows[:1] * count
            self.assertFalse(self.button._on_tooltip(self.button, 0, 0, False, tip))
            self.assertTrue(self.button._on_tooltip(self.button, 0, 0, True, tip))
        self.button._preview_leave()
        self.manager.leave.assert_called_once_with(self.button)

    def test_capture_preserves_only_unmodified_group_click(self):
        shell = SimpleNamespace(start=Mock(), quick=Mock(), calendar=Mock(), power_menu=Mock())
        tb = SimpleNamespace(bar=Mock(), shell=shell, start_btn=Mock(), status=Mock(), clock=Mock())
        tb.bar.pick.return_value = self.button.icon
        gesture = Mock()
        with patch.object(FlyoutManager, "close_current"):
            for mouse, state, count, preserve in ((1, 0, 2, True), (1, Gdk.ModifierType.SHIFT_MASK, 2, False),
                                                  (2, 0, 2, False), (3, 0, 2, False), (1, 0, 1, False)):
                self.manager.reset_mock()
                gesture.get_current_button.return_value = mouse
                gesture.get_current_event_state.return_value = state
                self.group.windows = [Mock()] * count
                Taskbar._on_bar_press(tb, gesture, 1, 0, 0)
                self.assertEqual(self.manager.cancel.call_count, 0 if preserve else 1)


if __name__ == "__main__":
    unittest.main()
