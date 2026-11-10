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

    def test_grouped_click_cycles_stably_despite_focus_reordering(self):
        self.group.windows.append(SimpleNamespace(id=3, title="Third", activated=False,
                                                  minimized=True, focus_ts=30))
        wins = list(self.group.windows)
        for w, timestamp in zip(wins, (10, 20, 30)):
            w.focus_ts = timestamp
        for expected in (3, 1, 2, 3, 1):
            self.click()
            chosen = self.tracker.activate.call_args.args[0]
            self.assertEqual(chosen.id, expected)
            for w in wins:
                w.activated = w is chosen
            chosen.minimized = False
            chosen.focus_ts += 100
            self.group.windows.sort(key=lambda w: w.focus_ts, reverse=True)
        self.manager.toggle.assert_not_called()
        self.manager.cancel.assert_not_called()
        self.tasklist.show_window_list.assert_not_called()
        self.assertFalse(hasattr(tasks.TaskList, "show_window_list"))
        self.tracker.toggle.assert_not_called()
        # Removal/insertion cannot leave a stale index or omit a new member.
        self.group.windows = [wins[0], wins[2], SimpleNamespace(id=4, activated=False,
                                                               minimized=False, focus_ts=0)]
        self.click()
        self.assertEqual(self.tracker.activate.call_args.args[0].id, 3)

    def test_running_release_never_mutates_open_or_closed_preview(self):
        for manager in (self.manager, None):
            with patch.object(tasks.PreviewManager, "_instance", manager), \
                    patch.object(tasks.PreviewManager, "get") as get:
                for count in (1, 2):
                    self.group.windows = self.group.windows[:1] * count
                    self.click()
                get.assert_not_called()
        self.manager.cancel.assert_not_called()
        self.manager.toggle.assert_not_called()

    def test_focus_reordering_does_not_retarget_preview(self):
        self.tasklist.get_root.return_value.get_height.return_value = 48
        self.tasklist.taskbar.connector = "HEADLESS-1"
        self.tasklist.taskbar.monitor.get_geometry.return_value.height = 720
        settings = self.tasklist.get_settings.return_value
        settings.get_property.side_effect = lambda name: {
            "gtk-enable-animations": False, "gtk-font-name": "Monospace 17"}[name]
        self.tasklist._running_anchors.return_value = []
        self.tasklist.tracker.windows = {}
        bounds = SimpleNamespace(origin=SimpleNamespace(x=100, y=0),
                                 size=SimpleNamespace(width=40, height=48))
        transport = Mock()
        manager = tasks.PreviewManager(transport=transport, timer=Mock())
        manager.button = self.button
        manager.sent = True
        self.tasklist.preview_data.side_effect = lambda b: tasks.TaskList.preview_data(self.tasklist, b)
        with patch.object(self.button, "compute_bounds", return_value=(True, bounds)):
            manager.data = self.tasklist.preview_data(self.button)
            self.assertEqual(manager.data["font"], "Monospace 17")
            self.group.windows.reverse()
            self.group.windows[0].activated = True
            manager.reconcile()
        transport.send.assert_not_called()
        settings.get_property.side_effect = lambda name: {
            "gtk-enable-animations": False, "gtk-font-name": "Serif 12"}[name]
        with patch.object(self.button, "compute_bounds", return_value=(True, bounds)), \
                patch.object(self.button, "get_mapped", return_value=True):
            manager.reconcile()
        self.assertEqual(transport.send.call_args.args[0]["font"], "Serif 12")
        self.assertEqual(transport.send.call_args.args[0]["action"], "retarget")

    def test_transient_unmap_does_not_cancel_preview(self):
        with patch.object(self.button, "get_mapped", return_value=True):
            self.button._cancel_unmapped_preview()
        self.manager.cancel.assert_not_called()
        with patch.object(self.button, "get_mapped", return_value=False):
            self.button._cancel_unmapped_preview()
        self.manager.cancel.assert_called_once_with(self.button)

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

    def test_capture_preserves_all_unmodified_running_clicks(self):
        shell = SimpleNamespace(start=Mock(), quick=Mock(), calendar=Mock(), power_menu=Mock())
        tb = SimpleNamespace(bar=Mock(), shell=shell, start_btn=Mock(), status=Mock(), clock=Mock())
        tb.bar.pick.return_value = self.button.icon
        gesture = Mock()
        with patch.object(FlyoutManager, "close_current"):
            for mouse, state, count, preserve in ((1, 0, 2, True), (1, Gdk.ModifierType.SHIFT_MASK, 2, False),
                                                  (2, 0, 2, False), (3, 0, 2, False), (1, 0, 1, True), (1, 0, 0, False)):
                self.manager.reset_mock()
                gesture.get_current_button.return_value = mouse
                gesture.get_current_event_state.return_value = state
                self.group.windows = [Mock()] * count
                Taskbar._on_bar_press(tb, gesture, 1, 0, 0)
                self.assertEqual(self.manager.cancel.call_count, 0 if preserve else 1)


if __name__ == "__main__":
    unittest.main()
