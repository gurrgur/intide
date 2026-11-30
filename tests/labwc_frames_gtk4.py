"""GTK4 checks for native labwc frame and Alt+Tab settings."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import gi
gi.require_version('Gtk', '4.0')
gi.require_version('Adw', '1')
from gi.repository import Adw, Gtk

from wfde.common.labwc_config import LabwcConfig
from wfde.settings import widgets as W
from wfde.settings.pages import personalization, system


def descendants(widget):
    yield widget
    child = widget.get_first_child()
    while child:
        yield from descendants(child)
        child = child.get_next_sibling()


class NativeFrameSettingsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Adw.init()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        (self.directory / 'rc.xml').write_text('<labwc_config><keyboard><default/></keyboard></labwc_config>')
        self.env = patch.dict(os.environ, {'WFDE_COMPOSITOR': 'labwc',
                                         'WFDE_LABWC_CONFIG': str(self.directory)})
        self.env.start()
        self.addCleanup(self.env.stop)
        self.reload = patch('wfde.common.labwc_config.reconfigure').start()
        self.addCleanup(patch.stopall)
        ini = LabwcConfig()
        ini.initialize_preferences()
        ini.save(reload_compositor=False)

    def test_native_switcher_and_frames_navigation(self):
        page = system.multitasking()
        combo = next(w for w in descendants(page) if isinstance(w, Adw.ComboRow))
        self.assertEqual(combo.get_selected(), 0)
        combo.set_selected(1)
        self.assertEqual(LabwcConfig().get('labwc', 'switcher_style'), 'classic')
        self.reload.assert_called_once()
        frames = personalization.themes()
        titles = {w.get_title() for w in descendants(frames) if isinstance(w, Adw.ActionRow)}
        # Square frames, client-decorated apps shown as drawn: no outline or radius controls.
        self.assertNotIn('Outline-only apps', titles)
        self.assertNotIn('Corner radius (px)', titles)
        self.assertIn('Border width (px)', titles)

    def test_existing_switcher_without_style_shows_native_classic_default(self):
        (self.directory / 'rc.xml').write_text('<labwc_config><windowSwitcher/></labwc_config>')
        page = system.multitasking()
        combo = next(w for w in descendants(page) if isinstance(w, Adw.ComboRow))
        self.assertEqual(combo.get_selected(), 1)
        self.reload.assert_not_called()


if __name__ == '__main__':
    unittest.main()
