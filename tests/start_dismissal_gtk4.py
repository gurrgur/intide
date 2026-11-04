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
                                    cfg={"start.folders": []})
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
                for button, action in zip(children(menu.get_popover().get_child()), expected, strict=True):
                    self.events.clear()
                    button.emit("clicked")
                    self.assertEqual(self.events, ["close", action])
            self.events.clear()
            settings.emit("clicked")
            self.assertEqual(self.events, ["close", ["wfde-settings"]])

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
