"""Layer-shell helpers and the flyout base class.

Flyouts (start menu, quick settings, calendar, ...) are layer surfaces on
the top layer. Each covers the output above the taskbar and is transparent
outside its panel, so clicking anywhere outside closes it, while taskbar
buttons keep working (and can toggle the flyout).
"""

import gi

try:
    import cairo
except ImportError:
    cairo = None

gi.require_version("Gtk", "4.0")
gi.require_version("Gtk4LayerShell", "1.0")
from gi.repository import Gdk, Gio, GLib, GObject, Gtk
from gi.repository import Gtk4LayerShell as Layer

Edge = Layer.Edge
KB = Layer.KeyboardMode

TASKBAR_HEIGHT = 40
# Flyouts draw their own 12px margin (room for the shadow), so the surface
# itself sits flush on the taskbar.
GAP = 0


def layer_window(win, *, layer=Layer.Layer.TOP, anchors=(), monitor=None, namespace="wfde",
                 keyboard=KB.NONE, exclusive=None, margins=None):
    Layer.init_for_window(win)
    Layer.set_layer(win, layer)
    Layer.set_namespace(win, namespace)
    for e in (Edge.TOP, Edge.BOTTOM, Edge.LEFT, Edge.RIGHT):
        Layer.set_anchor(win, e, e in anchors)
    if monitor is not None:
        Layer.set_monitor(win, monitor)
    Layer.set_keyboard_mode(win, keyboard)
    if exclusive == "auto":
        Layer.auto_exclusive_zone_enable(win)
    elif exclusive is not None:
        Layer.set_exclusive_zone(win, exclusive)
    for e, m in (margins or {}).items():
        Layer.set_margin(win, e, m)
    win.add_css_class("wfde-surface")
    return win


class FlyoutManager:
    """Only one flyout is open at a time."""

    current = None

    @classmethod
    def open(cls, flyout):
        from wfde.shell.previews import PreviewManager
        if PreviewManager._instance:
            PreviewManager._instance.cancel()
        if cls.current is not None and cls.current is not flyout:
            cls.current.close()
        cls.current = flyout

    @classmethod
    def closed(cls, flyout):
        if cls.current is flyout:
            cls.current = None

    @classmethod
    def close_current(cls):
        if cls.current is not None:
            cls.current.close()

    @classmethod
    def forget_monitor(cls, monitor):
        from wfde.shell.previews import PreviewManager
        previews = PreviewManager._instance
        if previews and previews.button and previews.button.tasklist.taskbar.monitor == monitor:
            previews.cancel()
        if cls.current is not None and cls.current.monitor == monitor:
            cls.current.close()


class Flyout(Gtk.Window):
    """Base for popup panels above the taskbar.

    The surface covers the whole output except the taskbar (exclusive zone
    0), is transparent, and closes when its empty part is clicked. So a click
    anywhere outside the panel closes it, while taskbar buttons keep working.

    side: "left", "right", "center", or "x" (left edge at @x).
    """

    __gsignals__ = {
        "opened": (GObject.SignalFlags.RUN_FIRST, None, ()),
        "closed": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    def __init__(self, namespace, side="right", keyboard=KB.EXCLUSIVE, css_class=None):
        super().__init__(application=Gio.Application.get_default())
        self.side = side
        self.monitor = None
        self.is_open = False
        self._layered = False
        self._namespace = namespace
        self._keyboard = keyboard
        self._open_source = 0
        self._close_source = 0
        self.connect("unmap", lambda *_: self._cancel_animations())
        app = self.get_application()
        if app is not None:
            app.connect("shutdown", lambda *_: self._finish_close())
        self.set_decorated(False)
        self.add_css_class("flyout-surface")
        self.content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, valign=Gtk.Align.END)
        self.content.add_css_class("flyout")
        if css_class:
            self.content.add_css_class(css_class)
        super().set_child(self.content)
        key = Gtk.EventControllerKey()
        key.connect("key-pressed", self._on_key)
        self.add_controller(key)
        click = Gtk.GestureClick(button=0)
        click.connect("pressed", self._on_press)
        self.add_controller(click)

    def set_body(self, widget):
        self.content.append(widget)

    def _on_key(self, ctl, keyval, code, state):
        if keyval == Gdk.KEY_Escape:
            self.close()
            return True
        return False

    def _on_press(self, gesture, n, x, y):
        ok, b = self.content.compute_bounds(self)
        if ok and b.origin.x <= x <= b.origin.x + b.size.width and b.origin.y <= y <= b.origin.y + b.size.height:
            return
        gesture.set_state(Gtk.EventSequenceState.CLAIMED)
        self.close()

    def _ensure_layer(self):
        if self._layered:
            return
        layer_window(self, layer=Layer.Layer.TOP, namespace=self._namespace, keyboard=self._keyboard,
                     anchors=(Edge.TOP, Edge.BOTTOM, Edge.LEFT, Edge.RIGHT), exclusive=0)
        self._layered = True

    def place(self, monitor, side=None, x=None):
        """Put the panel above the taskbar on @monitor."""
        self._ensure_layer()
        side = side or self.side
        Layer.set_monitor(self, monitor)
        c = self.content
        c.set_halign({"left": Gtk.Align.START, "x": Gtk.Align.START, "right": Gtk.Align.END}.get(
            side, Gtk.Align.CENTER))
        c.set_margin_start(max(0, int(x)) if side == "x" and x is not None else 0)

    def popup(self, monitor, side=None, x=None):
        if self.is_open and self.monitor == monitor:
            self.close()
            return
        FlyoutManager.open(self)
        self._cancel_animations()
        self.monitor = monitor
        self.place(monitor, side, x)
        Layer.set_keyboard_mode(self, self._keyboard)
        if self.get_surface() is not None:
            self.get_surface().set_input_region(None)
        self.content.set_sensitive(True)
        self.is_open = True
        self.on_open()
        if self.get_settings().get_property("gtk-enable-animations"):
            self.content.add_css_class("opening")
            self._open_source = GLib.timeout_add(300, self._end_open_anim)
        self.present()
        self.emit("opened")

    def _end_open_anim(self):
        self._open_source = 0
        self.content.remove_css_class("opening")
        return False

    def _cancel_animations(self):
        for name in ("_open_source", "_close_source"):
            source = getattr(self, name)
            if source:
                GLib.source_remove(source)
                setattr(self, name, 0)
        self.content.remove_css_class("opening")
        self.content.remove_css_class("closing")

    def _finish_close(self):
        self._cancel_animations()
        self.set_visible(False)
        return False

    def _dismiss_popovers(self, widget):
        child = widget.get_first_child()
        while child is not None:
            if isinstance(child, Gtk.Popover):
                child.popdown()
            self._dismiss_popovers(child)
            child = child.get_next_sibling()

    def toggle(self, monitor, side=None, x=None):
        if self.is_open and (monitor is None or self.monitor == monitor):
            self.close()
        else:
            self.popup(monitor or self.monitor, side, x)

    def close(self):
        if not self.is_open:
            return True
        self.is_open = False
        self._cancel_animations()
        # Keep only the visual tail: release keyboard, pointer input and child grabs now.
        Layer.set_keyboard_mode(self, KB.NONE)
        surface = self.get_surface()
        if surface is not None and cairo is not None:
            surface.set_input_region(cairo.Region())
        self._dismiss_popovers(self.content)
        self.set_focus(None)
        self.content.set_sensitive(False)
        # Without optional Pycairo, hide immediately rather than leave a click blocker.
        if cairo is not None and self.get_mapped() and self.get_settings().get_property("gtk-enable-animations"):
            self.content.add_css_class("closing")
            self._close_source = GLib.timeout_add(120, self._finish_close)
        else:
            self.set_visible(False)
        FlyoutManager.closed(self)
        self.on_close()
        self.emit("closed")
        return True

    # hooks
    def on_open(self):
        pass

    def on_close(self):
        pass


def clear(box):
    child = box.get_first_child()
    while child is not None:
        nxt = child.get_next_sibling()
        box.remove(child)
        child = nxt


def icon_button(icon, tooltip=None, css=None, callback=None):
    b = Gtk.Button(icon_name=icon)
    if tooltip:
        b.set_tooltip_text(tooltip)
    for c in (css or "").split():
        b.add_css_class(c)
    if callback:
        b.connect("clicked", lambda *_: callback())
    return b
