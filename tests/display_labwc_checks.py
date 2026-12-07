"""GTK imports isolated; no windows, output queries, modesets or config writes."""
import copy
import os
import unittest
from unittest.mock import Mock, patch

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from wfde.common import display_backend as backend
from wfde.common.ipc import IPCError
from wfde.settings.pages import display
from tests.labwc_support import FakeLabwc, helper


class LabwcDisplayTest(unittest.TestCase):
    def setUp(self):
        environment = patch.dict(os.environ, WFDE_COMPOSITOR="labwc")
        environment.start()
        self.addCleanup(environment.stop)
        self.raw = dict(name="eDP-1", enabled=True, position={"x": 0, "y": 0},
                        scale=1, transform="normal", adaptive_sync=False, vrr_available=True,
                        modes=[dict(width=1920, height=1080, refresh=60, current=True)])

    def test_native_enumeration_never_uses_wlr_randr(self):
        with patch.object(backend, "query", return_value=[self.raw]) as query, \
                patch.object(display.subprocess, "run", side_effect=AssertionError("no commands")):
            outputs = display.read_outputs()
            self.assertEqual(outputs[0].name, "eDP-1")
            query.assert_called_once()
        with patch.object(backend, "query", side_effect=IPCError("unsupported")):
            self.assertIsNone(display.read_outputs())

    def test_apply_sends_full_topology_and_baseline_to_watchdog(self):
        first = display.Output(self.raw)
        second = display.Output({**self.raw, "name": "DP-1"})
        current = copy.deepcopy([first, second])
        saved = [o.snapshot() for o in current]
        first.vrr = True
        page = Mock(outputs=[first, second], _saved=saved, _pending=False)
        with patch.object(display, "read_outputs", return_value=current), \
                patch.object(backend, "LabwcPreview") as factory, \
                patch.object(display, "Wayfire", side_effect=AssertionError("no Wayfire")):
            display.DisplayPage.apply(page)
            factory.assert_called_once_with(page.outputs, [display.output_request(o) for o in current])
            factory.return_value.call.assert_called_once_with("apply")
            page._confirm.assert_called_once_with(factory.return_value)
            page.set_sensitive.assert_called_once_with(False)

    def test_watchdog_failure_never_shows_confirmation(self):
        first = display.Output(self.raw)
        current = copy.deepcopy(first)
        saved = first.snapshot()
        first.scale = 2
        page = Mock(outputs=[first], _saved=[saved], _pending=False)
        with patch.object(display, "read_outputs", return_value=[current]), \
                patch.object(backend, "LabwcPreview", side_effect=OSError("controller missing")):
            display.DisplayPage.apply(page)
        page._confirm.assert_not_called()
        page._error.assert_called_once_with("controller missing")


class TearingModeRowTest(unittest.TestCase):
    def test_row_writes_core_allow_tearing(self):
        import tempfile
        from pathlib import Path
        import xml.etree.ElementTree as ET
        from gi.repository import Adw
        Adw.init()
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / "rc.xml"
        path.write_text("<labwc_config><core><allowTearing>fullscreenForced</allowTearing></core></labwc_config>")
        labwc = FakeLabwc()
        self.addCleanup(labwc.close)
        env = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_LABWC_CONFIG": temp.name,
                                      "WFDE_HELPER": helper(), "LABWC_PID": labwc.pid, "WAYLAND_DISPLAY": ""})
        env.start()
        self.addCleanup(env.stop)
        row = display.tearing_mode_row(Mock())
        modes = [m for m, _ in display.TEARING_MODES]
        self.assertEqual(row.get_selected(), modes.index("fullscreenForced"))
        row.set_selected(modes.index("fullscreen"))
        self.assertEqual(ET.parse(path).getroot().findtext("core/allowTearing"), "fullscreen")
        row.set_selected(modes.index("no"))
        self.assertIsNone(ET.parse(path).getroot().find("core/allowTearing"))


if __name__ == "__main__":
    unittest.main()
