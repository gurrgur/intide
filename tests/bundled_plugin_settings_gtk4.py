"""GTK settings bindings; temporary INI only. Run with a GTK display available."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from wfde.common.ini import WayfireIni
from wfde.settings import widgets as W
from wfde.settings.pages import personalization, system


class BundledPluginSettingsTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "wayfire.ini"
        self.original = "# keep comment\n[unrelated]\ncustom = untouched\n"
        self.path.write_text(self.original)
        env = patch.dict(os.environ, WFDE_WAYFIRE_CONFIG=str(self.path))
        env.start()
        self.addCleanup(env.stop)
        # Do not access or modify session shell config or desktop GSettings.
        for module, name in ((system, "ConfigKey"), (personalization, "GSetting")):
            p = patch.object(module, name, return_value=Mock(get=lambda: None))
            p.start()
            self.addCleanup(p.stop)
        p = patch.object(personalization, "_theme_names", return_value=[])
        p.start()
        self.addCleanup(p.stop)
        self.controls = {}
        for name in ("switch_row", "combo_row", "spin_row"):
            original = getattr(W, name)

            def capture(group, title, binding, *args, builder=original, **kwargs):
                row = builder(group, title, binding, *args, **kwargs)
                if isinstance(binding, W.IniKey):
                    self.controls[f"{binding.section}/{binding.key}"] = (row, binding, args)
                return row

            p = patch.object(W, name, side_effect=capture)
            p.start()
            self.addCleanup(p.stop)

    def build(self):
        # Spin rows save after a pause; save at once here.
        p = patch.object(W.GLib, "timeout_add", side_effect=lambda ms, fn: fn() and 0)
        p.start()
        self.addCleanup(p.stop)
        # Keep pages alive while changing their rows.
        self.pages = [system.multitasking(), personalization.themes()]

    def test_defaults_choices_and_ranges(self):
        self.build()
        expected = {
            "windeco/style": "win10",
            "alttab/style": "thumbnails", "alttab/all_workspaces": False,
            "alttab/include_minimized": True, "alttab/delay": 100,
            "overview/include_minimized": True, "overview/middle_click_close": True,
            "overview/fingers": 3, "overview/invert": False, "overview/workspace_swipe": True,
        }
        self.assertFalse(any(key.startswith("kinetic/") for key in self.controls),
                         "Animation tuning must not be exposed in Settings")
        self.assertNotIn("windeco/theme", self.controls, "Frames follow the system light/dark mode")
        self.assertNotIn("windeco/shadows", self.controls, "Shadows are not a setting")
        for key, default in expected.items():
            with self.subTest(key=key):
                row, binding, args = self.controls[key]
                self.assertEqual(binding.default, default)
                self.assertEqual(binding.get(), default)
                if hasattr(row, "get_active"):
                    self.assertEqual(row.get_active(), default)
                elif hasattr(row, "get_selected"):
                    self.assertEqual(args[0][row.get_selected()][0], default)
                else:
                    self.assertEqual(row.get_value(), default)
                    bounds = (2, 5, 1) if key == "overview/fingers" else (0, 1000, 10)
                    self.assertEqual(args, bounds)
        choices = {
            "windeco/style": ["win10", "win11"],
            "alttab/style": ["thumbnails", "icons"],
        }
        for key, values in choices.items():
            self.assertEqual([value for value, _ in self.controls[key][2][0]], values)
        self.assertEqual(self.path.read_text(), self.original)

    def test_every_plugin_control_persists_without_touching_unrelated_content(self):
        self.build()
        for key, (row, binding, args) in self.controls.items():
            if key.split("/")[0] not in {"windeco", "alttab", "overview"}:
                continue
            with self.subTest(key=key):
                if hasattr(row, "get_active"):
                    value = not row.get_active()
                    row.set_active(value)
                elif hasattr(row, "get_selected"):
                    row.set_selected((row.get_selected() + 1) % len(args[0]))
                    value = args[0][row.get_selected()][0]
                else:
                    value = row.get_value() + 1
                    row.set_value(value)
                self.assertEqual(binding.get(), value)
                self.assertTrue(self.path.read_text().startswith(self.original))
        self.assertIsNone(WayfireIni().get("core", "plugins"))

    def test_custom_values_survive_page_creation_and_other_changes(self):
        custom = (self.original + "[windeco]\nstyle = custom-frame\n"
                  "theme = dark\n[kinetic]\nopen_curve = in-out-sine\n"
                  "open_duration = 873\nopen_fade_duration = 333\n"
                  "[alttab]\nstyle = custom-panel\n[overview]\nfingers = 4\n")
        self.path.write_text(custom)
        self.build()
        self.assertEqual(self.path.read_text(), custom)
        for key, value in (("windeco/style", "custom-frame"),
                           ("alttab/style", "custom-panel")):
            self.assertEqual(self.controls[key][1].get(), value)
        self.assertEqual(self.controls["overview/fingers"][0].get_value(), 4)
        self.controls["alttab/include_minimized"][0].set_active(False)
        ini = WayfireIni()
        for section, key, value in (("windeco", "style", "custom-frame"),
                                    ("kinetic", "open_curve", "in-out-sine"),
                                    ("kinetic", "open_fade_duration", "333"),
                                    ("alttab", "style", "custom-panel")):
            self.assertEqual(ini.get(section, key), value)


if __name__ == "__main__":
    unittest.main()
