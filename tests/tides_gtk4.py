"""Run with PYTHONPATH=. xvfb-run -a python3 tests/tides_gtk4.py."""
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from intide.common import config
from intide.settings.widgets import Adw, Gtk
from intide.settings.pages import personalization


def descendants(widget):
    child = widget.get_first_child()
    while child:
        yield child
        yield from descendants(child)
        child = child.get_next_sibling()


class TidesTest(unittest.TestCase):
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
            self.assertNotIn('Weather', [w.get_title() for w in widgets if isinstance(w, Adw.ComboRow)])
            kind, mode, location, motion = [w for w in widgets if isinstance(w, Adw.ComboRow)][:4]
            self.assertEqual(mode.get_model().get_n_items(), 2)
            self.assertEqual([mode.get_model().get_string(i) for i in range(2)], ['Lunation', 'Lowrise'])
            lat, lon = [w for w in widgets if isinstance(w, Adw.SpinRow)]
            preview = next(w for w in widgets if isinstance(w, Gtk.Picture))
            self.assertTrue(preview.get_visible())
            kind.set_selected(2)
            self.assertFalse(preview.get_visible())
            self.assertEqual(cfg['appearance.tides'], 'lunation')
            self.assertEqual(cfg['appearance.wallpaper'], picture)
            self.assertFalse(lat.get_visible())
            location.set_selected(1)
            self.assertTrue(lat.get_visible())
            lat.set_value(-33.8688)
            lon.set_value(151.2093)
            mode.set_selected(1)
            motion.set_selected(1)
            self.assertEqual(cfg['appearance.tides_latitude'], 0.0)
            self.assertEqual(cfg['appearance.tides_longitude'], 0.0)
            with patch.object(cfg, 'set', side_effect=OSError('read-only')) as save:
                lat.emit('unrealize')
                save.assert_called_once_with('appearance.tides_latitude', -33.8688)
                self.assertEqual(lat.get_value(), 0.0)
            lat.set_value(-33.8688)
            lat.emit('unrealize')
            lon.emit('unrealize')
            cfg._load()
            self.assertEqual(cfg['appearance.tides_latitude'], -33.8688)
            self.assertEqual(cfg['appearance.tides_longitude'], 151.2093)
            self.assertEqual(cfg['appearance.tides'], 'lowrise')
            self.assertEqual(cfg['appearance.tides_motion'], 'static')
            with patch.object(config.os, 'replace', side_effect=OSError('read-only')):
                motion.set_selected(0)
                self.assertEqual(motion.get_selected(), 1)
                self.assertEqual(cfg['appearance.tides_motion'], 'static')
            for row, limit in ((lat, 90), (lon, 180)):
                self.assertEqual(row.get_adjustment().get_lower(), -limit)
                self.assertEqual(row.get_adjustment().get_upper(), limit)
            kind.set_selected(0)
            self.assertEqual(cfg['appearance.tides'], 'off')
            self.assertTrue(preview.get_visible())
            self.assertEqual(load.call_args.args[0], picture)
            kind.set_selected(2)
            mode.set_selected(0)
            self.assertEqual(cfg['appearance.tides'], 'lunation')
            path = Path(cfg.path)
            data = json.loads(path.read_text())
            data['appearance'].update(tides='almanac', tides_latitude=42.123456, tides_longitude=-900)
            path.write_text(json.dumps(data))
            cfg._reload()
            self.assertEqual(cfg['appearance.tides'], 'lowrise')
            self.assertEqual(cfg['appearance.tides_latitude'], 42.123456)
            self.assertEqual(lon.get_value(), -180)
            self.assertEqual(mode.get_selected(), 1)
            self.assertEqual(kind.get_selected(), 2)
            kind.set_selected(1)
            self.assertTrue(cfg['appearance.wallpaper_solid'])
            self.assertEqual(cfg['appearance.tides'], 'off')
            self.assertFalse(preview.get_visible())
            kind.set_selected(2)
            self.assertTrue(cfg['appearance.wallpaper_solid'])
            kind.set_selected(0)
            self.assertFalse(cfg['appearance.wallpaper_solid'])
            self.assertTrue(preview.get_visible())
            kind.set_selected(2)
            cfg.set('appearance.tides', 'unknown')
            self.assertEqual(kind.get_selected(), 0)
            self.assertTrue(preview.get_visible())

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
            page = personalization.background()
            kind, mode = [w for w in descendants(page) if isinstance(w, Adw.ComboRow)][:2]
            self.assertEqual(kind.get_selected(), 2)
            self.assertEqual(mode.get_selected(), 1)
            cfg.set('appearance.wallpaper_solid', True)
            cfg._load()
            self.assertEqual(cfg['appearance.tides'], 'lowrise')
            cfg.set('appearance.tides', 'off')
            self.assertEqual(kind.get_selected(), 1)
            scan.assert_not_called()
            kind.set_selected(0)
            flow = next(w for w in descendants(page) if isinstance(w, Gtk.FlowBox))
            button = next(w for w in descendants(flow) if isinstance(w, Gtk.Button))
            button.emit('clicked')
            self.assertEqual(cfg['appearance.wallpaper'], 'photo.jpg')
            self.assertFalse(cfg['appearance.wallpaper_solid'])
            kind.set_selected(1)
            kind.set_selected(0)
            scan.assert_called_once_with()


if __name__ == '__main__':
    unittest.main()
