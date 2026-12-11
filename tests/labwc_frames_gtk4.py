"""GTK4 checks for native labwc outline selection and Alt+Tab settings."""
import os
from pathlib import Path
import tempfile
import xml.etree.ElementTree as ET
import unittest
from unittest.mock import patch

import gi
gi.require_version('Gtk', '4.0')
gi.require_version('Adw', '1')
from gi.repository import Adw, GLib, Gtk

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

    def build(self):
        """The App rules page inside a NavigationView, as in Settings."""
        page = outline.build()
        self.nav = Adw.NavigationView()
        self.nav.add(Adw.NavigationPage(title='App rules', child=page))
        return page

    def open_rule(self, page, text):
        """Open the rule whose list row has this title or subtitle start; its page."""
        row = next(w for w in descendants(page) if isinstance(w, Adw.ActionRow) and w.get_activatable()
                   and ((w.get_subtitle() or '').startswith(text) or w.get_title() == text))
        row.emit('activated')
        return self.nav.get_visible_page()

    def add(self, page, text, pattern=False):
        """Add a rule with the app ID dialog; the dialog."""
        dialogs, original = [], outline.add_dialog
        with patch.object(outline, 'add_dialog', lambda *a: dialogs.append(original(*a))), \
                patch.object(outline.Adw.Dialog, 'present'):
            page.activate_action('rules.enter', None)
        dialog, = dialogs
        self.combo(dialog.get_child(), 'Match').set_selected(1 if pattern else 0)
        entry = next(w for w in descendants(dialog.get_child()) if isinstance(w, Adw.EntryRow))
        entry.set_text(text)
        entry.emit('entry-activated')
        return dialog

    def dialog_error(self, dialog):
        label = next(w for w in descendants(dialog.get_child()) if isinstance(w, Gtk.Label) and w.has_css_class('error'))
        return label.get_text() if label.get_visible() else None

    def rule(self, pattern):
        return next(r for r in LabwcConfig().app_rules() if r['identifier'] == pattern)

    def test_app_rule_add_edit_remove(self):
        with patch.object(outline.Wayfire, 'get', side_effect=AssertionError('windows are listed only on demand')):
            page = self.build()
        identifier = 'my.app[1]?*'
        self.assertIsNone(self.dialog_error(self.add(page, identifier)))
        pattern = labwc_exact(identifier)
        self.assertEqual(self.rule(pattern), {'identifier': pattern, 'frame': 'default',
                                              'titlebar': 'default', 'vrr': 'default', 'tearing': 'default',
                                              'touchpad_scroll': 1.0, 'outline_radius': None})
        rule = self.nav.get_visible_page()  # adding opens the new rule
        self.assertEqual(rule.get_title(), identifier)
        self.combo(rule, 'Window frame').set_selected(2)
        self.assertEqual(self.rule(pattern)['frame'], 'no-titlebar')
        self.combo(rule, 'Title bar color').set_selected(2)
        self.combo(rule, 'Variable refresh rate in fullscreen').set_selected(1)
        self.combo(rule, 'Allow tearing').set_selected(3)
        self.assertEqual(self.rule(pattern), {'identifier': pattern, 'frame': 'no-titlebar',
                                              'titlebar': 'dark', 'vrr': 'never', 'tearing': 'always',
                                              'touchpad_scroll': 1.0, 'outline_radius': None})
        # The list row sums up the rule.
        row = next(w for w in descendants(page) if isinstance(w, Adw.ActionRow) and w.get_title() == identifier)
        self.assertTrue(row.get_subtitle().endswith('No titlebar · Dark · Off · Always'))
        self.nav.pop()
        self.add(page, 'my.webapp-*', pattern=True)
        self.assertEqual(self.rule('my.webapp-*')['frame'], 'default')
        patterns = row.get_ancestor(Adw.PreferencesGroup)
        self.assertNotEqual(patterns, next(w for w in descendants(page) if isinstance(w, Adw.ActionRow)
                                           and w.get_title() == 'my.webapp-*').get_ancestor(Adw.PreferencesGroup))
        self.nav.pop()
        rule = self.open_rule(page, identifier)
        remove = next(w for w in descendants(rule) if isinstance(w, Gtk.Button) and w.get_label() == 'Remove Rule')
        remove.emit('clicked')
        self.assertNotIn(pattern, [r['identifier'] for r in LabwcConfig().app_rules()])
        self.assertEqual(self.nav.get_visible_page().get_title(), 'App rules')
        self.assertFalse(any(isinstance(w, Adw.ActionRow) and w.get_title() == identifier for w in descendants(page)))
        self.assertEqual(self.labwc.hups(), 7)

    def test_filter_hides_rules_and_empty_groups(self):
        page = self.build()
        self.add(page, 'filter.me')
        search = next(w for w in descendants(page) if isinstance(w, Gtk.SearchEntry))
        rows = lambda: {w.get_title() for w in descendants(page)  # noqa: E731
                        if isinstance(w, Adw.ActionRow) and w.get_activatable() and w.get_visible()
                        and w.get_ancestor(Adw.PreferencesGroup).get_visible()}
        self.assertIn('filter.me', rows())
        self.assertIn('*chrome-*', rows())
        search.set_text('FILTER')
        search.emit('search-changed')
        self.assertEqual(rows(), {'filter.me'})
        search.set_text('nothing matches')
        search.emit('search-changed')
        self.assertEqual(rows(), set())
        self.assertTrue(any(isinstance(w, Adw.ActionRow) and w.get_title() == 'No matching rules' and w.get_visible()
                            for w in descendants(page)))

    def test_touchpad_scroll_speed_saves_hundredths_after_pause(self):
        page = self.build()
        self.add(page, 'slow.app')
        rule = self.nav.get_visible_page()
        spin = next(w for w in descendants(rule) if isinstance(w, Adw.SpinRow) and w.get_title() == 'Touchpad scroll speed')
        self.assertEqual(spin.get_value(), 1.0)
        hups = self.labwc.hups()
        spin.set_value(0.9)
        spin.set_value(0.05)
        self.assertEqual(self.rule('slow.app')['touchpad_scroll'], 1.0)  # not yet
        context = GLib.MainContext.default()
        deadline = GLib.get_monotonic_time() + 2_000_000
        while self.rule('slow.app')['touchpad_scroll'] != 0.05 and GLib.get_monotonic_time() < deadline:
            context.iteration(False)
        self.assertEqual(self.rule('slow.app')['touchpad_scroll'], 0.05)
        self.assertEqual(self.labwc.hups(), hups + 1)  # one save for both steps
        row = next(w for w in descendants(page) if isinstance(w, Adw.ActionRow) and w.get_title() == 'slow.app')
        self.assertIn('Touchpad scroll ×0.05', row.get_subtitle())

    def test_outline_radius_is_the_themes_until_switched_on(self):
        page = self.build()
        self.add(page, 'round.app')
        rule = self.nav.get_visible_page()
        row = next(w for w in descendants(rule) if isinstance(w, Adw.ExpanderRow))
        spin = next(w for w in descendants(row) if isinstance(w, Adw.SpinRow))
        self.assertFalse(row.get_enable_expansion())
        self.assertEqual(spin.get_value(), LabwcConfig().get('labwc', 'corner_radius', 8))
        hups = self.labwc.hups()
        row.set_enable_expansion(True)
        self.assertEqual(self.rule('round.app')['outline_radius'], spin.get_value())
        spin.set_value(12)
        context = GLib.MainContext.default()
        deadline = GLib.get_monotonic_time() + 2_000_000
        while self.rule('round.app')['outline_radius'] != 12 and GLib.get_monotonic_time() < deadline:
            context.iteration(False)
        self.assertEqual(self.rule('round.app')['outline_radius'], 12)
        self.assertTrue(any(isinstance(w, Adw.ActionRow) and 'Corner radius 12 px' in (w.get_subtitle() or '')
                            for w in descendants(page)))
        row.set_enable_expansion(False)
        self.assertIsNone(self.rule('round.app')['outline_radius'])
        self.assertEqual(self.labwc.hups(), hups + 3)

    def choose(self, page, views, trigger):
        """Open the window chooser with fake windows and pick the first app."""
        with patch.object(outline.Wayfire, 'get') as get, patch.object(outline.Adw.Dialog, 'present'):
            get.return_value.list_views.return_value = views
            trigger()
        dialogs = [d for d in self.dialogs]
        self.assertEqual(len(dialogs), 1)
        # Unpresented, the dialog's content is not in its widget tree yet.
        rows = [w for w in descendants(dialogs[0].get_child()) if isinstance(w, Adw.ActionRow) and w.get_activatable()]
        self.dialogs.clear()
        return rows

    def test_window_chooser_adds_exact_rule_and_skips_settings(self):
        page = self.build()
        self.dialogs = []
        original = outline.choose_window
        def capture(parent, cb):
            d = original(parent, cb)
            self.dialogs.append(d)
            return d
        views = [{'role': 'toplevel', 'app-id': 'org.wfde.Settings', 'title': 'Settings', 'parent': -1},
                 {'role': 'toplevel', 'app-id': 'my.term[1]', 'title': 'Preferences', 'parent': 'x'},
                 {'role': 'toplevel', 'app-id': 'my.term[1]', 'title': '~ shell', 'parent': -1},
                 {'role': 'toplevel', 'app-id': '', 'title': 'no id', 'parent': -1}]
        with patch.object(outline, 'choose_window', capture):
            rows = self.choose(page, views, lambda: page.activate_action('rules.choose', None))
        self.assertEqual([r.get_subtitle() for r in rows], ['my.term[1] · ~ shell'])
        rows[0].emit('activated')
        pattern = labwc_exact('my.term[1]')
        self.assertEqual(self.rule(pattern)['frame'], 'default')
        self.assertEqual(self.nav.get_visible_page().get_title(), 'my.term[1]')
        self.nav.pop()
        # Picking it again opens the existing rule instead of failing.
        with patch.object(outline, 'choose_window', capture), patch.object(W, 'toast') as toast:
            rows = self.choose(page, views, lambda: page.activate_action('rules.choose', None))
            rows[0].emit('activated')
        toast.assert_not_called()
        self.assertEqual(self.nav.get_visible_page().get_title(), 'my.term[1]')
        self.assertEqual(sum(r['identifier'] == pattern for r in LabwcConfig().app_rules()), 1)

    def test_rename_rule_keeps_settings(self):
        page = self.build()
        self.add(page, 'other.app')
        self.nav.pop()
        self.add(page, 'old.app')
        rule = self.nav.get_visible_page()
        self.combo(rule, 'Title bar color').set_selected(2)
        edit = next(w for w in descendants(rule) if isinstance(w, Adw.EntryRow))
        self.assertEqual(edit.get_text(), 'old.app')
        edit.set_text('new.app?x')
        edit.emit('apply')
        exact = labwc_exact('new.app?x')
        self.assertEqual(self.rule(exact), {'identifier': exact, 'frame': 'default',
                                            'titlebar': 'dark', 'vrr': 'default', 'tearing': 'default',
                                            'touchpad_scroll': 1.0, 'outline_radius': None})
        self.assertNotIn('old.app', [r['identifier'] for r in LabwcConfig().app_rules()])
        self.assertEqual(rule.get_title(), 'new.app?x')
        # Switching to a pattern reinterprets the same text; later edits follow the new identifier.
        self.combo(rule, 'Match').set_selected(1)
        self.assertEqual(self.rule('new.app?x')['titlebar'], 'dark')
        self.combo(rule, 'Allow tearing').set_selected(1)
        self.assertEqual(self.rule('new.app?x')['tearing'], 'no')
        # Duplicates and invalid patterns keep the rule as it was.
        with patch.object(W, 'toast') as toast:
            edit.set_text('OTHER.APP')
            edit.emit('apply')
            edit.set_text('bad[glob')
            edit.emit('apply')
        self.assertEqual(toast.call_count, 2)
        self.assertIn('new.app?x', [r['identifier'] for r in LabwcConfig().app_rules()])

    def test_app_rule_failure_is_explicit_and_restores_choice(self):
        page = self.build()
        rule = self.open_rule(page, '*chrome-*')
        frame = self.combo(rule, 'Window frame')
        self.assertEqual(frame.get_selected(), 1)  # default patterns are outline only
        original = (self.directory / 'rc.xml').read_bytes()
        self.directory.chmod(0o555)  # no temporary file can be created
        try:
            with patch.object(W, 'toast') as toast:
                frame.set_selected(0)
        finally:
            self.directory.chmod(0o755)
        self.assertEqual(frame.get_selected(), 1)
        self.assertEqual(toast.call_count, 1)
        self.assertIn('Could not save', toast.call_args.args[1])
        self.assertEqual((self.directory / 'rc.xml').read_bytes(), original)
        self.assertEqual(self.labwc.hups(), 0)

    def test_invalid_glob_and_duplicate_do_not_save(self):
        page = self.build()
        self.assertTrue(self.dialog_error(self.add(page, 'bad[glob', pattern=True)))
        self.assertIn('already in the list', self.dialog_error(self.add(page, 'CHROMIUM', pattern=True)))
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

    def test_switcher_filters_and_app_windows_binding(self):
        root = ET.parse(self.directory / 'rc.xml').getroot()
        grave = root.find("keyboard/keybind[@key='A-grave']/action")
        self.assertEqual((grave.get('name'), grave.get('identifier')), ('NextWindow', 'current'))
        page = system.multitasking()
        self.combo(page, 'Windows from').set_selected(1)
        self.combo(page, 'Displays').set_selected(1)
        actions = ET.parse(self.directory / 'rc.xml').getroot().findall('keyboard/keybind/action')
        switchers = [a for a in actions if a.get('name') in ('NextWindow', 'PreviousWindow')]
        self.assertEqual(len(switchers), 4, 'Alt+Tab from <default/> is bound explicitly')
        self.assertTrue(all(a.get('workspace') == 'all' and a.get('output') == 'focused' for a in switchers))
        self.combo(page, 'Windows from').set_selected(0)
        actions = ET.parse(self.directory / 'rc.xml').getroot().findall('keyboard/keybind/action')
        self.assertFalse(any(a.get('workspace') for a in actions), "labwc's default writes nothing")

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
