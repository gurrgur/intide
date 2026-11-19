"""Wallpaper surface per monitor, with the desktop right-click menu."""

import os

from gi.repository import Gdk, Gio, GLib, Gtk

from wfde.common.config import Config
from wfde.shell.surface import Edge, KB, Layer, layer_window

FIT = {"fill": Gtk.ContentFit.COVER, "fit": Gtk.ContentFit.CONTAIN, "stretch": Gtk.ContentFit.FILL,
       "center": Gtk.ContentFit.SCALE_DOWN}

_texture_cache = {}
_color_provider = None


def _set_color(color):
    global _color_provider
    if _color_provider is None:
        _color_provider = Gtk.CssProvider()
        Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), _color_provider,
                                                  Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION + 1)
    _color_provider.load_from_string(f"window.desktop {{ background: {color}; }}")


def _texture(path):
    try:
        mtime = os.path.getmtime(path)
    except OSError:
        return None
    key = (path, mtime)
    if key not in _texture_cache:
        _texture_cache.clear()
        try:
            _texture_cache[key] = Gdk.Texture.new_from_filename(path)
        except GLib.Error as e:
            print(f"wfde: wallpaper {path}: {e.message}")
            _texture_cache[key] = None
    return _texture_cache[key]


class Desktop(Gtk.Window):
    def __init__(self, shell, monitor):
        super().__init__(application=shell.app)
        self.shell = shell
        layer_window(self, layer=Layer.Layer.BACKGROUND, anchors=(Edge.TOP, Edge.BOTTOM, Edge.LEFT, Edge.RIGHT),
                     monitor=monitor, namespace="wfde-desktop", keyboard=KB.NONE, exclusive=-1)
        self.add_css_class("desktop")
        self.picture = Gtk.Picture(can_shrink=True, hexpand=True, vexpand=True)
        self.set_child(self.picture)
        self.cfg = Config.get()
        self.cfg.connect("changed", lambda c, k: k.startswith("appearance") and self.update())
        rc = Gtk.GestureClick(button=3)
        rc.connect("pressed", self._menu)
        self.add_controller(rc)
        self._pop = None
        self.update()
        self.present()

    def update(self):
        a = self.cfg["appearance"]
        path = os.path.expanduser(a.get("wallpaper") or "")
        tex = _texture(path) if path else None
        if tex is None:
            for cand in ("/usr/share/backgrounds/gnome/adwaita-d.jpg", "/usr/share/backgrounds/gnome/adwaita-l.jpg",
                         "/usr/share/backgrounds/default.png"):
                if not path and os.path.exists(cand):
                    tex = _texture(cand)
                    break
        self.picture.set_paintable(tex)
        self.picture.set_content_fit(FIT.get(a.get("wallpaper_mode"), Gtk.ContentFit.COVER))
        _set_color(a.get("wallpaper_color") or "#1c3f6e")

    def _menu(self, gesture, n, x, y):
        from wfde.common.apps import launch_preferred, spawn
        menu = Gio.Menu()
        actions = Gio.SimpleActionGroup()
        for name, label, cb in (
            ("display", "Display settings", lambda: spawn(["wfde-settings", "display"])),
            ("personalize", "Personalize", lambda: spawn(["wfde-settings", "background"])),
            ("terminal", "Open in Terminal", lambda: launch_preferred("terminal")),
        ):
            act = Gio.SimpleAction.new(name, None)
            act.connect("activate", lambda *_, cb=cb: cb())
            actions.add_action(act)
            menu.append(label, f"desk.{name}")
        self.insert_action_group("desk", actions)
        if self._pop is not None:
            self._pop.unparent()
        pop = Gtk.PopoverMenu.new_from_model(menu)
        pop.set_has_arrow(False)
        pop.add_css_class("wfde-menu")
        pop.set_parent(self.picture)
        r = Gdk.Rectangle()
        r.x, r.y, r.width, r.height = int(x), int(y), 1, 1
        pop.set_pointing_to(r)
        pop.set_position(Gtk.PositionType.BOTTOM)
        # GTK centers bottom popovers on the anchor; measure contents, including CSS padding.
        width = pop.get_first_child().measure(Gtk.Orientation.HORIZONTAL, -1).natural
        pop.set_offset(width // 2, 0)
        self._pop = pop
        pop.popup()
