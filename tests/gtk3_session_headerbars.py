"""Run with GDK_BACKEND=broadway BROADWAY_DISPLAY=:N python tests/gtk3_session_headerbars.py.

gtk3-session.css on adw-gtk3: title-only headerbars (e.g. Mousepad) shrink to
windeco's 30px title bar; headerbars with app controls and libhandy's (Eye of
GNOME) keep their native height; dialogs get Intide's caption buttons.
"""
import os
from pathlib import Path
import tempfile
import unittest

if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK3 Broadway display")

# Keep the user's own GTK stylesheet (which may import Intide's) out of the test.
CONFIG = tempfile.TemporaryDirectory(prefix="intide-gtk3-test-")
os.environ["XDG_CONFIG_HOME"] = CONFIG.name

import gi  # noqa: E402

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
gi.require_version("Handy", "1")
from gi.repository import Gdk, GLib, Gtk, Handy  # noqa: E402

CSS = Path(__file__).resolve().parents[1] / "data/gtk3-session.css"


def settle(ms=400):
    loop = GLib.MainLoop()
    GLib.timeout_add(ms, lambda: (loop.quit(), False)[1])
    loop.run()


def titlebuttons(widget):
    found = []
    if isinstance(widget, Gtk.Button) and widget.get_style_context().has_class("titlebutton"):
        found.append(widget)
    if isinstance(widget, Gtk.Container):
        widget.forall(lambda child: found.extend(titlebuttons(child)))
    return found


@unittest.skipUnless(Path("/usr/share/themes/adw-gtk3/gtk-3.0/gtk.css").is_file(), "needs adw-gtk3")
class HeaderbarTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Handy.init()
        settings = Gtk.Settings.get_default()
        settings.set_property("gtk-theme-name", "adw-gtk3")
        settings.set_property("gtk-decoration-layout", ":minimize,maximize,close")
        settings.set_property("gtk-font-name", "Sans 11")
        cls.provider = Gtk.CssProvider()
        cls.provider.load_from_path(str(CSS))

    def build(self, styled, make):
        """Lay out a fresh window from make(), with or without Intide's stylesheet."""
        screen = Gdk.Screen.get_default()
        if styled:
            Gtk.StyleContext.add_provider_for_screen(screen, self.provider, Gtk.STYLE_PROVIDER_PRIORITY_USER)
            self.addCleanup(Gtk.StyleContext.remove_provider_for_screen, screen, self.provider)
        window, header = make()
        self.addCleanup(window.destroy)
        window.show_all()
        settle()
        return header

    def heights(self, make):
        return [self.build(styled, make).get_allocated_height() for styled in (False, True)]

    @staticmethod
    def gtk_window(*packed):
        def make():
            window = Gtk.Window(title="test")
            window.set_default_size(600, 300)
            # Like Mousepad: no space reserved for a subtitle.
            header = Gtk.HeaderBar(title="Untitled 1 - Mousepad", show_close_button=True, has_subtitle=False)
            for widget in packed:
                header.pack_start(widget())
            window.set_titlebar(header)
            return window, header
        return make

    def test_title_only_headerbar_matches_windeco(self):
        native, styled = self.heights(self.gtk_window())
        self.assertGreater(native, 30)
        self.assertEqual(styled, 31)  # 30px plus adw-gtk3's 1px bottom border
        header = self.build(True, self.gtk_window())
        self.assertEqual({b.get_allocated_height() for b in titlebuttons(header)}, {30})

    def test_app_controls_keep_native_height(self):
        native, styled = self.heights(self.gtk_window(lambda: Gtk.Button(label="Open")))
        self.assertEqual(styled, native)

    def test_libhandy_keeps_native_height(self):
        def make():
            window = Handy.Window()
            window.set_default_size(600, 300)
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
            header = Handy.HeaderBar(title="Eye of GNOME", show_close_button=True)
            zoom = Gtk.Box()  # Eye of GNOME's linked zoom controls
            zoom.get_style_context().add_class("linked")
            for label in ("-", "100%", "+"):
                zoom.add(Gtk.Button(label=label))
            header.pack_start(zoom)
            header.pack_end(Gtk.MenuButton())
            box.add(header)
            window.add(box)
            return window, header
        native, styled = self.heights(make)
        self.assertEqual(styled, native)

    def test_dialog_gets_caption_buttons(self):
        def make():
            dialog = Gtk.Dialog(title="Mousepad Preferences", use_header_bar=1)
            dialog.set_default_size(400, 300)
            return dialog, dialog.get_header_bar()
        header = self.build(True, make)
        self.assertEqual({b.get_allocated_width() for b in titlebuttons(header)}, {46})


if __name__ == "__main__":
    unittest.main()
