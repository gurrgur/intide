"""GTK4 checks for the Pen & tablet settings page on a temporary labwc profile."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

import gi
gi.require_version('Gtk', '4.0')
gi.require_version('Adw', '1')
from gi.repository import Adw, GLib, Gtk

from tests.labwc_support import FakeLabwc, helper
from wfde.settings.pages import tablets as page_module

MOVINK = {"name": "Wacom Movink 13 Pen", "touch": "Wacom Movink 13 Finger", "pad": "Wacom Movink 13 Pad",
          "serial": "4EH01H1000229", "width_mm": 293, "height_mm": 165}
INTUOS = {"name": "Intuos S Pen", "touch": None, "pad": None, "serial": "", "width_mm": 152, "height_mm": 95}
OUTPUTS = [{"name": "eDP-1", "make": "BOE", "model": "NE135", "description": "BOE NE135 (eDP-1)"},
           {"name": "DP-2", "make": "Wacom Tech", "model": "Wacom DTH135",
            "description": "Wacom Tech Wacom DTH135 4EH01H1000229 (DP-2)"}]
IDENTITY = "Wacom Tech Wacom DTH135 4EH01H1000229"


def descendants(widget):
    yield widget
    child = widget.get_first_child()
    while child:
        yield from descendants(child)
        child = child.get_next_sibling()


def pump(ms=0):
    if ms:
        done = []
        GLib.timeout_add(ms, lambda: done.append(1))
        while not done:
            GLib.MainContext.default().iteration(True)
    while GLib.MainContext.default().iteration(False):
        pass


class TabletPageTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Adw.init()

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'rc.xml'
        self.path.write_text('<labwc_config><tablet><map button="Tip" to="Left"/></tablet></labwc_config>')
        labwc = FakeLabwc()
        self.addCleanup(labwc.close)
        env = patch.dict(os.environ, {'WFDE_COMPOSITOR': 'labwc', 'WFDE_LABWC_CONFIG': temp.name,
                                      'WFDE_HELPER': helper(), 'LABWC_PID': labwc.pid,
                                      'GSETTINGS_BACKEND': 'memory', 'WAYLAND_DISPLAY': ''})
        env.start()
        self.addCleanup(env.stop)
        self.addCleanup(patch.stopall)
        patch.object(page_module, '_outputs', lambda: OUTPUTS).start()
        self.devices = [MOVINK]
        patch.object(page_module.T, 'devices', lambda: list(self.devices)).start()

    def build(self):
        page = page_module.build()
        window = Gtk.Window(child=page)
        self.addCleanup(window.destroy)
        return page

    def group(self, page, title):
        return next(w for w in descendants(page) if isinstance(w, Adw.PreferencesGroup) and w.get_title() == title)

    def row(self, widget, cls, title):
        return next(w for w in descendants(widget) if isinstance(w, cls) and w.get_title() == title)

    def saved(self):
        root = ET.parse(self.path).getroot()
        return root, root.find('tablet/device')

    def test_pen_display_suggests_its_own_screen_and_touch_follows(self):
        page = self.build()
        g = self.group(page, 'Wacom Movink 13')
        self.assertEqual(g.get_description(), 'Pen display · 293 × 165 mm')
        hint = self.row(g, Adw.ActionRow, 'This pen display spans every display')
        button = next(w for w in descendants(hint) if isinstance(w, Gtk.Button) and w.get_label() == 'Map')
        button.emit('clicked')
        root, device = self.saved()
        self.assertEqual(device.get('name'), 'Wacom Movink 13 Pen')
        self.assertEqual(device.get('mapToOutput'), IDENTITY)
        touch = root.find('touch')
        self.assertEqual((touch.get('deviceName'), touch.get('mapToOutput')), ('Wacom Movink 13 Finger', IDENTITY))
        self.assertIsNotNone(root.find('tablet/map'), 'global button maps stay')
        # Reopened, the display is selected and the hint is gone.
        page = self.build()
        display = self.row(page, Adw.ComboRow, 'Map to display')
        self.assertIn('this pen display', display.get_model().get_string(display.get_selected()))
        self.assertFalse(any(isinstance(w, Adw.ActionRow) and w.get_title() == 'This pen display spans every display'
                             for w in descendants(page)))

    def test_orientation_pressure_and_reset(self):
        page = self.build()
        self.row(page, Adw.ComboRow, 'Orientation').set_selected(2)
        self.assertEqual(self.saved()[1].get('rotate'), '180')
        threshold = self.row(page, Adw.ActionRow, 'Pressure threshold').scale
        threshold.set_value(0.1)
        self.assertIsNone(self.saved()[1].get('minPressure'), 'waits for the slider to rest')
        pump(500)
        self.assertEqual(self.saved()[1].get('minPressure'), '0.1')
        mode = self.row(page, Adw.ComboRow, 'Pen mode')
        speed = self.row(page, Adw.ActionRow, 'Mouse mode speed')
        self.assertFalse(speed.get_visible())
        mode.set_selected(1)
        self.assertTrue(speed.get_visible())
        self.assertEqual(self.saved()[1].get('motion'), 'relative')
        page = self.build()
        reset = next(w for w in descendants(page) if isinstance(w, Adw.PreferencesRow)
                     and w.get_title() == 'Reset to defaults')
        reset.emit('activated')
        root, device = self.saved()
        self.assertIsNone(device)
        self.assertIsNone(root.find('touch'))

    def test_graphics_tablet_and_disconnected_entries(self):
        self.path.write_text('<labwc_config><tablet><device name="Old Pen" rotate="90"/></tablet></labwc_config>')
        self.devices = [INTUOS]
        page = self.build()
        self.assertEqual(self.group(page, 'Intuos S').get_description(), 'Graphics tablet · 152 × 95 mm')
        stale = self.group(page, 'Disconnected tablets')
        forget = next(w for w in descendants(stale) if isinstance(w, Gtk.Button) and w.get_label() == 'Forget')
        forget.emit('clicked')
        self.assertIsNone(self.saved()[1])

    def test_return_pointer_switch(self):
        page = self.build()
        switch = self.row(page, Adw.SwitchRow, 'Touchpad and mouse return to their pointer position')
        self.assertTrue(switch.get_active(), 'on by default')
        switch.set_active(False)
        root = ET.parse(self.path).getroot()
        self.assertEqual(root.findtext('core/returnPointer'), 'no')
        self.assertIsNotNone(root.find('tablet/map'), 'other settings stay')

    def test_no_tablet(self):
        self.devices = []
        page = self.build()
        self.assertTrue(any(isinstance(w, Adw.PreferencesGroup)
                            and w.get_description() == 'No graphics tablet or pen display is connected.'
                            for w in descendants(page)))


if __name__ == '__main__':
    unittest.main()
