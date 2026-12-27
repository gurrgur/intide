"""Run with PYTHONPATH=. xvfb-run -a python3 tests/background_gtk4.py."""
import gc
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

os.environ['GSETTINGS_BACKEND'] = 'memory'  # never the user's settings

from gi.repository import GLib

from intide.common import config
from intide.settings.widgets import Adw, Gtk
from intide.settings.pages import personalization


def descendants(widget):
    child = widget.get_first_child()
    while child:
        yield child
        yield from descendants(child)
        child = child.get_next_sibling()


class BackgroundTest(unittest.TestCase):
    def test_background(self):
        Adw.init()
        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(config, 'CONFIG_DIR', directory),
            patch.object(config.Config, '_instance', None),
            patch.object(personalization, '_wallpapers', list),
            patch.object(personalization.thumbnails, 'load') as load,
        ):
            picture = str(Path(directory) / 'photo.jpg')
            Path(picture).touch()
            (Path(directory) / 'shell.json').write_text(json.dumps({'appearance': {'wallpaper': picture}}))
            cfg = config.Config.get()
            self.addCleanup(cfg._monitor.cancel)
            page = personalization.background()
            widgets = list(descendants(page))
            kind = next(w for w in widgets if isinstance(w, Adw.ComboRow))
            preview = next(w for w in widgets if isinstance(w, Gtk.Picture))
            self.assertEqual(kind.get_model().get_n_items(), 2)
            self.assertEqual(kind.get_selected(), 0)
            self.assertTrue(preview.get_visible())
            self.assertEqual(load.call_args.args[0], picture)
            kind.set_selected(1)
            self.assertTrue(cfg['appearance.wallpaper_solid'])
            self.assertEqual(cfg['appearance.wallpaper'], picture)
            self.assertFalse(preview.get_visible())
            with patch.object(config.os, 'replace', side_effect=OSError('read-only')):
                kind.set_selected(0)
                self.assertEqual(kind.get_selected(), 1)
                self.assertTrue(cfg['appearance.wallpaper_solid'])
            kind.set_selected(0)
            self.assertFalse(cfg['appearance.wallpaper_solid'])
            self.assertTrue(preview.get_visible())
            path = Path(cfg.path)
            data = json.loads(path.read_text())
            data['appearance']['wallpaper_solid'] = True
            path.write_text(json.dumps(data))
            cfg._reload()
            self.assertEqual(kind.get_selected(), 1)

    def test_picture_scan_deferred(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(config, 'CONFIG_DIR', directory),
            patch.object(config.Config, '_instance', None),
            patch.object(personalization, '_wallpapers', return_value=['photo.jpg']) as scan,
            patch.object(personalization.thumbnails, 'load'),
        ):
            Adw.init()
            cfg = config.Config.get()
            self.addCleanup(cfg._monitor.cancel)
            cfg.set('appearance.wallpaper_solid', True)
            page = personalization.background()
            kind = next(w for w in descendants(page) if isinstance(w, Adw.ComboRow))
            self.assertEqual(kind.get_selected(), 1)
            scan.assert_not_called()
            kind.set_selected(0)
            flow = next(w for w in descendants(page) if isinstance(w, Gtk.FlowBox))
            default, button = [w for w in descendants(flow) if isinstance(w, Gtk.Button)]
            button.emit('clicked')
            self.assertEqual(cfg['appearance.wallpaper'], 'photo.jpg')
            self.assertFalse(cfg['appearance.wallpaper_solid'])
            kind.set_selected(1)
            kind.set_selected(0)
            scan.assert_called_once_with()
            default.emit('clicked')
            self.assertEqual(cfg['appearance.wallpaper'], '')

    def test_default_follows_the_mode(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(config, 'CONFIG_DIR', directory),
            patch.object(config.Config, '_instance', None),
            patch.object(personalization, '_wallpapers', list),
            patch.object(personalization.thumbnails, 'load') as load,
        ):
            Adw.init()
            self.addCleanup(config.Config.get()._monitor.cancel)
            settings = personalization.GSetting('org.gnome.desktop.interface', 'color-scheme')
            settings.set('default')
            page = personalization.background()
            preview = next(w for w in descendants(page) if isinstance(w, Gtk.Picture))
            self.assertTrue(preview.get_visible())
            for scheme, name in (('prefer-dark', 'intide-dark.jpg'), ('default', 'intide-light.jpg')):
                load.reset_mock()
                gc.collect()
                settings.set(scheme)
                while GLib.MainContext.default().iteration(False):
                    pass
                self.assertEqual({Path(c.args[0]).name for c in load.call_args_list}, {name})


if __name__ == '__main__':
    unittest.main()
