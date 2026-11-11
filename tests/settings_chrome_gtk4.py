"""Run with python tests/settings_chrome_gtk4.py (disposable headless Wayfire)."""
import gc
import itertools
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
import weakref
from unittest.mock import Mock, patch

if "--inside" not in sys.argv:
    with tempfile.TemporaryDirectory(prefix="wfde-settings-chrome-") as directory:
        root = Path(directory)
        runtime = root / "runtime"
        runtime.mkdir(mode=0o700)
        config = root / "wayfire.ini"
        config.write_text("[core]\nplugins = place\nxwayland = false\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(root),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "gles2", "WLR_RENDERER_ALLOW_SOFTWARE": "1",
               "GDK_BACKEND": "wayland"}
        for name in ("WAYLAND_DISPLAY", "DISPLAY", "WAYFIRE_SOCKET", "GTK_THEME"):
            env.pop(name, None)
        with (root / "wayfire.log").open("w+") as log:
            process = subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                deadline = time.monotonic() + 10
                while not list(runtime.glob("wayland-*.lock")):
                    if process.poll() is not None or time.monotonic() > deadline:
                        log.seek(0)
                        raise RuntimeError(log.read())
                    time.sleep(0.05)
                env["WAYLAND_DISPLAY"] = next(runtime.glob("wayland-*.lock")).stem
                for scale in (1, 2):
                    print(f"GTK4 chrome checks: scale {scale}", flush=True)
                    env["GDK_SCALE"] = str(scale)
                    result = subprocess.call([sys.executable, __file__, "--inside"], env=env)
                    if result:
                        raise SystemExit(result)
                raise SystemExit(0)
            finally:
                process.terminate()
                process.wait(timeout=5)
sys.argv.remove("--inside")
import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gdk, Gio, GLib, Graphene, Gtk

ROOT = Path(__file__).resolve().parents[1]
os.environ["WFDE_DATA_DIR"] = str(ROOT / "data")
sys.path.insert(0, str(ROOT))


def settle():
    loop = GLib.MainLoop()
    GLib.timeout_add(100, lambda: (loop.quit(), False)[1])
    loop.run()


def descendants(widget):
    yield widget
    child = widget.get_first_child()
    while child:
        yield from descendants(child)
        child = child.get_next_sibling()


class ChromeTest(unittest.TestCase):
    def assert_caption_corner(self, button, rounded):
        button.set_state_flags(Gtk.StateFlags.PRELIGHT, False)
        settle()
        snapshot = Gtk.Snapshot()
        Gtk.WidgetPaintable.new(button).snapshot(snapshot, button.get_width(), button.get_height())
        texture = button.get_native().get_renderer().render_texture(snapshot.to_node(), None)
        downloader = Gdk.TextureDownloader.new(texture)
        downloader.set_format(Gdk.MemoryFormat.R8G8B8A8)
        pixels, stride = downloader.download_bytes()
        data = pixels.get_data()
        top_right_alpha = data[(texture.get_width() - 1) * 4 + 3]
        self.assertEqual(top_right_alpha == 0, rounded)
        self.assertGreater(data[3], 0, "top-left corner must stay square")
        pixel = tuple(data[(texture.get_height() - 1) * stride:][:4])
        if button.has_css_class("close"):
            self.assertEqual(pixel, (196, 43, 28, 255))
        else:
            foreground = 255 if button.get_root().has_css_class("wfde-dark") else 0
            self.assertEqual(pixel, (foreground, foreground, foreground, 26))
        button.unset_state_flags(Gtk.StateFlags.PRELIGHT)
        settle()

    def assert_caption_icon(self, button, name):
        image = button.get_child()
        self.assertIsInstance(image, Gtk.Image)
        self.assertEqual((image.get_width(), image.get_height()), (10, 10))

        def render():
            snapshot = Gtk.Snapshot()
            Gtk.WidgetPaintable.new(image).snapshot(snapshot, 10, 10)
            node = snapshot.to_node()
            self.assertIsNotNone(node, "caption glyph must actually be painted")
            texture = image.get_native().get_renderer().render_texture(
                node, Graphene.Rect().init(0, 0, 10, 10))
            self.assertEqual((texture.get_width(), texture.get_height()), (10, 10))
            downloader = Gdk.TextureDownloader.new(texture)
            downloader.set_format(Gdk.MemoryFormat.R8G8B8A8)
            pixels, stride = downloader.download_bytes()
            data = pixels.get_data()
            self.assertTrue(any(data[3::4]), "caption SVG must have visible pixels")
            foreground = 255 if button.get_root().has_css_class("wfde-dark") else 0
            for offset in range(0, len(data), 4):
                if data[offset + 3]:
                    self.assertEqual(tuple(data[offset:offset + 3]), (foreground,) * 3)
            if name in ("maximize", "restore"):
                x, y = (5, 5) if name == "maximize" else (2, 5)
                self.assertEqual(data[y * stride + x * 4 + 3], 0, "square interior must stay hollow")
                self.assertGreater(data[5 * stride + 3], 0, "square outline must be visible")
            return texture.save_to_png_bytes().get_data()

        icon = image.get_gicon()
        self.assertIsInstance(icon, Gio.FileIcon)
        self.assertEqual(icon.get_file().get_path(), str(ROOT / f"data/caption-icons/{name}-symbolic.svg"))
        return render()

    def test_metrics_and_hit_targets(self):
        Adw.init()
        settings = Gtk.Settings.get_default()
        settings.set_property("gtk-decoration-layout", ":minimize,maximize,close")
        settings.set_property("gtk-font-name", "Sans 11")
        settings.set_property("gtk-xft-dpi", 96 * 1024)
        settings.set_property("gtk-enable-animations", False)
        provider = Gtk.CssProvider()
        errors = []
        provider.connect("parsing-error", lambda *args: errors.append(str(args[-1])))
        provider.load_from_path(str(ROOT / "data/settings.css"))
        self.assertEqual(errors, [])
        display = Gdk.Display.get_default()
        Gtk.StyleContext.add_provider_for_display(display, provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        self.addCleanup(Gtk.StyleContext.remove_provider_for_display, display, provider)
        for header_type, font in itertools.product((Gtk.HeaderBar, Adw.HeaderBar), ("Sans 11", "Sans 20")):
            with self.subTest(header=header_type.__name__, font=font):
                settings.set_property("gtk-font-name", font)
                win = Adw.Window(default_width=700, default_height=350)
                win.add_css_class("wfde-settings")
                from wfde.settings.app import _configure_headerbar, _update_caption_controls
                bar = _configure_headerbar(header_type())
                win.connect("notify::css-classes", _update_caption_controls)
                win.connect("notify::maximized", _update_caption_controls)
                content_button = Gtk.Button(label="Toolbar action")
                bar.pack_start(content_button)
                toolbar = Adw.ToolbarView()
                toolbar.add_top_bar(bar)
                toolbar.set_content(Gtk.Label(label="Content"))
                win.set_content(toolbar)
                win.present()
                settle()
                original = bar.get_height()
                original_button = content_button.get_height()
                win.add_css_class("wfde-integrated")
                win.queue_resize()
                settle()
                self.assertEqual(bar.get_height(), original)
                self.assertEqual(content_button.get_height(), original_button)
                for dark in (False, True):
                    (win.add_css_class if dark else win.remove_css_class)("wfde-dark")
                    win.maximize()
                    settle()
                    self.assertTrue(win.is_maximized())
                    close = next(w for w in descendants(bar)
                                 if isinstance(w, Gtk.Button) and w.has_css_class("close"))
                    ok, bounds = close.compute_bounds(win)
                    self.assertTrue(ok)
                    self.assertEqual(bounds.origin.y, 0)
                    self.assertEqual(bounds.origin.x + bounds.size.width, win.get_width())
                    self.assertEqual(bounds.size.width, 46)
                    self.assertGreaterEqual(bounds.size.height, 23)
                    self.assertEqual(bounds.size.height, close.get_parent().get_height())
                    self.assertIn("--window-radius: 0px;", win.get_style_context().to_string(
                        Gtk.StyleContextPrintFlags.SHOW_STYLE))
                    self.assert_caption_corner(close, rounded=False)
                    self.assertEqual(bar.get_height(), original)
                    controls = close.get_parent()
                    # Captions fill the headerbar, like Windows 11's tall title bars.
                    self.assertEqual(controls.get_valign(), Gtk.Align.FILL)
                    self.assertEqual(controls.get_style_context().get_margin().bottom, 0)
                    for button in descendants(bar):
                        if isinstance(button, Gtk.Button) and isinstance(button.get_parent(), Gtk.WindowControls):
                            name = next(name for name in ("minimize", "maximize", "close")
                                        if button.has_css_class(name))
                            self.assertEqual(button.get_width(), 46)
                            self.assertEqual(button.get_height(), controls.get_height())
                            self.assert_caption_corner(button, rounded=False)
                            rendered = self.assert_caption_icon(button, "restore" if name == "maximize" else name)
                            if name == "maximize":
                                restore_rendered = rendered
                    picked = win.pick(win.get_width() - 0.5, 0.5, Gtk.PickFlags.DEFAULT)
                    self.assertTrue(picked == close or picked.is_ancestor(close))
                    win.unmaximize()
                    settle()
                    close = next(w for w in descendants(bar)
                                 if isinstance(w, Gtk.Button) and w.has_css_class("close"))
                    controls = close.get_parent()
                    self.assertGreaterEqual(close.get_height(), 30)
                    self.assertEqual(close.get_height(), controls.get_height())
                    self.assertIn("--window-radius: 8px;", win.get_style_context().to_string(
                        Gtk.StyleContextPrintFlags.SHOW_STYLE))
                    self.assert_caption_corner(close, rounded=True)
                    for name in ("tiled", "tiled-top", "tiled-right", "tiled-bottom", "tiled-left"):
                        win.add_css_class(name)
                        settle()
                        self.assert_caption_corner(close, rounded=False)
                        win.remove_css_class(name)
                    settle()
                    self.assertEqual(controls.get_style_context().get_margin().bottom, 0)
                    self.assertEqual(bar.get_height(), original)
                    for button in descendants(controls):
                        if isinstance(button, Gtk.Button):
                            name = next(name for name in ("minimize", "maximize", "close")
                                        if button.has_css_class(name))
                            self.assertEqual((button.get_width(), button.get_height()), (46, controls.get_height()))
                            rendered = self.assert_caption_icon(button, name)
                            if name == "maximize":
                                self.assertNotEqual(rendered, restore_rendered, "maximize must visibly switch to restore")
                win.remove_css_class("wfde-integrated")
                settle()
                self.assertEqual(bar.get_height(), original)
                self.assertEqual(content_button.get_height(), original_button)
                self.assertEqual(controls.get_valign(), Gtk.Align.FILL)
                for button in descendants(controls):
                    if isinstance(button, Gtk.Button):
                        name = next(name for name in ("minimize", "maximize", "close")
                                    if button.has_css_class(name))
                        self.assertEqual(button.get_child().get_icon_name(), f"window-{name}-symbolic")
                win.destroy()

    def test_settings_split_header(self):
        from wfde.settings.app import SettingsApp, SettingsWindow

        Gtk.Settings.get_default().set_property("gtk-font-name", "Sans 11")
        app = SettingsApp()
        app.set_flags(Gio.ApplicationFlags.NON_UNIQUE)
        app.register(None)
        win = SettingsWindow(app)
        win.open_page("personalization")
        win.present()
        settle()
        for width in (1080, 600):
            win.set_default_size(width, 760)
            settle()
            bars = [w for w in descendants(win) if isinstance(w, Adw.HeaderBar) and w.get_mapped()]
            self.assertTrue(bars)
            self.assertTrue(win.has_css_class("wfde-integrated"))
            win.remove_css_class("wfde-integrated")
            settle()
            heights = [w.get_height() for w in bars]
            win.add_css_class("wfde-integrated")
            settle()
            self.assertEqual([w.get_height() for w in bars], heights)
            for button in descendants(win):
                if (isinstance(button, Gtk.Button) and isinstance(button.get_parent(), Gtk.WindowControls)
                        and button.get_mapped()):
                    name = next(name for name in ("minimize", "maximize", "close")
                                if button.has_css_class(name))
                    self.assertEqual((button.get_width(), button.get_height()), (46, button.get_parent().get_height()))
                    self.assertGreaterEqual(button.get_height(), 30)
                    self.assert_caption_icon(button, name)
        win.maximize()
        settle()
        close_buttons = [w for w in descendants(win) if isinstance(w, Gtk.Button)
                         and w.has_css_class("close") and w.get_mapped()]
        self.assertEqual(len(close_buttons), 1)
        close = close_buttons[0]
        ok, bounds = close.compute_bounds(win)
        self.assertTrue(ok)
        self.assertEqual(bounds.origin.y, 0)
        self.assertEqual(bounds.origin.x + bounds.size.width, win.get_width())
        self.assertEqual((bounds.size.width, bounds.size.height), (46, close.get_parent().get_height()))
        self.assertGreaterEqual(bounds.size.height, 23)
        self.assert_caption_icon(close, "close")
        picked = win.pick(win.get_width() - 0.5, 0.5, Gtk.PickFlags.DEFAULT)
        self.assertTrue(picked == close or picked.is_ancestor(close))
        win.destroy()
        app.quit()

    def test_appearance_transitions(self):
        from wfde.settings.app import _follow_appearance

        style = Mock()
        style.get_dark.return_value = False
        style.get_high_contrast.return_value = False
        with patch("wfde.settings.app.Adw.StyleManager.get_default", return_value=style):
            win = Adw.Window()
            _follow_appearance(win)
            update = style.connect.call_args_list[0].args[1]
            self.assertTrue(win.has_css_class("wfde-integrated"))
            self.assertFalse(win.has_css_class("wfde-dark"))
            style.get_dark.return_value = True
            update()
            self.assertTrue(win.has_css_class("wfde-dark"))
            style.get_high_contrast.return_value = True
            update()
            self.assertFalse(win.has_css_class("wfde-integrated"))
            style.get_high_contrast.return_value = False
            update()
            self.assertTrue(win.has_css_class("wfde-integrated"))
            win.destroy()
            del win
            gc.collect()

    def test_appearance_callback_lifetime(self):
        from wfde.settings.app import _follow_appearance

        win = Adw.Window()
        _follow_appearance(win)
        reference = weakref.ref(win)
        win.destroy()
        del win
        gc.collect()
        self.assertIsNone(reference(), "global style callbacks must not retain closed windows")


if __name__ == "__main__":
    unittest.main()
