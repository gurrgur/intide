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
from gi.repository import GLib, Gtk
from wfde.shell import quicksettings, startmenu, surface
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
                buttons = list(children(menu.get_popover().get_child()))
                # Power contains only its six actions, no Caffeine control/error.
                self.assertEqual(len(buttons), len(expected))
                for button, action in zip(buttons, expected, strict=True):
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


class QuickSettingsCaffeineTest(unittest.TestCase):
    def setUp(self):
        # Construct the real popup and tiles, but never contact hardware/services.
        for name in ("Audio", "Network", "Bluetooth", "Power", "Brightness", "NightLight",
                     "NotificationServer", "Media", "Config"):
            p = patch.object(getattr(quicksettings, name), "get", return_value=Mock())
            p.start()
            self.addCleanup(p.stop)
        for target, attr in ((surface, "Layer"), (quicksettings.Gio.Settings, "new")):
            p = patch.object(target, attr)
            p.start()
            self.addCleanup(p.stop)
        self.caffeine = SimpleNamespace(enabled=False, error=None, connect=Mock(), set_enabled=Mock())
        self.qs = quicksettings.QuickSettings(None, self.caffeine)
        self.addCleanup(self.qs.destroy)
        self.qs.is_open = True
        self.qs.close = Mock()
        self.button = self.qs.t_caffeine.toggle
        self.error = self.qs.caffeine_error

    def changed(self):
        signal, callback = self.caffeine.connect.call_args.args
        self.assertEqual(signal, "changed")
        callback()

    def test_toggle_state_failure_and_retry_stay_open(self):
        self.assertTrue(self.qs.t_caffeine.has_css_class("qs-tile"))
        self.assertIs(self.qs.t_caffeine.get_parent().get_parent(),
                      self.qs.t_dark.get_parent().get_parent())
        self.assertFalse(self.qs.t_caffeine.has_css_class("on"))
        self.assertFalse(self.error.get_visible())

        def succeed(on):
            self.caffeine.enabled = on
            self.caffeine.error = None
            self.changed()
        self.caffeine.set_enabled.side_effect = succeed
        self.button.emit("clicked")
        self.caffeine.set_enabled.assert_called_once_with(True)
        self.assertTrue(self.qs.t_caffeine.has_css_class("on"))
        self.button.emit("clicked")
        self.caffeine.set_enabled.assert_called_with(False)
        self.assertFalse(self.qs.t_caffeine.has_css_class("on"))

        def fail(on):
            self.caffeine.error = "Caffeine unavailable: Inhibitor unavailable"
            self.changed()
        self.caffeine.set_enabled.side_effect = fail
        self.button.emit("clicked")
        self.assertFalse(self.qs.t_caffeine.has_css_class("on"))
        self.assertTrue(self.error.get_visible())
        self.assertEqual(self.error.get_text(), self.caffeine.error)
        self.caffeine.set_enabled.side_effect = succeed
        self.button.emit("clicked")
        self.assertTrue(self.qs.t_caffeine.has_css_class("on"))
        self.assertFalse(self.error.get_visible())
        self.qs.close.assert_not_called()

    def test_accessible_label_tracks_backend_state(self):
        self.assertTrue(Gtk.test_accessible_has_property(self.button, Gtk.AccessibleProperty.LABEL))
        with patch.object(self.button, "update_property", wraps=self.button.update_property) as update:
            for enabled, label in ((True, "Caffeine — On"), (False, "Caffeine — Off")):
                self.caffeine.enabled = enabled
                self.changed()
                update.assert_called_with([Gtk.AccessibleProperty.LABEL], [label])
        self.caffeine.set_enabled.assert_not_called()

    def test_connection_loss_updates_without_request(self):
        self.caffeine.enabled = True
        self.changed()
        self.assertTrue(self.qs.t_caffeine.has_css_class("on"))
        self.caffeine.enabled = False
        self.caffeine.error = "Caffeine stopped: inhibitor connection lost"
        self.changed()
        self.assertFalse(self.qs.t_caffeine.has_css_class("on"))
        self.assertTrue(self.error.get_visible())
        self.assertEqual(self.error.get_text(), self.caffeine.error)
        self.caffeine.set_enabled.assert_not_called()
        self.qs.close.assert_not_called()

    def test_reopen_refreshes_state_changed_while_closed(self):
        self.qs.is_open = False
        self.caffeine.enabled = True
        self.changed()
        self.assertFalse(self.qs.t_caffeine.has_css_class("on"))
        for method in ("update_network", "update_bluetooth", "update_toggles", "update_power",
                       "update_brightness", "update_audio", "update_media"):
            setattr(self.qs, method, Mock())
        self.qs.on_open()
        self.assertTrue(self.qs.t_caffeine.has_css_class("on"))
        self.caffeine.set_enabled.assert_not_called()


class FlyoutAnimationTest(unittest.TestCase):
    def setUp(self):
        self.settings = Gtk.Settings.get_default()
        previous = self.settings.get_property("gtk-enable-animations")
        self.addCleanup(self.settings.set_property, "gtk-enable-animations", previous)
        self.settings.set_property("gtk-enable-animations", True)
        self.layer = patch.object(surface, "Layer")
        self.layer_mock = self.layer.start()
        self.addCleanup(self.layer.stop)
        self.flyout = surface.Flyout("test")
        self.flyout.set_body(Gtk.Button(label="Test"))
        self.addCleanup(self.flyout.destroy)
        self.addCleanup(setattr, surface.FlyoutManager, "current", None)
        self.closed = Mock()
        self.flyout.connect("closed", self.closed)
        self.flyout.on_close = Mock()
        self.flyout.popup(None)

    def drain(self):
        loop = GLib.MainLoop()
        GLib.timeout_add(350, lambda: (loop.quit(), False)[1])
        loop.run()

    def test_close_releases_input_before_visual_tail(self):
        native = Mock()
        with patch.object(self.flyout, "get_surface", return_value=native):
            self.flyout.close()
        self.assertTrue(native.set_input_region.call_args.args[0].is_empty())
        self.layer_mock.set_keyboard_mode.assert_called_with(self.flyout, surface.KB.NONE)
        self.assertFalse(self.flyout.is_open)
        self.assertIsNone(surface.FlyoutManager.current)
        self.assertTrue(self.flyout.get_visible())
        self.assertFalse(self.flyout.content.get_sensitive())
        self.assertTrue(self.flyout.content.has_css_class("closing"))
        self.assertFalse(self.flyout.content.has_css_class("opening"))
        source = self.flyout._close_source
        self.flyout.close()
        self.assertEqual(self.flyout._close_source, source)
        self.flyout.on_close.assert_called_once()
        self.closed.assert_called_once()
        self.drain()
        self.assertFalse(self.flyout.get_visible())
        self.assertEqual(self.flyout._close_source, 0)

    def test_quick_reopen_cancels_old_close(self):
        self.flyout.close()
        native = Mock()
        with patch.object(self.flyout, "get_surface", return_value=native):
            self.flyout.toggle(None)
        native.set_input_region.assert_called_once_with(None)
        self.layer_mock.set_keyboard_mode.assert_called_with(self.flyout, self.flyout._keyboard)
        self.assertTrue(self.flyout.content.get_sensitive())
        self.assertFalse(self.flyout.content.has_css_class("closing"))
        self.assertEqual(self.flyout._close_source, 0)
        self.drain()
        self.assertTrue(self.flyout.is_open)
        self.assertTrue(self.flyout.get_visible())
        self.assertIs(surface.FlyoutManager.current, self.flyout)

    def test_late_focus_and_manager_replacement(self):
        entry = Gtk.Entry()
        self.flyout.set_body(entry)
        GLib.idle_add(lambda: (entry.grab_focus(), False)[1])
        other = surface.Flyout("replacement")
        self.addCleanup(other.destroy)
        other.popup(None)
        self.assertFalse(self.flyout.is_open)
        self.drain()
        self.assertIsNone(self.flyout.get_focus())
        self.assertIs(surface.FlyoutManager.current, other)
        self.assertTrue(other.get_visible())

    def test_close_css_parses(self):
        provider = Gtk.CssProvider()
        errors = []
        provider.connect("parsing-error", lambda p, section, error: errors.append(error))
        provider.load_from_path(str(Path(__file__).resolve().parents[1] / "data/shell.css"))
        self.assertEqual(errors, [])

    def test_animations_disabled(self):
        self.settings.set_property("gtk-enable-animations", False)
        self.flyout.close()
        self.assertFalse(self.flyout.get_visible())
        self.assertEqual(self.flyout._close_source, 0)
        self.flyout.popup(None)
        self.assertFalse(self.flyout.content.has_css_class("opening"))
        self.assertEqual(self.flyout._open_source, 0)
        self.flyout.close()
        self.assertFalse(self.flyout.get_visible())

    def test_missing_optional_cairo_hides_immediately(self):
        with patch.object(surface, "cairo", None):
            self.flyout.close()
        self.assertFalse(self.flyout.get_visible())
        self.assertEqual(self.flyout._close_source, 0)

    def test_destroy_and_shutdown_cancel_sources(self):
        self.flyout.close()
        self.flyout.destroy()
        self.assertEqual(self.flyout._close_source, 0)
        other = surface.Flyout("shutdown-test")
        self.addCleanup(other.destroy)
        other.popup(None)
        other.close()
        other._finish_close()  # Application shutdown uses the same immediate teardown.
        self.assertEqual(other._close_source, 0)
        self.assertEqual(other._open_source, 0)
        self.drain()

    def test_nested_popover_dismissed_immediately(self):
        button = Gtk.MenuButton(label="Menu")
        pop = Gtk.Popover(child=Gtk.Button(label="Action"))
        button.set_popover(pop)
        self.flyout.set_body(button)
        pop.popup()
        self.flyout.close()
        self.assertFalse(pop.get_visible())
        self.assertTrue(self.flyout.get_visible())


if __name__ == "__main__":
    unittest.main()
