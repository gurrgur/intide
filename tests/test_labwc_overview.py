"""Overview config and opt-in import tests: temporary files, no desktop or signals."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from wfde.common.labwc_config import LabwcConfig, OVERVIEW_FIELDS, OVERVIEW_DEFAULTS
from wfde.common.overview_import import import_overview, translate_binding


class OverviewConfigTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.rc = self.directory / 'rc.xml'
        self.rc.write_text('<labwc_config><keyboard><keybind key="A-Tab"><action name="NextWindow"/></keybind>'
                           '</keyboard><windowSwitcher preview="yes"/></labwc_config>')
        self.source = self.directory / 'wayfire.ini'
        self.source.write_text('[overview]\ninclude_minimized=false\nmiddle_click_close=no\nfingers=4\n'
                               'invert=yes\nworkspace_swipe=false\nenabled=yes\n'
                               'toggle=<super> KEY_W | <super> KEY_TAB\nthreshold=0.9\n')
        self.original_source = self.source.read_bytes()

    def config(self, supported=True):
        return LabwcConfig(self.directory, overview_available=supported)

    def test_six_fields_validate_and_roundtrip(self):
        config = self.config()
        for key, value in OVERVIEW_DEFAULTS.items():
            self.assertTrue(config.supports('overview', key))
            config.set('overview', key, value)
        config.save(reload_compositor=False)
        for key, value in OVERVIEW_DEFAULTS.items():
            self.assertEqual(self.config().get('overview', key), value)
        for key in ('duration', 'threshold', 'corner_radius', 'swipe_distance'):
            self.assertFalse(config.supports('overview', key))
        for value in ('1', '6', '3.5', 'nan', '-2', 'three'):
            with self.subTest(value=value), self.assertRaises(ValueError):
                config.set('overview', 'fingers', value)
        for key in set(OVERVIEW_FIELDS) - {'fingers'}:
            with self.assertRaises(ValueError):
                config.set('overview', key, 'maybe')
        self.assertFalse(self.config(False).supports('overview', 'enabled'))
        with self.assertRaises(NotImplementedError):
            self.config(False).set('overview', 'invert', 'yes')

    def test_defaults_only_after_negotiation_once_preserve_later_edits(self):
        original = self.rc.read_bytes()
        config = self.config(False)
        config.initialize_overview()
        config.save(reload_compositor=False)
        self.assertEqual(self.rc.read_bytes(), original)
        config = self.config()
        config.initialize_overview()
        config.save(reload_compositor=False)
        root = ET.parse(self.rc).getroot()
        self.assertEqual([b.get('key') for b in root.findall('keyboard/keybind')], ['A-Tab', 'W-w', 'W-Tab'])
        self.assertEqual(root.find('windowSwitcher').get('preview'), 'yes')
        # An explicit removal/change after initialization must survive repeated login.
        self.assertIsNone(root.find('core/overview'))
        text = self.rc.read_text().replace('<keybind key="W-w"><action name="ToggleOverview" /></keybind>', '')
        self.rc.write_text(text)
        edited = self.rc.read_bytes()
        config = self.config()
        config.initialize_overview()
        config.save(reload_compositor=False)
        self.assertEqual(self.rc.read_bytes(), edited)

    def test_defaults_preserve_custom_binding_and_existing_values(self):
        self.rc.write_text('<labwc_config><core><overview><fingers>5</fingers></overview></core>'
                           '<keyboard><keybind key="w-W"><action name="Execute" command="custom"/></keybind>'
                           '</keyboard></labwc_config>')
        config = self.config()
        config.initialize_overview()
        self.assertEqual(config.get('overview', 'fingers'), '5')
        self.assertEqual(len(config.root.findall('keyboard/keybind')), 2)
        self.assertIsNotNone(config.root.find("keyboard/keybind[@key='w-W']/action[@command='custom']"))
        self.rc.write_text('<labwc_config><keyboard><keybind key="C-o"><action name="ToggleOverview"/>'
                           '</keybind></keyboard></labwc_config>')
        config = self.config()
        config.initialize_overview()
        self.assertEqual(len(config.root.findall('keyboard/keybind')), 1)

    def test_import_backup_source_preserved_unsupported_and_idempotent(self):
        original = self.rc.read_bytes()
        report = import_overview(self.source, self.directory, capability=True)
        self.assertEqual(Path(report['backup']).read_bytes(), original)
        self.assertEqual(Path(report['backup']).stat().st_mode & 0o777, 0o600)
        self.assertIn('threshold', report['unsupported'])
        self.assertEqual(len(report['applied']), 8)
        self.assertEqual(self.config().get('overview', 'fingers'), '4')
        self.assertEqual(self.source.read_bytes(), self.original_source)
        imported = self.rc.read_bytes()
        again = import_overview(self.source, self.directory, capability=True)
        self.assertEqual(again['applied'], [])
        self.assertIsNone(again['backup'])
        self.assertEqual(self.rc.read_bytes(), imported)
        self.assertEqual(len(list(self.directory.glob('*.bak'))), 1)

    def test_import_after_runtime_initialization_replaces_only_generated_defaults(self):
        config = self.config()
        config.initialize_overview()
        config.save(reload_compositor=False)
        self.source.write_text('[overview]\ninclude_minimized=false\ntoggle=<super> KEY_O\n')
        report = import_overview(self.source, self.directory, capability=True)
        self.assertIn('include_minimized', report['applied'])
        self.assertIn('toggle:<super> KEY_O', report['applied'])
        self.assertNotIn('key="W-w"', self.rc.read_text())
        self.assertNotIn('key="W-Tab"', self.rc.read_text())
        self.assertIn('key="W-o"', self.rc.read_text())
        config = self.config()
        config.initialize_overview()
        self.assertFalse(config.dirty)
        self.assertEqual(self.config().get('overview', 'include_minimized'), 'false')

    def test_import_generated_binding_user_edit_and_collision_survive(self):
        config = self.config()
        config.initialize_overview()
        config.save(reload_compositor=False)
        self.rc.write_text(self.rc.read_text().replace('name="ToggleOverview"', 'name="Execute" command="custom"', 1))
        self.source.write_text('[overview]\ntoggle=<super> KEY_W\n')
        original = self.rc.read_bytes()
        report = import_overview(self.source, self.directory, capability=True)
        self.assertIn('toggle:<super> KEY_W', report['unsupported'])
        self.assertEqual(self.rc.read_bytes(), original)
        self.assertIsNone(report['backup'])

    def test_import_disabled_toggle_preserved_across_initialization(self):
        self.source.write_text('[overview]\ntoggle=none\n')
        import_overview(self.source, self.directory, capability=True)
        config = self.config()
        config.initialize_overview()
        self.assertIsNone(config.root.find("keyboard/keybind/action[@name='ToggleOverview']"))
        original = self.rc.read_bytes()
        report = import_overview(self.source, self.directory, capability=True)
        self.assertEqual(report['applied'], [])
        self.assertEqual(self.rc.read_bytes(), original)

    def test_import_conflicts_preserve_destination_and_report(self):
        self.rc.write_text('<labwc_config><!-- custom --><core><overview><invert>no</invert></overview></core>'
                           '<keyboard><keybind key="W-w"><action name="Execute" command="mine"/></keybind>'
                           '<keybind key="A-Tab"><action name="NextWindow"/></keybind></keyboard></labwc_config>')
        report = import_overview(self.source, self.directory, capability=True)
        self.assertIn('invert', report['preserved'])
        self.assertIn('toggle:<super> KEY_W', report['unsupported'])
        self.assertEqual(self.config().get('overview', 'invert'), 'false')
        self.assertIn('command="mine"', self.rc.read_text())
        self.assertIn('<!-- custom -->', self.rc.read_text())
        self.assertIn('NextWindow', self.rc.read_text())

    def test_existing_custom_toggle_is_preserved(self):
        self.rc.write_text('<labwc_config><keyboard><keybind key="C-q"><action name="ToggleOverview"/>'
                           '</keybind></keyboard></labwc_config>')
        report = import_overview(self.source, self.directory, capability=True)
        self.assertIn('toggle', report['preserved'])
        self.assertEqual(len(ET.parse(self.rc).findall('keyboard/keybind')), 1)

    def test_import_without_capability_or_dry_run_does_not_write(self):
        original = self.rc.read_bytes()
        for supported, dry_run in ((False, False), (True, True)):
            report = import_overview(self.source, self.directory, capability=supported, dry_run=dry_run)
            self.assertTrue(report['unsupported'])
            self.assertIsNone(report['backup'])
            self.assertEqual(self.rc.read_bytes(), original)
            self.assertEqual(self.source.read_bytes(), self.original_source)
            self.assertEqual(list(self.directory.glob('*.bak')), [])

    def test_import_cli_reports_conflicts_with_nonzero_exit(self):
        from wfde.common.overview_import import main
        import io
        self.rc.write_text('<labwc_config><keyboard><keybind key="W-w"><action name="Execute" command="mine"/>'
                           '</keybind></keyboard></labwc_config>')
        self.source.write_text('[overview]\ntoggle=<super> KEY_W\n')
        original = self.rc.read_bytes()
        with patch('wfde.common.overview.available', return_value=True), \
                patch('sys.stdout', new_callable=io.StringIO) as output:
            status = main([str(self.source), '--destination', str(self.directory)])
        self.assertEqual(status, 2)
        self.assertIn('destination key already bound', output.getvalue())
        self.assertEqual(self.rc.read_bytes(), original)

    def test_import_invalid_values_partial_binding_and_no_signal(self):
        self.source.write_text('[overview]\nfingers=6\ninvert=invalid\n'
                               'toggle=<super> BTN_LEFT | <ctrl> <alt> KEY_F2\n')
        original = self.rc.read_bytes()
        with patch('wfde.common.labwc_config.reconfigure') as reload:
            report = import_overview(self.source, self.directory, capability=True)
        reload.assert_not_called()
        self.assertEqual(set(report['unsupported']), {'fingers', 'invert', 'toggle:<super> BTN_LEFT',
                                                      'toggle:<ctrl> <alt> KEY_F2'})
        self.assertEqual(report['unsupported']['toggle:<ctrl> <alt> KEY_F2'],
                         'not applied: other activators unsupported')
        self.assertEqual(report['applied'], [])
        self.assertIsNone(report['backup'])
        self.assertEqual(self.rc.read_bytes(), original)

    def test_import_symlink_destination_and_backup_conflict_fail_closed(self):
        original = self.rc.read_bytes()
        real = self.directory / 'real.xml'
        self.rc.rename(real)
        self.rc.symlink_to(real)
        with self.assertRaises(ValueError):
            import_overview(self.source, self.directory, capability=True)
        self.rc.unlink()
        real.rename(self.rc)
        import hashlib
        digest = hashlib.sha256(original).hexdigest()[:16]
        backup = self.directory / ('rc.xml.overview-' + digest + '.bak')
        backup.write_text('other backup')
        with self.assertRaises(OSError):
            import_overview(self.source, self.directory, capability=True)
        self.assertEqual(self.rc.read_bytes(), original)
        self.assertEqual(backup.read_text(), 'other backup')

    def test_stale_editor_and_invalid_xml_do_not_write(self):
        config = self.config()
        config.set('overview', 'invert', 'true')
        self.rc.write_text('<labwc_config><!-- concurrent edit --></labwc_config>')
        with self.assertRaises(OSError):
            config.save(reload_compositor=False)
        self.rc.write_text('<broken')
        with self.assertRaises(ValueError):
            import_overview(self.source, self.directory, capability=True)
        self.assertEqual(list(self.directory.glob('*.bak')), [])

    def test_binding_parser_rejects_unmapped_input(self):
        self.assertEqual(translate_binding('<super> KEY_TAB'), 'W-Tab')
        self.assertEqual(translate_binding('<ctrl> <shift> KEY_A'), 'C-S-a')
        for text in ('<hyper> KEY_W', '<super> BTN_LEFT', '<super> KEY_UNKNOWN',
                     '<super> <super> KEY_W', 'KEY_W trailing'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                translate_binding(text)


if __name__ == '__main__':
    unittest.main()
