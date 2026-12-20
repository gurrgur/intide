"""Builders for settings rows bound to intide config, the labwc profile or GSettings."""

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gio, GLib, Gtk  # noqa: E402

from intide.common.config import Config
from intide.common.ini import compositor_config


def page(title=None, icon=None):
    p = Adw.PreferencesPage()
    if title:
        p.set_title(title)
    if icon:
        p.set_icon_name(icon)
    return p


def row(cls, title, **props):
    """A preferences row with plain-text title (no markup: SSIDs, device
    names and "&" show as they are). The title is set after use-markup."""
    r = cls(**props)
    r.set_use_markup(False)
    r.set_title(title or "")
    return r


def searchable(combo):
    """Make a ComboRow with a Gtk.StringList model filterable by typing.
    Search needs an expression that yields each item's string; match anywhere
    in the text, not just at the start."""
    combo.set_expression(Gtk.PropertyExpression.new(Gtk.StringObject, None, "string"))
    combo.set_search_match_mode(Gtk.StringFilterMatchMode.SUBSTRING)
    combo.set_enable_search(True)
    combo.add_css_class("wide-combo")

    # Adw's default popup rows ellipsize long names; show them in full.
    def setup(_f, item):
        lbl = Gtk.Label(xalign=0, wrap=True, max_width_chars=50)
        item.set_child(lbl)

    def bind(_f, item):
        item.get_child().set_text(item.get_item().get_string())
    factory = Gtk.SignalListItemFactory()
    factory.connect("setup", setup)
    factory.connect("bind", bind)
    combo.set_list_factory(factory)
    return combo


def esc(text):
    return GLib.markup_escape_text(text) if text else text


def group(parent, title=None, description=None, suffix=None):
    g = Adw.PreferencesGroup()
    if title:
        g.set_title(esc(title))
    if description:
        g.set_description(esc(description))
    if suffix:
        g.set_header_suffix(suffix)
    parent.add(g)
    return g


def nav_row(g, title, subtitle, icon, callback):
    r = row(Adw.ActionRow, title, subtitle=subtitle or "", activatable=True)
    if icon:
        r.add_prefix(Gtk.Image(icon_name=icon))
    r.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
    r.connect("activated", lambda *_: callback())
    g.add(r)
    return r


def info_row(g, title, value, selectable=True):
    r = row(Adw.ActionRow, title)
    lbl = Gtk.Label(label=str(value), selectable=selectable, wrap=True, xalign=1,
                    natural_wrap_mode=Gtk.NaturalWrapMode.NONE, max_width_chars=48)
    lbl.add_css_class("dim-label")
    r.add_suffix(lbl)
    g.add(r)
    return r


# ---- value sources -----------------------------------------------------------

class Binding:
    """get()/set(value)/watch(callback) over one stored setting."""

    available = True

    def get(self):
        raise NotImplementedError

    def set(self, value):
        raise NotImplementedError

    def watch(self, cb):
        pass


class ConfigKey(Binding):
    def __init__(self, key):
        self.key = key
        self.cfg = Config.get()

    def get(self):
        return self.cfg.lookup(self.key)

    def set(self, value):
        self.cfg.set(self.key, value)

    def watch(self, cb):
        self.cfg.connect("changed", lambda c, k: k == self.key and cb())


class IniKey(Binding):
    """A compositor preference, e.g. IniKey("input/natural_scroll", bool)."""

    def __init__(self, option, kind=str, default=None):
        self.section, self.key = option.split("/", 1)
        self.kind = kind
        self.default = default

    @property
    def available(self):
        ini = compositor_config()
        return not hasattr(ini, "supports") or ini.supports(self.section, self.key)

    def get(self):
        raw = compositor_config().get(self.section, self.key)
        if raw is None:
            return self.default
        try:
            if self.kind is bool:
                return raw.strip().lower() in ("true", "1", "yes")
            return self.kind(raw)
        except ValueError:
            return self.default

    def set(self, value):
        ini = compositor_config()
        if self.kind is bool:
            value = "true" if value else "false"
        elif self.kind is float:
            value = f"{value:.6f}"
        ini.set(self.section, self.key, value)
        ini.save()


class GSetting(Binding):
    def __init__(self, schema, key):
        self.key = key
        source = Gio.SettingsSchemaSource.get_default()
        schema_obj = source.lookup(schema, True) if source is not None else None
        self.s = Gio.Settings.new_full(schema_obj, None, None) if schema_obj is not None else None

    @property
    def available(self):
        return self.s is not None and self.key in self.s.props.settings_schema.list_keys()

    def get(self):
        return self.s.get_value(self.key).unpack() if self.available else None

    def set(self, value):
        if not self.available:
            return
        v = self.s.get_value(self.key)
        self.s.set_value(self.key, GLib.Variant(v.get_type_string(), value))

    def watch(self, cb):
        if self.available:
            self.s.connect(f"changed::{self.key}", lambda *_: cb())


# ---- rows ---------------------------------------------------------------------

def _availability(r, binding):
    if not binding.available:
        r.set_sensitive(False)
        r.set_subtitle("Unavailable with this compositor")


def _save(binding, value, widget):
    try:
        binding.set(value)
        return True
    except (OSError, ValueError, NotImplementedError) as error:
        toast(widget, str(error))
        return False


def switch_row(g, title, binding, subtitle=None, on_change=None):
    r = row(Adw.SwitchRow, title, subtitle=subtitle or "")
    r._binding = binding  # keep watchers (GSettings objects) alive with the row
    _availability(r, binding)
    r.set_active(bool(binding.get()))
    busy = [False]

    def changed(*_):
        if busy[0] or r.get_active() == bool(binding.get()):
            return
        if not _save(binding, r.get_active(), r):
            refresh()
            return
        if on_change:
            on_change(r.get_active())
    r.connect("notify::active", changed)

    def refresh():
        busy[0] = True
        r.set_active(bool(binding.get()))
        busy[0] = False
    binding.watch(refresh)
    g.add(r)
    return r


def combo_row(g, title, binding, options, subtitle=None, on_change=None):
    """options: list of (value, label)."""
    r = row(Adw.ComboRow, title, subtitle=subtitle or "")
    r._binding = binding
    _availability(r, binding)
    r.set_model(Gtk.StringList.new([label for _, label in options]))
    values = [v for v, _ in options]
    busy = [False]

    def refresh():
        busy[0] = True
        cur = binding.get()
        r.set_selected(values.index(cur) if cur in values else Gtk.INVALID_LIST_POSITION)
        busy[0] = False
    refresh()

    def changed(*_):
        if busy[0]:
            return
        i = r.get_selected()
        if 0 <= i < len(values) and values[i] != binding.get():
            if not _save(binding, values[i], r):
                refresh()
                return
            if on_change:
                on_change(values[i])
    r.connect("notify::selected", changed)
    binding.watch(refresh)
    g.add(r)
    return r


def scale_row(g, title, binding, lo, hi, step, subtitle=None, marks=None, fmt=None, digits=0, debounce=150):
    r = row(Adw.ActionRow, title, subtitle=subtitle or "")
    _availability(r, binding)
    sc = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, lo, hi, step)
    sc.set_size_request(260, -1)
    sc.set_valign(Gtk.Align.CENTER)
    sc.set_digits(digits)
    sc.set_draw_value(fmt is not None)
    if fmt:
        sc.set_format_value_func(lambda s, v: fmt(v))
        sc.set_value_pos(Gtk.PositionType.LEFT)
    for v, label in (marks or []):
        sc.add_mark(v, Gtk.PositionType.BOTTOM, label)
    v = binding.get()
    sc.set_value(v if v is not None else lo)
    pending = [0]

    def commit():
        pending[0] = 0
        if not _save(binding, round(sc.get_value(), 6) if digits else int(round(sc.get_value())), r):
            v = binding.get()
            sc.set_value(v if v is not None else lo)
        return False

    def changed(*_):
        if pending[0]:
            GLib.source_remove(pending[0])
            pending[0] = 0
        v = binding.get()
        if sc.get_value() == min(hi, max(lo, v if v is not None else lo)):
            return
        pending[0] = GLib.timeout_add(debounce, commit)
    sc.connect("value-changed", changed)
    r.add_suffix(sc)
    g.add(r)
    return r


def spin_row(g, title, binding, lo, hi, step, subtitle=None, debounce=400):
    r = Adw.SpinRow.new_with_range(lo, hi, step)
    r.set_use_markup(False)
    r.set_title(title)
    if subtitle:
        r.set_subtitle(subtitle)
    v = binding.get()
    r.set_value(v if v is not None else lo)
    _availability(r, binding)
    pending = [0]

    def commit():
        pending[0] = 0
        if not _save(binding, int(r.get_value()), r):
            v = binding.get()
            r.set_value(v if v is not None else lo)
        return False

    def changed(*_):
        # Saved once clicking or typing pauses: a save reconfigures the
        # compositor, which must not stall it while a +/- button is held.
        if pending[0]:
            GLib.source_remove(pending[0])
            pending[0] = 0
        v = binding.get()
        if r.get_value() == min(hi, max(lo, v if v is not None else lo)):
            return
        pending[0] = GLib.timeout_add(debounce, commit)

    def flush(*_):
        if pending[0]:
            GLib.source_remove(pending[0])
            commit()
    r.connect("notify::value", changed)
    r.connect("unrealize", flush)
    g.add(r)
    return r


def entry_row(g, title, binding, apply_on="apply"):
    r = row(Adw.EntryRow, title, show_apply_button=True)
    r.set_text(binding.get() or "")
    _availability(r, binding)
    r.connect("apply", lambda *_: _save(binding, r.get_text(), r))
    g.add(r)
    return r


TIMEOUTS = [(60, "1 minute"), (120, "2 minutes"), (180, "3 minutes"), (300, "5 minutes"),
            (600, "10 minutes"), (900, "15 minutes"), (1200, "20 minutes"), (1800, "30 minutes"),
            (2700, "45 minutes"), (3600, "1 hour"), (7200, "2 hours"), (0, "Never")]


def toast(widget, text):
    w = widget.get_root()
    overlay = getattr(w, "toast_overlay", None)
    if overlay:
        overlay.add_toast(Adw.Toast(title=text, timeout=3))
