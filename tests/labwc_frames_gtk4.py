"""GTK4 checks for native labwc outline selection and Alt+Tab settings."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import gi
gi.require_version('Gtk', '4.0')
gi.require_version('Adw', '1')
from gi.repository import Adw, Gtk

import subprocess

from wfde.common.labwc_config import LabwcConfig
from tests.labwc_support import FakeLabwc, helper
from wfde.common.view_rules import labwc_exact
from wfde.settings import widgets as W
from wfde.settings.pages import outline, personalization, system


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
        self.labwc = FakeLabwc()
        self.addCleanup(self.labwc.close)
        self.env = patch.dict(os.environ, {'WFDE_COMPOSITOR': 'labwc', 'WFDE_LABWC_CONFIG': str(self.directory),
                                         'WFDE_HELPER': helper(), 'LABWC_PID': self.labwc.pid,
                                         'GSETTINGS_BACKEND': 'memory', 'WAYLAND_DISPLAY': ''})
        self.env.start()
        self.addCleanup(self.env.stop)
        self.addCleanup(patch.stopall)
        subprocess.run([helper(), 'theme-init-labwc'], check=True)

    def combo(self, widget, title):
        return next(w for w in descendants(widget) if isinstance(w, Adw.ComboRow) and w.get_title() == title)

    def rule_row(self, page, subtitle_start):
        return next(w for w in descendants(page) if isinstance(w, Adw.ExpanderRow)
                    and (w.get_subtitle() or '').startswith(subtitle_start))

    def rule(self, pattern):
        return next(r for r in LabwcConfig().app_rules() if r['identifier'] == pattern)

    def test_app_rule_add_edit_remove_and_no_picker(self):
        with patch.object(outline.Wayfire, 'get', side_effect=AssertionError('no fake picker or window identity')):
            page = outline.build()
        controls = list(descendants(page))
        self.assertFalse(any(isinstance(w, Gtk.Button) and w.get_label() == 'Pick' for w in controls))
        entry = next(w for w in controls if isinstance(w, Adw.EntryRow))
        match = self.combo(page, 'Match')
        identifier = 'my.app[1]?*'
        entry.set_text(identifier)
        entry.emit('apply')
        pattern = labwc_exact(identifier)
        self.assertEqual(self.rule(pattern), {'identifier': pattern, 'frame': 'default',
                                              'titlebar': 'default', 'vrr': 'default'})
        row = self.rule_row(page, pattern)
        self.assertTrue(row.get_expanded())
        self.combo(row, 'Window frame').set_selected(2)
        self.assertEqual(self.rule(pattern)['frame'], 'no-titlebar')
        row = self.rule_row(page, pattern)
        self.combo(row, 'Title bar color').set_selected(2)
        row = self.rule_row(page, pattern)
        self.combo(row, 'Variable refresh rate in fullscreen').set_selected(1)
        self.assertEqual(self.rule(pattern), {'identifier': pattern, 'frame': 'no-titlebar',
                                              'titlebar': 'dark', 'vrr': 'never'})
        match.set_selected(1)
        entry.set_text('my.webapp-*')
        entry.emit('apply')
        self.assertEqual(self.rule('my.webapp-*')['frame'], 'default')
        row = self.rule_row(page, pattern)
        remove = next(w for w in descendants(row) if isinstance(w, Gtk.Button) and w.get_tooltip_text() == 'Remove rule')
        remove.emit('clicked')
        self.assertNotIn(pattern, [r['identifier'] for r in LabwcConfig().app_rules()])
        self.assertEqual(self.labwc.hups(), 6)

    def test_app_rule_failure_is_explicit_and_restores_choice(self):
        page = outline.build()
        row = next(w for w in descendants(page) if isinstance(w, Adw.ExpanderRow))
        frame = self.combo(row, 'Window frame')
        self.assertEqual(frame.get_selected(), 1)  # default patterns are outline only
        original = (self.directory / 'rc.xml').read_bytes()
        self.directory.chmod(0o555)  # no temporary file can be created
        try:
            with patch.object(W, 'toast') as toast:
                frame.set_selected(0)
        finally:
            self.directory.chmod(0o755)
        row = next(w for w in descendants(page) if isinstance(w, Adw.ExpanderRow))
        self.assertEqual(self.combo(row, 'Window frame').get_selected(), 1)
        self.assertEqual(toast.call_count, 1)
        self.assertIn('Could not save', toast.call_args.args[1])
        self.assertEqual((self.directory / 'rc.xml').read_bytes(), original)
        self.assertEqual(self.labwc.hups(), 0)

    def test_invalid_glob_and_duplicate_do_not_save(self):
        page = outline.build()
        entry = next(w for w in descendants(page) if isinstance(w, Adw.EntryRow))
        self.combo(page, 'Match').set_selected(1)
        with patch.object(W, 'toast') as toast:
            entry.set_text('bad[glob')
            entry.emit('apply')
            entry.set_text('CHROMIUM')
            entry.emit('apply')
        self.assertEqual(toast.call_count, 2)
        self.assertEqual(self.labwc.hups(), 0)

    def test_native_switcher_and_frames_navigation(self):
        page = system.multitasking()
        combo = next(w for w in descendants(page) if isinstance(w, Adw.ComboRow))
        self.assertEqual(combo.get_selected(), 0)
        combo.set_selected(1)
        self.assertEqual(LabwcConfig().get('labwc', 'switcher_style'), 'classic')
        self.assertEqual(self.labwc.hups(), 1)
        frames = personalization.themes()
        titles = {w.get_title() for w in descendants(frames) if isinstance(w, Adw.ActionRow)}
        self.assertIn('App rules', titles)
        self.assertIn('Corner radius (px)', titles)
        for title in ('Border width (px)', 'Window shadows'):
            self.assertNotIn(title, titles)

    def test_title_font_follows_interface_or_custom(self):
        class FakeConfig:
            def __init__(self):
                self.values = {'appearance.title_font_follow': True, 'appearance.title_font': ''}
                self.watchers = []

            def lookup(self, key, default=None):
                return self.values.get(key, default)

            def set(self, key, value):
                self.values[key] = value
                for cb in list(self.watchers):
                    cb(self, key)

            def connect(self, signal, cb):
                self.watchers.append(cb)

        cfg = FakeConfig()
        with patch('wfde.settings.widgets.Config.get', return_value=cfg), \
                patch('wfde.common.config.Config.get', return_value=cfg), \
                patch.object(personalization.theme, '_settings') as settings:
            settings.return_value.get_string.return_value = 'Roboto 9'
            frames = personalization.themes()
            rows = {w.get_title(): w for w in descendants(frames) if isinstance(w, Adw.ActionRow)}
            follow, font = rows['Use interface font for title bars'], rows['Title bar font']
            self.assertTrue(follow.get_active())
            self.assertFalse(font.get_sensitive())
            button = next(w for w in descendants(font) if isinstance(w, Gtk.FontDialogButton))
            self.assertEqual(button.get_font_desc().to_string(), 'Roboto 9')
            follow.set_active(False)
            self.assertFalse(cfg.values['appearance.title_font_follow'])
            self.assertEqual(cfg.values['appearance.title_font'], 'Roboto 9')
            self.assertTrue(font.get_sensitive())
            from gi.repository import Pango
            button.set_font_desc(Pango.FontDescription.from_string('Inter Bold Italic 11'))
            self.assertEqual(cfg.values['appearance.title_font'], 'Inter Bold Italic 11')

    def test_existing_switcher_without_style_shows_native_classic_default(self):
        (self.directory / 'rc.xml').write_text('<labwc_config><windowSwitcher/></labwc_config>')
        page = system.multitasking()
        combo = next(w for w in descendants(page) if isinstance(w, Adw.ComboRow))
        self.assertEqual(combo.get_selected(), 1)
        self.assertEqual(self.labwc.hups(), 0)


if __name__ == '__main__':
    unittest.main()
