"""Isolated GTK4 checks; all launch/session actions replaced with recorders."""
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
gi.require_version("Graphene", "1.0")
from gi.repository import Gtk
from wfde.shell import startmenu
from wfde.shell.taskbar import Taskbar


def children(widget):
    child = widget.get_first_child()
    while child is not None:
        yield child
        child = child.get_next_sibling()


class DismissalTest(unittest.TestCase):
    def setUp(self):
        self.events = []
        self.menu = SimpleNamespace(close=lambda: self.events.append("close"),
                                    cfg={"start.folders": []},
                                    caffeine=SimpleNamespace(enabled=False, error=None, connect=Mock()))
        self.menu._add_caffeine = lambda box: startmenu.StartMenu._add_caffeine(self.menu, box)
        self.menu._menu_popover = lambda *args, **kw: startmenu.StartMenu._menu_popover(
            self.menu, *args, **kw)

    def test_footer_actions_close_before_launch(self):
        with patch.object(startmenu, "spawn", side_effect=lambda args: self.events.append(args)), \
             patch.object(startmenu, "user_avatar", return_value=None), \
             patch.object(startmenu.power, "can", return_value=True):
            for name in ("lock", "logout", "suspend", "hibernate", "power_off", "reboot"):
                p = patch.object(startmenu.power, name, side_effect=lambda n=name: self.events.append(n))
                p.start()
                self.addCleanup(p.stop)
            footer = startmenu.StartMenu._build_footer(self.menu)
            user, spacer, settings, power = list(children(footer))
            window = Gtk.Window(child=footer)
            self.addCleanup(window.destroy)
            window.present()
            # Opening child menus must not close Start.
            for button in (user, power):
                button.get_popover().popup()
                self.assertEqual(self.events, [])
                button.get_popover().popdown()
            self.assertEqual(self.events, [])
            for menu, expected in ((user, ["lock", ["wfde-settings", "accounts"]]),
                                   (power, ["lock", "logout", "suspend", "hibernate", "power_off", "reboot"])):
                buttons = list(children(menu.get_popover().get_child()))
                if menu is power:
                    buttons = buttons[:-2]  # Caffeine toggle and its error label stay open.
                for button, action in zip(buttons, expected, strict=True):
                    self.events.clear()
                    button.emit("clicked")
                    self.assertEqual(self.events, ["close", action])
            self.events.clear()
            settings.emit("clicked")
            self.assertEqual(self.events, ["close", ["wfde-settings"]])

    def test_caffeine_state_and_failure_stay_open(self):
        caffeine = self.menu.caffeine
        def set_enabled(on):
            caffeine.enabled = on
        caffeine.set_enabled = set_enabled
        box = Gtk.Box()
        self.menu._add_caffeine(box)
        button, error = list(children(box))
        self.assertFalse(button.get_active())
        button.emit("clicked")
        self.assertTrue(caffeine.enabled)
        self.assertEqual(button.get_label(), "Caffeine — On")
        button.emit("clicked")
        self.assertFalse(caffeine.enabled)
        def fail(on):
            caffeine.error = "Inhibitor unavailable"
        caffeine.set_enabled = fail
        button.emit("clicked")
        self.assertFalse(button.get_active())
        self.assertTrue(error.get_visible())
        self.assertEqual(error.get_text(), caffeine.error)
        self.assertEqual(self.events, [])

    def test_caffeine_connection_loss_updates_ui_without_request(self):
        caffeine = self.menu.caffeine
        caffeine.enabled = True
        caffeine.set_enabled = Mock()
        box = Gtk.Box()
        self.menu._add_caffeine(box)
        button, error = list(children(box))
        self.assertTrue(button.get_active())
        caffeine.enabled = False
        caffeine.error = "Connection lost"
        caffeine.connect.call_args.args[1]()
        self.assertFalse(button.get_active())
        self.assertEqual(button.get_label(), "Caffeine — Off")
        self.assertEqual(error.get_text(), "Connection lost")
        caffeine.set_enabled.assert_not_called()

    def test_context_pin_does_not_close(self):
        pop = self.menu._menu_popover([("", "Pin", lambda: self.events.append("pin"))])
        pop.get_child().get_first_child().emit("clicked")
        self.assertEqual(self.events, ["pin"])

    def test_app_and_desktop_action_close_before_launch(self):
        with patch.object(startmenu, "launch", side_effect=lambda app, action: self.events.append((app, action))):
            for action in (None, "new-window"):
                self.events.clear()
                startmenu.StartMenu.launch(self.menu, "app", action)
                self.assertEqual(self.events, ["close", ("app", action)])

    def test_keyboard_activation_uses_selected_action(self):
        row = SimpleNamespace(activate_cb=lambda: self.events.append("activate"))
        self.menu.results = Mock()
        self.menu.results.get_selected_row.return_value = row
        self.menu.stack = Mock()
        self.menu.stack.get_visible_child_name.return_value = "home"
        startmenu.StartMenu._activate_selection(self.menu)
        self.assertEqual(self.events, [])
        self.menu.stack.get_visible_child_name.return_value = "results"
        startmenu.StartMenu._activate_selection(self.menu)
        self.assertEqual(self.events, ["activate"])

    def test_taskbar_press_and_exclusions(self):
        bar = Gtk.Box()
        start, search, taskview, task, tray = [Gtk.Button() for _ in range(5)]
        for button in (start, search, taskview, task, tray):
            button.set_child(Gtk.Image())
            bar.append(button)
        tb = SimpleNamespace(bar=Mock(), start_btn=start, search_box=search,
                             shell=SimpleNamespace(start=self.menu))
        gesture = Mock()
        for target in (None, bar, taskview, task.get_child(), tray.get_child()):
            self.events.clear()
            tb.bar.pick.return_value = target
            Taskbar._on_bar_press(tb, gesture, 1, 0, 0)
            self.assertEqual(self.events, ["close"])
        for target in (start, start.get_child(), search, search.get_child()):
            self.events.clear()
            tb.bar.pick.return_value = target
            Taskbar._on_bar_press(tb, gesture, 1, 0, 0)
            self.assertEqual(self.events, [])
        # Observe, never claim the sequence: target buttons/tray retain their actions.
        gesture.set_state.assert_not_called()


if __name__ == "__main__":
    unittest.main()
