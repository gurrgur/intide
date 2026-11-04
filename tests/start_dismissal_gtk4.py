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
from wfde.shell.app import Shell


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


class TaskbarDismissalTest(unittest.TestCase):
    def setUp(self):
        layer = patch.object(surface, "Layer")
        layer.start()
        self.addCleanup(layer.stop)
        self.addCleanup(setattr, surface.FlyoutManager, "current", None)
        self.shell = SimpleNamespace()
        for name in ("start", "quick", "calendar", "power_menu", "run"):
            flyout = surface.Flyout(name)
            setattr(self.shell, name, flyout)
            self.addCleanup(flyout.destroy)
        self.bar = Gtk.Box()
        self.tb = SimpleNamespace(bar=Mock(), shell=self.shell, monitor=None)
        self.shell._tb = lambda tb: tb
        self.shell._side = lambda: "left"
        for name in ("start_btn", "search_box", "status", "clock", "task", "taskview", "tray", "show_desktop"):
            button = Gtk.Button(child=Gtk.Image())
            setattr(self.tb, name, button)
            self.bar.append(button)
        self.triggers = ((self.tb.start_btn, self.shell.start, 1),
                         (self.tb.status, self.shell.quick, 1),
                         (self.tb.clock, self.shell.calendar, 1),
                         (self.tb.start_btn, self.shell.power_menu, 3))
        for button, callback in ((self.tb.start_btn, Shell.toggle_start),
                                 (self.tb.status, Shell.toggle_quick_settings),
                                 (self.tb.clock, Shell.toggle_calendar)):
            button.connect("clicked", lambda *_, cb=callback: cb(self.shell, self.tb))
        self.shell.start.search = Gtk.Entry(text="existing query")
        self.shell.start.set_body(self.shell.start.search)
        self.shell.start.open_search = lambda monitor, side: startmenu.StartMenu.open_search(
            self.shell.start, monitor, side)
        self.tb.search_box.connect("clicked", lambda *_: Shell.open_search(self.shell, self.tb))
        self.power_release = Gtk.GestureClick(button=3)
        self.power_release.connect("released", lambda *_: Shell.toggle_power_menu(self.shell, self.tb))
        self.tb.start_btn.add_controller(self.power_release)

    def press(self, target, mouse=1):
        self.tb.bar.pick.return_value = target
        gesture = Mock()
        gesture.get_current_button.return_value = mouse
        Taskbar._on_bar_press(self.tb, gesture, 1, 0, 0)
        gesture.set_state.assert_not_called()

    def release(self, button, mouse):
        if mouse == 3:
            self.power_release.emit("released", 1, 0., 0.)
        else:
            button.emit("clicked")

    def test_own_trigger_closes_without_reopening(self):
        for button, flyout, mouse in self.triggers:
            with self.subTest(flyout=flyout._namespace):
                flyout.popup(None)
                self.press(button.get_child(), mouse)
                self.assertTrue(flyout.is_open)
                self.release(button, mouse)
                self.assertFalse(flyout.is_open)
                self.assertIsNone(surface.FlyoutManager.current)

    def test_switch_every_trigger_pair_during_animation(self):
        for _, old, _ in self.triggers:
            for button, target, mouse in self.triggers:
                if old is target:
                    continue
                with self.subTest(old=old._namespace, target=target._namespace):
                    old.popup(None)
                    self.press(button.get_child(), mouse)
                    self.assertFalse(old.is_open)
                    self.release(button, mouse)
                    self.assertTrue(target.is_open)
                    self.assertIs(surface.FlyoutManager.current, target)
                    target.close()

    def test_other_taskbar_clicks_dismiss_every_flyout(self):
        for flyout in (self.shell.start, self.shell.quick, self.shell.calendar,
                       self.shell.power_menu, self.shell.run):
            for name in (None, "task", "taskview", "tray", "show_desktop"):
                for mouse in (1, 2, 3):
                    with self.subTest(flyout=flyout._namespace, target=name, mouse=mouse):
                        flyout.popup(None)
                        self.press(getattr(self.tb, name).get_child() if name else None, mouse)
                        self.assertFalse(flyout.is_open)
                        self.assertIsNone(surface.FlyoutManager.current)

    def test_search_preserves_start_but_dismisses_other_flyouts(self):
        self.shell.start.popup(None)
        self.press(self.tb.search_box.get_child())
        self.tb.search_box.emit("clicked")
        self.assertTrue(self.shell.start.is_open)
        self.assertEqual(self.shell.start.search.get_text(), "existing query")
        for name in ("quick", "calendar", "power_menu", "run"):
            flyout = getattr(self.shell, name)
            flyout.popup(None)
            self.press(self.tb.search_box.get_child())
            self.assertFalse(flyout.is_open)
            self.tb.search_box.emit("clicked")
            self.assertIs(surface.FlyoutManager.current, self.shell.start)
        self.shell.start.close()
        self.shell.start.popup(None)
        self.press(self.tb.search_box, 3)
        self.assertFalse(self.shell.start.is_open)

    def test_non_trigger_mouse_button_dismisses(self):
        for button, flyout, _ in self.triggers:
            flyout.popup(None)
            self.press(button, 2)
            self.assertFalse(flyout.is_open)
        for button, flyout in ((self.tb.status, self.shell.quick), (self.tb.clock, self.shell.calendar)):
            flyout.popup(None)
            self.press(button, 3)
            self.assertFalse(flyout.is_open)

    def test_right_click_menu_only_on_empty_space(self):
        self.shell.taskbar_menu = Mock()
        for target in (self.tb.start_btn.get_child(), self.tb.status, self.tb.task):
            self.tb.bar.pick.return_value = target
            Taskbar._on_bar_right_click(self.tb, Mock(), 1, 0, 0)
        self.shell.taskbar_menu.assert_not_called()
        self.tb.bar.pick.return_value = None
        Taskbar._on_bar_right_click(self.tb, Mock(), 1, 0, 0)
        self.shell.taskbar_menu.assert_called_once_with(self.tb, 0, 0)

    def test_native_popover_interaction_is_not_outside_click(self):
        pop = Gtk.Popover(child=Gtk.Button(label="Action"))
        pop.set_parent(self.tb.tray)
        self.addCleanup(pop.unparent)
        self.shell.quick.popup(None)
        self.press(pop.get_child())
        self.assertTrue(self.shell.quick.is_open)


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
