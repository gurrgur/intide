"""Run with GDK_BACKEND=broadway BROADWAY_DISPLAY=:N python tests/gtk4_session_headerbars.py.

gtk4-session.css restyles caption buttons in headerbars only, keeps libadwaita
dialogs' round close button, and keeps libadwaita's headerbar heights.
"""
import os
from pathlib import Path
import sys
import tempfile
import unittest

if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK4 Broadway display")

# Keep the user's own GTK stylesheet (which may import Intide's) out of the test.
CONFIG = tempfile.TemporaryDirectory(prefix="intide-gtk4-test-")
os.environ["XDG_CONFIG_HOME"] = CONFIG.name

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gdk, GLib, Gtk  # noqa: E402

CSS = Path(__file__).resolve().parents[1] / "data/gtk4-session.css"


def settle(ms=400):
    loop = GLib.MainLoop()
    GLib.timeout_add(ms, lambda: (loop.quit(), False)[1])
    loop.run()


def first(widget, css_name):
    child = widget.get_first_child()
    while child:
        if child.get_css_name() == css_name:
            return child
        found = first(child, css_name)
        if found:
            return found
        child = child.get_next_sibling()
    return None


def close_button(widget):
    """The close button in or under @widget (headerbars have start and end controls)."""
    child = widget.get_first_child()
    while child:
        if child.get_css_name() == "button" and "close" in child.get_css_classes():
            return child
        found = close_button(child) if child.get_first_child() else None
        if found:
            return found
        child = child.get_next_sibling()
    return None


class HeaderbarTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Adw.init()
        settings = Gtk.Settings.get_default()
        settings.set_property("gtk-decoration-layout", ":minimize,maximize,close")
        settings.set_property("gtk-font-name", "Sans 11")
        cls.provider = Gtk.CssProvider()
        cls.provider.load_from_path(str(CSS))

    def build(self, styled, make):
        """make(window) fills a fresh window; returns its result once laid out
        with or without Intide's stylesheet. Broadway stops relayouts of a shown
        window without a viewer, so each state gets its own window."""
        display = Gdk.Display.get_default()
        if styled:
            Gtk.StyleContext.add_provider_for_display(display, self.provider, Gtk.STYLE_PROVIDER_PRIORITY_USER)
            self.addCleanup(Gtk.StyleContext.remove_provider_for_display, display, self.provider)
        window = Adw.Window()
        window.set_default_size(700, 400)
        self.addCleanup(window.destroy)
        result = make(window)
        window.present()
        settle()
        return result

    def both(self, make, measure):
        native = measure(self.build(False, make))
        return native, measure(self.build(True, make))

    def test_caption_buttons_only_in_headerbars(self):
        def make(window):
            toolbar = Adw.ToolbarView()
            header = Adw.HeaderBar()
            toolbar.add_top_bar(header)
            # GNOME Camera places window controls over its viewfinder.
            loose = Gtk.WindowControls(side=Gtk.PackType.END)
            toolbar.set_content(loose)
            window.set_content(toolbar)
            return header, loose
        native, styled = self.both(make, lambda w: [close_button(x).get_width() for x in w])
        self.assertEqual(styled[0], 46)
        self.assertEqual(styled[1], native[1])

    def test_dialog_close_button_stays_round(self):
        def make(window):
            window.set_content(Adw.ToolbarView())
            dialog = Adw.Dialog(title="About", content_width=300, content_height=200)
            toolbar = Adw.ToolbarView()
            toolbar.add_top_bar(Adw.HeaderBar())
            dialog.set_child(toolbar)
            GLib.idle_add(lambda: dialog.present(window))
            return dialog

        def measure(dialog):
            for _ in range(30):  # the dialog animates in
                button = close_button(dialog)
                if button and button.get_width() > 0:
                    break
                settle(100)
            self.assertIsNotNone(button)
            self.assertGreater(button.get_width(), 0, "dialog not laid out")
            return button.get_width(), button.get_height()
        native, styled = self.both(make, measure)
        self.assertEqual(styled, native)

    def test_headerbar_heights_match_libadwaita(self):
        def make(window):
            toolbar = Adw.ToolbarView()
            header = Adw.HeaderBar()
            header.set_title_widget(Adw.WindowTitle(title="New Document", subtitle="~/Documents"))
            header.pack_start(Gtk.MenuButton(label="Open"))
            toolbar.add_top_bar(header)
            toolbar.add_top_bar(Adw.TabBar(view=Adw.TabView(), autohide=False))  # stacked top bars
            window.set_content(toolbar)
            return header
        def bottom(header):
            # Intide moves the stacked top bar's 3px top padding into the headerbar,
            # so compare where the headerbar ends, not its own height.
            ok, bounds = header.compute_bounds(header.get_root())
            self.assertTrue(ok)
            return bounds.origin.y + bounds.size.height
        native, styled = self.both(make, bottom)
        self.assertEqual(styled, native)


if __name__ == "__main__":
    unittest.main()
