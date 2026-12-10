"""Run in isolated GTK4/Broadway process, never a real compositor session."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gtk

from wfde.common.ini import set_options
from tests.labwc_support import FakeLabwc, helper
from wfde.common import theme
from wfde.settings import widgets as W
from wfde.settings.pages import devices, display, outline, personalization, system


def descendants(widget):
    yield widget
    child = widget.get_first_child()
    while child:
        yield from descendants(child)
        child = child.get_next_sibling()


class LabwcSettingsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Adw.init()

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.rc = Path(self.directory.name) / "rc.xml"
        self.rc.write_text('<labwc_config><keyboard><default/></keyboard><mouse><default/></mouse></labwc_config>')
        self.labwc = FakeLabwc()
        self.addCleanup(self.labwc.close)
        self.environment = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_HELPER": helper(),
                          "WFDE_LABWC_CONFIG": self.directory.name, "LABWC_PID": self.labwc.pid,
                          "GSETTINGS_BACKEND": "memory"})
        self.environment.start()
        self.addCleanup(self.environment.stop)
        self.capability = patch("wfde.common.overview.available", return_value=False).start()
        self.observe = patch("wfde.common.overview.observe", side_effect=lambda widget, cb: cb(widget, False, False)).start()
        self.addCleanup(patch.stopall)

    def test_input_widgets_and_unavailable_bindings(self):
        for builder in (devices.mouse, devices.touchpad, devices.keyboard, personalization.themes):
            page = builder()
            self.assertIsInstance(page, Adw.PreferencesPage)
        page = W.page()
        group = W.group(page)
        row = W.switch_row(group, "Wayfire plugin", W.IniKey("overview/invert", bool, False))
        self.assertFalse(row.get_sensitive())
        self.assertIn("Unavailable", row.get_subtitle())
        row = W.switch_row(group, "Tap", W.IniKey("input/tap_to_click", bool, False))
        row.set_active(True)
        self.assertIn("<tap>yes</tap>", self.rc.read_text())
        self.assertEqual(self.labwc.hups(), 1)

    def test_keyboard_defaults_follow_selected_compositor(self):
        legacy = Path(self.directory.name) / "wayfire.ini"
        legacy.write_text("[input]\n")
        for compositor, delay, rate in (("labwc", 600, 25), ("wayfire", 400, 40)):
            with self.subTest(compositor=compositor), patch.dict(os.environ, {
                    "WFDE_COMPOSITOR": compositor, "WFDE_WAYFIRE_CONFIG": str(legacy)}):
                page = devices.keyboard()
                rows = {w.get_title(): w for w in descendants(page) if isinstance(w, Adw.ActionRow)}
                for title, expected in (("Repeat delay", delay), ("Repeat rate", rate)):
                    scale = next(w for w in descendants(rows[title]) if isinstance(w, Gtk.Scale))
                    self.assertEqual(scale.get_value(), expected)
        self.assertEqual(self.labwc.hups(), 0)

    def test_numeric_controls_restore_persisted_values_after_save_failure(self):
        set_options({"input/mouse_cursor_speed": 0.2, "labwc/border_width": 3})
        original = self.rc.read_bytes()
        base = self.labwc.hups()
        page = W.page()
        group = W.group(page)
        scale_row = W.scale_row(group, "Speed", W.IniKey("input/mouse_cursor_speed", float, 0),
                                -1, 1, 0.05, digits=2)
        scale = next(w for w in descendants(scale_row) if isinstance(w, Gtk.Scale))
        spin = W.spin_row(group, "Border", W.IniKey("labwc/border_width", int, 1), 0, 10, 1)
        with patch.object(W.IniKey, "set", side_effect=OSError("disk full")) as save, \
                patch.object(W, "toast") as toast, patch.object(W.GLib, "timeout_add", return_value=1) as timer:
            scale.set_value(0.7)
            timer.assert_called_once()
            self.assertFalse(timer.call_args.args[1]())
            self.assertAlmostEqual(scale.get_value(), 0.2)
            # Restoring the value must not schedule another write.
            timer.assert_called_once()
            spin.set_value(6)
            self.assertEqual(timer.call_count, 2)
            self.assertFalse(timer.call_args.args[1]())
            self.assertEqual(spin.get_value(), 3)
            # Restoring the value must not schedule another write.
            self.assertEqual(timer.call_count, 2)
            self.assertEqual(save.call_count, 2)
            self.assertEqual(toast.call_count, 2)
        self.assertEqual(self.rc.read_bytes(), original)
        self.assertEqual((Path(self.directory.name) / "themerc-override").read_text(), "border.width:3\n")
        self.assertEqual(self.labwc.hups(), base)

    def test_outline_and_multitasking_do_not_use_picker(self):
        with patch.object(outline.Wayfire, "get", side_effect=AssertionError("no picker IPC")):
            for builder in (outline.build, system.multitasking):
                page = builder()
                self.assertTrue(any(isinstance(w, (Adw.SwitchRow, Adw.ComboRow, Adw.EntryRow, Gtk.SearchEntry))
                                    for w in descendants(page)))
        self.assertEqual(self.labwc.hups(), 0)

    def test_overview_controls_follow_runtime_capability(self):
        callbacks = []
        self.observe.side_effect = lambda widget, cb: callbacks.append((widget, cb))
        page = system.multitasking()
        widget, update = callbacks.pop()
        update(widget, False, False)
        self.assertFalse(page._overview_controls.get_visible())
        self.assertTrue(page._overview_unavailable.get_visible())
        self.capability.return_value = True
        update(widget, True, True)
        self.assertTrue(page._overview_controls.get_visible())
        rows = [w for w in descendants(page._overview_controls) if isinstance(w, (Adw.SwitchRow, Adw.SpinRow))]
        self.assertEqual(len(rows), 6)
        self.assertTrue(all(w.get_sensitive() for w in rows))
        next(w for w in rows if w.get_title() == "Include minimized windows").set_active(False)
        self.assertIn('<includeMinimized>no</includeMinimized>', self.rc.read_text())
        self.capability.return_value = False
        update(widget, False, False)
        self.assertFalse(page._overview_controls.get_visible())
        self.assertTrue(page._overview_unavailable.get_visible())
        self.capability.return_value = True
        update(widget, True, False)
        self.assertTrue(page._overview_controls.get_visible())
        self.assertIn('Enable Task view', page._overview_controls.get_description())
        minimized = next(w for w in descendants(page._overview_controls)
                         if isinstance(w, Adw.SwitchRow) and w.get_title() == 'Include minimized windows')
        self.assertFalse(minimized.get_active())

    def test_taskbar_setting_follows_enabled_capability(self):
        callbacks = []
        self.observe.side_effect = lambda widget, cb: callbacks.append((widget, cb))
        personalization.taskbar()
        row, update = callbacks.pop()
        for supported, enabled, expected in ((False, False, False), (True, False, False),
                                             (True, True, True), (False, False, False)):
            update(row, supported, enabled)
            self.assertEqual(row.get_sensitive(), expected)

    def test_managed_display_enumeration_no_wayfire_ipc(self):
        output = display.Output({"name": "DP-1", "modes": [
            {"width": 2560, "height": 1440, "refresh": 60, "current": True}]})
        with patch.object(display, "read_outputs", return_value=[output]) as enumerate_outputs, \
                patch.object(display, "Wayfire", side_effect=AssertionError("no display IPC")), \
                patch.object(system, "night_light_group"):
            page = display.DisplayPage()
            enumerate_outputs.assert_called_once()
            self.assertTrue(hasattr(page, "apply_btn"))
            self.assertTrue(hasattr(page, "arr"))
            self.assertFalse(page.apply_btn.get_sensitive())
            self.assertTrue(any(isinstance(w, (Adw.SwitchRow, Adw.ComboRow)) for w in descendants(page)))
            with self.assertRaises(NotImplementedError):
                display.DisplayPreview([output])
            with self.assertRaises(NotImplementedError):
                display.write_outputs([output])
        self.assertEqual(self.labwc.hups(), 0)

    def test_theme_updates_labwc_palette(self):
        # Memory GSettings: light mode, blue accent; the Rust editor reads them.
        theme._sync_labwc()
        override = (Path(self.directory.name) / "themerc-override").read_text()
        self.assertIn("window.active.border.color:#2626265c", override)
        self.assertIn("window.active.title.bg.color:#ffffff", override)
        self.assertIn("osd.window-switcher.style-thumbnail.item.active.border.color:#3584e4", override)
        self.assertIn("osd.window-switcher.style-classic.item.active.border.color:#3584e4", override)
        self.assertIn("window.active.label.text.color:#000000", override)
        self.assertEqual(self.labwc.hups(), 1)

    def test_failed_write_is_reported_not_silent_success(self):
        page = W.page()
        group = W.group(page)
        row = W.switch_row(group, "Tap", W.IniKey("input/tap_to_click", bool, False))
        with patch.object(W.IniKey, "set", side_effect=OSError("disk full")), patch.object(W, "toast") as toast:
            row.set_active(True)
        toast.assert_called_once_with(row, "disk full")
        self.assertFalse(row.get_active())
        self.assertEqual(self.labwc.hups(), 0)


if __name__ == "__main__":
    unittest.main()
