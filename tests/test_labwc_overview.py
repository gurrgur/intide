"""Overview options through the intide-helper editor: temporary files, no desktop.
Default shortcut installation is tested in Rust (labwc_config.rs)."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from intide.common.labwc_config import LabwcConfig
from tests.labwc_support import helper

DEFAULTS = {"enabled": "true", "include_minimized": "true", "middle_click_close": "true",
            "fingers": "3", "invert": "false", "workspace_swipe": "true"}


class OverviewConfigTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.rc = self.directory / 'rc.xml'
        self.rc.write_text('<labwc_config><keyboard><keybind key="A-Tab"><action name="NextWindow"/></keybind>'
                           '</keyboard><windowSwitcher preview="yes"/></labwc_config>')
        env = patch.dict(os.environ, {"INTIDE_HELPER": helper()})
        env.start()
        self.addCleanup(env.stop)

    def config(self, supported=True):
        return LabwcConfig(self.directory, overview_available=supported)

    def test_six_fields_validate_and_roundtrip(self):
        config = self.config()
        for key, value in DEFAULTS.items():
            self.assertTrue(config.supports('overview', key))
            config.set('overview', key, value)
        config.save(reload_compositor=False)
        for key, value in DEFAULTS.items():
            self.assertEqual(self.config().get('overview', key), value)
        for key in ('duration', 'threshold', 'corner_radius', 'swipe_distance'):
            self.assertFalse(config.supports('overview', key))
        for value in ('1', '6', '3.5', 'nan', '-2', 'three'):
            with self.subTest(value=value), self.assertRaises(ValueError):
                config.set('overview', 'fingers', value)
        for key in set(DEFAULTS) - {'fingers'}:
            with self.assertRaises(ValueError):
                config.set('overview', key, 'maybe')
        self.assertFalse(self.config(False).supports('overview', 'enabled'))
        with self.assertRaises(NotImplementedError):
            self.config(False).set('overview', 'invert', 'yes')

    def test_stale_editor_does_not_write(self):
        config = self.config()
        config.set('overview', 'invert', 'true')
        self.rc.write_text('<labwc_config><!-- concurrent edit --></labwc_config>')
        with self.assertRaises(OSError):
            config.save(reload_compositor=False)
        self.assertEqual(self.rc.read_text(), '<labwc_config><!-- concurrent edit --></labwc_config>')


if __name__ == '__main__':
    unittest.main()
