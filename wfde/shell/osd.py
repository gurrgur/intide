"""Volume / brightness OSD above the taskbar (Windows 11 style pill)."""

from gi.repository import GLib, Gtk

from wfde.shell.surface import Edge, KB, Layer, layer_window


class OSD(Gtk.Window):
    def __init__(self, app):
        super().__init__(application=app)
        layer_window(self, layer=Layer.Layer.OVERLAY, anchors=(Edge.BOTTOM,), namespace="wfde-osd",
                     keyboard=KB.NONE, margins={Edge.BOTTOM: 24})
        self.set_can_target(False)
        box = Gtk.Box(spacing=12)
        box.add_css_class("osd-pill")
        self.icon = Gtk.Image(pixel_size=16)
        self.bar = Gtk.LevelBar(min_value=0, max_value=1, hexpand=True)
        self.bar.set_size_request(120, -1)
        self.value = Gtk.Label(width_chars=3, xalign=1)
        box.append(self.icon)
        box.append(self.bar)
        box.append(self.value)
        self.set_child(box)
        self._hide_id = 0

    def show_value(self, icon, fraction, monitor=None):
        if monitor is not None:
            Layer.set_monitor(self, monitor)
        self.icon.set_from_icon_name(icon)
        self.bar.set_value(max(0.0, min(1.0, fraction)))
        self.value.set_text(str(round(fraction * 100)))
        self.present()
        if self._hide_id:
            GLib.source_remove(self._hide_id)
        self._hide_id = GLib.timeout_add(1500, self._hide)

    def _hide(self):
        self._hide_id = 0
        self.set_visible(False)
        return False
