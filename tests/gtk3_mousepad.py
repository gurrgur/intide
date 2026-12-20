"""Isolated GTK3 Broadway regression checks; see docs/gtk3-mousepad.md."""
import atexit
import cairo
import importlib.machinery
import importlib.util
import os
import json
import subprocess
import sys
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK3 Broadway display")

THEMES = tempfile.TemporaryDirectory(prefix="intide-gtk3-test-")
atexit.register(THEMES.cleanup)
os.environ["XDG_DATA_DIRS"] = THEMES.name + os.pathsep + os.environ.get("XDG_DATA_DIRS", "/usr/local/share:/usr/share")

import gi

gi.require_version("Gtk", "3.0")
from gi.repository import GLib, Gtk

ROOT = Path(__file__).resolve().parents[1]
loader = importlib.machinery.SourceFileLoader("mousepad", str(ROOT / "bin/intide-mousepad"))
spec = importlib.util.spec_from_loader(loader.name, loader)
wrapper = importlib.util.module_from_spec(spec)
loader.exec_module(wrapper)
wrapper.CSS_PATH = ROOT / "data/gtk3-mousepad.css"


def descendants(widget):
    yield widget
    if isinstance(widget, Gtk.Container):
        children = []
        widget.forall(children.append)
        for child in children:
            yield from descendants(child)


def settle():
    loop = GLib.MainLoop()
    GLib.timeout_add(150, lambda: (loop.quit(), False)[1])
    loop.run()


class MousepadThemeTest(unittest.TestCase):
    def assert_rgba(self, color, expected):
        for actual, value in zip((color.red, color.green, color.blue, color.alpha), expected):
            self.assertAlmostEqual(actual, value, places=3)

    def test_launch_environment_and_lifetime(self):
        parent = os.environ.copy()
        theme_directory = []

        def launch(argv, env):
            self.assertEqual(argv, ["/usr/bin/mousepad", "--disable-server", "example.txt"])
            self.assertEqual(env["GTK_THEME"], "Intide")
            self.assertEqual(env["GTK_CSD"], "1")
            for key in ("GSETTINGS_BACKEND", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME",
                        "GDK_SCALE", "GDK_DPI_SCALE", "GTK2_RC_FILES", "GTK_MODULES"):
                self.assertEqual(env.get(key), os.environ.get(key))
            path = Path(env["XDG_DATA_DIRS"].split(os.pathsep)[0])
            self.assertEqual(env["XDG_DATA_DIRS"].split(os.pathsep)[1:], list(GLib.get_system_data_dirs()))
            theme_directory.append(path)
            self.assertTrue((path / "themes/Intide/gtk-3.0/gtk.css").is_file())
            return 7

        with patch.dict(os.environ, {"XDG_DATA_HOME": "/user/data", "XDG_CONFIG_HOME": "/user/gtk-config", "XDG_CACHE_HOME": "/user/cache", "GSETTINGS_BACKEND": "keyfile", "GDK_SCALE": "2", "GDK_DPI_SCALE": "0.75"}), patch.object(wrapper.shutil, "which", return_value="/usr/bin/mousepad"), patch.object(wrapper, "prefers_dark", return_value=False), patch.object(wrapper.subprocess, "call", side_effect=launch), patch.object(wrapper.sys, "argv", ["intide-mousepad", "example.txt"]):
            self.assertEqual(wrapper.main(), 7)
        self.assertFalse(theme_directory[0].exists())
        self.assertEqual(dict(os.environ), parent)
        with patch.object(wrapper.shutil, "which", return_value=None):
            self.assertEqual(wrapper.main(), 1)
        with patch.object(wrapper.GLib, "get_user_data_dir", return_value="/nonexistent"), patch.object(wrapper.GLib, "get_system_data_dirs", return_value=[]), patch.object(wrapper.Path, "home", return_value=Path("/nonexistent")):
            with self.assertRaisesRegex(FileNotFoundError, "adw-gtk3"):
                wrapper.find_theme(False)

    def test_user_typography_config(self):
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / "config"
            gtk = config / "gtk-3.0"
            gtk.mkdir(parents=True)
            (gtk / "settings.ini").write_text("[Settings]\ngtk-font-name=Monospace 13\ngtk-xft-dpi=112640\n")
            wrapper.create_theme(directory, False)
            with patch.dict(os.environ, {"XDG_CONFIG_HOME": str(config), "GDK_SCALE": "1", "GDK_DPI_SCALE": "1"}):
                values = subprocess.check_output([sys.executable, "-B", "-c",
                    "import gi, json; gi.require_version('Gtk', '3.0'); from gi.repository import Gtk; "
                    "s=Gtk.Settings.get_default(); print(json.dumps([s.props.gtk_font_name,s.props.gtk_xft_dpi]))"],
                    env=wrapper.child_environment(directory), text=True)
            self.assertEqual(json.loads(values), ["Monospace 13", 112640])

    def test_native_metrics_and_caption_targets(self):
        settings = Gtk.Settings.get_default()
        settings.set_property("gtk-enable-animations", False)
        settings.set_property("gtk-decoration-layout", ":minimize,maximize,close")
        settings.set_property("gtk-font-name", "Sans 11")
        settings.set_property("gtk-xft-dpi", 96 * 1024)
        for dark in (False, True):
            for explicit in (False, True):
                with self.subTest(dark=dark, explicit=explicit), tempfile.TemporaryDirectory() as directory:
                    wrapper.create_theme(directory, dark)
                    provider = Gtk.CssProvider()
                    errors = []
                    provider.connect("parsing-error", lambda _, section, error: errors.append(str(error)))
                    provider.load_from_path(str(Path(directory) / "themes/Intide/gtk-3.0/gtk.css"))
                    self.assertEqual(errors, [])
                    self.assertIn(wrapper.find_theme(dark).as_uri(), (Path(directory) / "themes/Intide/gtk-3.0/gtk.css").read_text())
                    settings.set_property("gtk-theme-name", "adw-gtk3-dark" if dark else "adw-gtk3")
                    window = Gtk.Window(title="Native GTK3 metrics probe")
                    window.set_default_size(720, 480)
                    if explicit:
                        header = Gtk.HeaderBar(show_close_button=True, has_subtitle=False)
                        window.set_titlebar(header)
                    window.add(Gtk.TextView())
                    window.show_all()
                    settle()
                    header = next(w for w in descendants(window) if isinstance(w, Gtk.HeaderBar))
                    baseline = header.get_allocated_height()
                    name = "IntideTest" + str(dark) + str(explicit)
                    source = Path(directory) / "themes/Intide"
                    destination = Path(THEMES.name) / "themes" / name
                    destination.parent.mkdir(exist_ok=True)
                    source.rename(destination)
                    settings.set_property("gtk-theme-name", name)
                    try:
                        settle()
                        self.assertEqual(header.get_allocated_height(), baseline if explicit else 31)
                        self.assertEqual(settings.props.gtk_font_name, "Sans 11")
                        self.assertEqual(settings.props.gtk_xft_dpi, 96 * 1024)
                        for backdrop in (False, True):
                            if backdrop:
                                header.set_state_flags(Gtk.StateFlags.BACKDROP, False)
                            self.assert_rgba(header.get_style_context().get_background_color(header.get_state_flags()),
                                             ((43 / 255,) * 3 + (1,) if dark else (243 / 255,) * 3 + (1,)) if backdrop
                                             else ((32 / 255,) * 3 + (1,) if dark else (1, 1, 1, 1)))
                            header.unset_state_flags(Gtk.StateFlags.BACKDROP)
                        for maximized in (False, True):
                            if maximized:
                                window.maximize()
                                settle()
                                self.assertTrue(window.is_maximized())
                            self.assertEqual(header.get_allocated_height(), baseline if explicit else (23 if maximized else 31))
                            buttons = {name: w for w in descendants(header) if isinstance(w, Gtk.Button)
                                       for name in ("minimize", "maximize", "close") if w.get_style_context().has_class(name)}
                            self.assertEqual(set(buttons), {"minimize", "maximize", "close"})
                            for kind, button in buttons.items():
                                self.assertEqual(button.get_allocated_width(), 46)
                                self.assertEqual(button.translate_coordinates(header, 0, 0)[1], 0)
                                margin = button.get_style_context().get_margin(button.get_state_flags())
                                self.assertEqual(button.get_allocated_height() - margin.bottom, 23 if maximized else 30)
                                surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, button.get_allocated_width(), button.get_allocated_height())
                                button.draw(cairo.Context(surface))
                                surface.flush()
                                pixels = bytes(surface.get_data())
                                ink = [(x, y) for y in range(surface.get_height()) for x in range(surface.get_width())
                                       if pixels[y * surface.get_stride() + x * 4 + 3]]
                                self.assertTrue(ink, ("caption SVG must actually render", kind, maximized))
                                self.assertEqual(max(x for x, _ in ink) - min(x for x, _ in ink) + 1, 10, (kind, maximized))
                                self.assertLessEqual(max(y for _, y in ink) - min(y for _, y in ink) + 1, 10)
                                if kind == "maximize":
                                    left, top = min(x for x, _ in ink), min(y for _, y in ink)
                                    self.assertEqual(pixels[(top + 5) * surface.get_stride() + (left + 4) * 4 + 3], 0,
                                                     "maximize/restore must retain a transparent interior")
                                    if maximized:
                                        for x, y in ((2, 5), (5, 7)):
                                            self.assertEqual(pixels[(top + y) * surface.get_stride() + (left + x) * 4 + 3], 0,
                                                             "restore rear outline must not show through front interior")
                                fg = button.get_style_context().get_color(button.get_state_flags())
                                self.assertEqual((fg.red, fg.green, fg.blue, fg.alpha), (1, 1, 1, 1) if dark else (0, 0, 0, 1))
                                self.assertEqual(margin.bottom, (23 if maximized else 16) if explicit else 0)
                                for state, alpha in ((Gtk.StateFlags.BACKDROP, 0.4),
                                                     (Gtk.StateFlags.PRELIGHT, 1), (Gtk.StateFlags.ACTIVE, 1)):
                                    button.set_state_flags(state, False)
                                    context = button.get_style_context()
                                    if state == Gtk.StateFlags.BACKDROP:
                                        self.assert_rgba(context.get_color(button.get_state_flags()), (*((1, 1, 1) if dark else (0, 0, 0)), alpha))
                                        self.assert_rgba(context.get_background_color(button.get_state_flags()), (0, 0, 0, 0))
                                    elif kind != "close":
                                        self.assert_rgba(context.get_background_color(button.get_state_flags()),
                                                         (*((1, 1, 1) if dark else (0, 0, 0)), 26 / 255 if state == Gtk.StateFlags.PRELIGHT else 0.2))
                                    button.unset_state_flags(state)
                            close = buttons["close"]
                            close.set_state_flags(Gtk.StateFlags.PRELIGHT, False)
                            color = close.get_style_context().get_background_color(close.get_state_flags())
                            for actual, expected in zip((color.red, color.green, color.blue), (196 / 255, 43 / 255, 28 / 255)):
                                self.assertAlmostEqual(actual, expected, places=3)
                            corner = cairo.ImageSurface(cairo.FORMAT_ARGB32, 46, 30)
                            Gtk.render_background(close.get_style_context(), cairo.Context(corner), 0, 0, 46, 30)
                            self.assertEqual(bytes(corner.get_data())[45 * 4 + 3], 255 if maximized else 0)
                            if not maximized:
                                for tiled in ("tiled", "tiled-top", "tiled-right", "tiled-bottom", "tiled-left"):
                                    window.get_style_context().add_class(tiled)
                                    settle()
                                    corner = cairo.ImageSurface(cairo.FORMAT_ARGB32, 46, 30)
                                    Gtk.render_background(close.get_style_context(), cairo.Context(corner), 0, 0, 46, 30)
                                    self.assertEqual(bytes(corner.get_data())[45 * 4 + 3], 255)
                                    window.get_style_context().remove_class(tiled)
                            close.unset_state_flags(Gtk.StateFlags.PRELIGHT)
                            close.set_state_flags(Gtk.StateFlags.ACTIVE, False)
                            self.assert_rgba(close.get_style_context().get_background_color(close.get_state_flags()), (196 / 255, 43 / 255, 28 / 255, 0.902))
                            self.assert_rgba(close.get_style_context().get_color(close.get_state_flags()), (1, 1, 1, 0.702))
                            close.unset_state_flags(Gtk.StateFlags.ACTIVE)
                            if maximized:
                                x, y = close.translate_coordinates(window, 0, 0)
                                self.assertEqual(y, 0)
                                self.assertEqual(x + close.get_allocated_width(), window.get_allocated_width())
                        print(f"dark={dark} explicit-header={explicit}: native/override height={baseline}")
                    finally:
                        window.destroy()


if __name__ == "__main__":
    unittest.main()
