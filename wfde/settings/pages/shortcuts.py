"""Bluetooth & devices → Keyboard → Keyboard shortcuts.

Like GNOME Settings' keyboard shortcuts: every compositor shortcut by
category, a click records a new one, conflicts are offered to be replaced,
and custom shortcuts run a command. Everything is stored in wayfire.ini
(see wfde.common.keybinds), which Wayfire reloads live.
"""

from gi.repository import Adw, Gdk, GLib, Gtk

from wfde.common import keybinds as K
from wfde.common.ini import WayfireIni
from wfde.settings import widgets as W

_MOD_LABELS = {"super": "Super", "ctrl": "Ctrl", "alt": "Alt", "shift": "Shift"}
_MOD_MASKS = (("super", Gdk.ModifierType.SUPER_MASK), ("ctrl", Gdk.ModifierType.CONTROL_MASK),
              ("alt", Gdk.ModifierType.ALT_MASK), ("shift", Gdk.ModifierType.SHIFT_MASK))
_MOD_KEYVALS = {
    Gdk.KEY_Super_L: "super", Gdk.KEY_Super_R: "super", Gdk.KEY_Meta_L: "super", Gdk.KEY_Meta_R: "super",
    Gdk.KEY_Control_L: "ctrl", Gdk.KEY_Control_R: "ctrl", Gdk.KEY_Alt_L: "alt", Gdk.KEY_Alt_R: "alt",
    Gdk.KEY_Shift_L: "shift", Gdk.KEY_Shift_R: "shift",
}
# Keys that may be bound without a modifier (they don't type anything).
_PLAIN_OK = {"Print", "Pause", "Scroll_Lock", "Break", "Sys_Req", "Menu"}


def _store():
    return K.Store(WayfireIni())


def _keyval(code):
    """Keyval of a Linux key code on the first layout, unshifted."""
    display = Gdk.Display.get_default()
    if not display:
        return 0
    ok, keys, keyvals = display.map_keycode(code + 8)
    if not ok or not keyvals:
        return 0
    for k, v in zip(keys, keyvals):
        if k.group == 0 and k.level == 0:
            return v
    return keyvals[0]


# Media and hardware keys, which GTK labels by their raw XF86 names.
_KEY_LABELS = {
    "KEY_VOLUMEUP": "Volume Up", "KEY_VOLUMEDOWN": "Volume Down", "KEY_MUTE": "Mute",
    "KEY_MICMUTE": "Mic Mute", "KEY_PLAYPAUSE": "Play/Pause", "KEY_PLAY": "Play", "KEY_PAUSECD": "Pause",
    "KEY_STOPCD": "Stop", "KEY_NEXTSONG": "Next Track", "KEY_PREVIOUSSONG": "Previous Track",
    "KEY_BRIGHTNESSUP": "Brightness Up", "KEY_BRIGHTNESSDOWN": "Brightness Down",
    "KEY_CALC": "Calculator", "KEY_MAIL": "Mail", "KEY_WWW": "Browser", "KEY_SEARCH": "Search",
    "KEY_HOMEPAGE": "Home Page", "KEY_EJECTCD": "Eject", "KEY_SLEEP": "Sleep", "KEY_POWER": "Power",
}


def key_label(key):
    if key in _KEY_LABELS:
        return _KEY_LABELS[key]
    if key.startswith("KEY_KP") and key[6:].isdigit():
        return f"Num {key[6:]}"
    code = K.key_code(key)
    kv = _keyval(code) if code is not None else 0
    label = Gtk.accelerator_get_label(kv, 0) if kv else ""
    if not label:
        label = key[4:].replace("_", " ").title()
    return label


def label(binding):
    """Human text for a binding, e.g. "Super+Shift+S"; "Disabled" for none."""
    if not binding:
        return "Disabled"
    mods, key = K.parse(binding)
    parts = [_MOD_LABELS.get(m, m.title()) for m in K.MODIFIERS if m in mods]
    if key:
        parts.append(key_label(key))
    return "+".join(parts)


class CaptureDialog(Adw.Dialog):
    """Records one key combination. on_done(binding) gets "" to disable or the
    new binding; nothing is called on cancel."""

    def __init__(self, title, on_done):
        super().__init__(title="Set Shortcut", content_width=420)
        self.on_done = on_done
        self.pending_mods = None
        self.inhibited = None

        tv = Adw.ToolbarView()
        tv.add_top_bar(Adw.HeaderBar())
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12,
                      margin_top=18, margin_bottom=24, margin_start=24, margin_end=24)
        heading = Gtk.Label(wrap=True, justify=Gtk.Justification.CENTER)
        heading.set_markup(f"Enter the new shortcut for <b>{GLib.markup_escape_text(title)}</b>")
        box.append(heading)
        box.append(Gtk.Image(icon_name="input-keyboard-symbolic", pixel_size=96, margin_top=6, margin_bottom=6))
        self.hint = Gtk.Label(label="Press Esc to cancel or Backspace to disable the shortcut.", wrap=True,
                              justify=Gtk.Justification.CENTER)
        self.hint.add_css_class("dim-label")
        box.append(self.hint)
        tv.set_content(box)
        self.set_child(tv)

        keys = Gtk.EventControllerKey(propagation_phase=Gtk.PropagationPhase.CAPTURE)
        keys.connect("key-pressed", self._pressed)
        keys.connect("key-released", self._released)
        self.add_controller(keys)
        self.connect("map", self._inhibit)
        self.connect("closed", self._restore)

    # Compositor shortcuts would otherwise never reach the dialog.
    def _inhibit(self, *_):
        root = self.get_root()
        surface = root.get_surface() if root else None
        if isinstance(surface, Gdk.Toplevel):
            surface.inhibit_system_shortcuts(None)
            self.inhibited = surface

    def _restore(self, *_):
        if self.inhibited:
            self.inhibited.restore_system_shortcuts()
            self.inhibited = None

    def _finish(self, binding):
        self._restore()
        self.close()
        if binding is not None:
            self.on_done(binding)

    def _pressed(self, _ctrl, keyval, keycode, state):
        mods = {name for name, mask in _MOD_MASKS if state & mask}
        if keyval in _MOD_KEYVALS:
            self.pending_mods = mods | {_MOD_KEYVALS[keyval]}
            return True
        self.pending_mods = None
        if not mods and keyval == Gdk.KEY_Escape:
            self._finish(None)
            return True
        if not mods and keyval == Gdk.KEY_BackSpace:
            self._finish("")
            return True
        key = K.key_name(keycode - 8)
        if not key:
            return True
        name = Gdk.keyval_name(Gdk.keyval_to_lower(keyval)) or ""
        if not mods and not (name.startswith("XF86") or name in _PLAIN_OK or
                             (name.startswith("F") and name[1:].isdigit())):
            self.hint.set_text("Shortcuts need a modifier key such as Super, Ctrl or Alt.")
            return True
        self._finish(K.make(mods, key))
        return True

    def _released(self, _ctrl, keyval, _keycode, _state):
        # Super pressed and released alone (like the Start menu shortcut).
        if self.pending_mods == {"super"} and _MOD_KEYVALS.get(keyval) == "super":
            self._finish("<super>")
        self.pending_mods = None


class CustomDialog(Adw.Dialog):
    """Add or edit a custom shortcut. entry: (id, key, name, command, binding) or None."""

    def __init__(self, page, entry, on_saved):
        super().__init__(title="Edit Custom Shortcut" if entry else "Add Custom Shortcut", content_width=440)
        self.page, self.entry, self.on_saved = page, entry, on_saved
        cid, key, name, command, binding = entry or (None, None, "", "", None)
        self.binding = binding

        tv = Adw.ToolbarView()
        header = Adw.HeaderBar(show_end_title_buttons=False, show_start_title_buttons=False)
        cancel = Gtk.Button(label="Cancel")
        cancel.connect("clicked", lambda *_: self.close())
        header.pack_start(cancel)
        self.save = Gtk.Button(label="Save" if entry else "Add")
        self.save.add_css_class("suggested-action")
        self.save.connect("clicked", self._save)
        header.pack_end(self.save)
        tv.add_top_bar(header)

        pp = Adw.PreferencesPage()
        g = Adw.PreferencesGroup()
        self.name = W.row(Adw.EntryRow, "Name")
        self.name.set_text(name)
        self.command = W.row(Adw.EntryRow, "Command")
        self.command.set_text(command)
        self.shortcut = W.row(Adw.ActionRow, "Shortcut", activatable=True)
        self.shortcut_label = Gtk.Label(label=label(binding) if binding else "Set Shortcut…")
        self.shortcut_label.add_css_class("dim-label")
        self.shortcut.add_suffix(self.shortcut_label)
        self.shortcut.connect("activated", self._capture)
        for w in (self.name, self.command, self.shortcut):
            g.add(w)
            if isinstance(w, Adw.EntryRow):
                w.connect("changed", lambda *_: self._validate())
        pp.add(g)
        if entry:
            g2 = Adw.PreferencesGroup()
            rm = Gtk.Button(label="Remove Custom Shortcut", halign=Gtk.Align.CENTER)
            rm.add_css_class("destructive-action")
            rm.add_css_class("pill")
            rm.connect("clicked", self._remove)
            g2.add(rm)
            pp.add(g2)
        tv.set_content(pp)
        self.set_child(tv)
        self._validate()

    def _validate(self):
        self.save.set_sensitive(bool(self.name.get_text().strip() and self.command.get_text().strip()))

    def _capture(self, *_):
        title = self.name.get_text().strip() or "the custom shortcut"

        def done(b):
            exclude = ("command", self.entry[1]) if self.entry else ("", "")
            self.page.check_conflict(b, exclude, title, lambda: self._set(b), parent=self)
        CaptureDialog(title, done).present(self)

    def _set(self, b):
        self.binding = b or None
        self.shortcut_label.set_text(label(self.binding) if self.binding else "Set Shortcut…")

    def _save(self, *_):
        store = _store()
        cid, key = (self.entry[0], self.entry[1]) if self.entry else (store.new_custom_id(), None)
        store.set_custom(cid, self.name.get_text().strip(), self.command.get_text().strip(), self.binding, key)
        store.ini.save()
        self.close()
        self.on_saved()

    def _remove(self, *_):
        store = _store()
        store.remove_custom(self.entry[0], self.entry[1])
        store.ini.save()
        self.close()
        self.on_saved()


class ShortcutsPage(Adw.PreferencesPage):
    def __init__(self):
        super().__init__()
        self.rows = []      # (row, group, search text)
        self.groups = []

        search = W.group(self)
        self.search = Gtk.SearchEntry(placeholder_text="Search shortcuts", hexpand=True)
        self.search.connect("search-changed", lambda *_: self._filter())
        search.add(self.search)

        for category, items in K.SHORTCUTS:
            g = W.group(self, category)
            self.groups.append(g)
            for section, key, title, default in items:
                self._shortcut_row(g, section, key, title, default)

        self.custom = W.group(self, "Custom shortcuts", "Run a command with a key combination")
        self.custom_rows = []
        self._fill_customs()

        bottom = W.group(self)
        reset = Gtk.Button(label="Reset All…", halign=Gtk.Align.CENTER)
        reset.add_css_class("pill")
        reset.connect("clicked", self._reset_all)
        bottom.add(reset)

    # ---- rows ------------------------------------------------------------------

    def _shortcut_row(self, g, section, key, title, default):
        r = W.row(Adw.ActionRow, title, activatable=True)
        lbl = Gtk.Label(valign=Gtk.Align.CENTER)
        lbl.add_css_class("dim-label")
        undo = Gtk.Button(icon_name="edit-undo-symbolic", valign=Gtk.Align.CENTER,
                          tooltip_text="Reset to default")
        undo.add_css_class("flat")
        r.add_suffix(undo)
        r.add_suffix(lbl)
        default_binding = K.split(default)[0]

        def refresh():
            b = _store().binding(section, key, default)
            lbl.set_text(label(b))
            undo.set_visible(b != default_binding)
        r.refresh = refresh
        refresh()

        def set_binding(b):
            store = _store()
            store.set_binding(section, key, b or None, default)
            store.ini.save()
            self.refresh_all()

        def capture(*_):
            CaptureDialog(title, lambda b: self.check_conflict(
                b, (section, key), title, lambda: set_binding(b))).present(self)
        r.connect("activated", capture)
        undo.connect("clicked", lambda *_: self.check_conflict(
            default_binding, (section, key), title, lambda: set_binding(default_binding)))
        g.add(r)
        self.rows.append((r, g, f"{title} {g.get_title()}".lower()))

    def _fill_customs(self):
        for r in self.custom_rows:
            self.custom.remove(r)
            self.rows = [t for t in self.rows if t[0] is not r]
        self.custom_rows.clear()
        for entry in _store().customs():
            cid, key, name, command, binding = entry
            r = W.row(Adw.ActionRow, name, subtitle=command, activatable=True)
            r.set_subtitle_lines(1)
            lbl = Gtk.Label(label=label(binding), valign=Gtk.Align.CENTER)
            lbl.add_css_class("dim-label")
            r.add_suffix(lbl)
            r.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
            r.connect("activated", lambda *_, e=entry: CustomDialog(self, e, self.refresh_all).present(self))
            self.custom.add(r)
            self.custom_rows.append(r)
            self.rows.append((r, self.custom, f"{name} {command} custom".lower()))
        add = W.row(Adw.ButtonRow if hasattr(Adw, "ButtonRow") else Adw.ActionRow, "Add Shortcut")
        if isinstance(add, Adw.ActionRow):
            add.set_activatable(True)
            add.add_prefix(Gtk.Image(icon_name="list-add-symbolic"))
        else:
            add.set_start_icon_name("list-add-symbolic")
        add.connect("activated", lambda *_: CustomDialog(self, None, self.refresh_all).present(self))
        self.custom.add(add)
        self.custom_rows.append(add)
        self._filter()

    def refresh_all(self):
        for r, _, _ in self.rows:
            if hasattr(r, "refresh"):
                r.refresh()
        self._fill_customs()

    def _filter(self):
        text = self.search.get_text().strip().lower()
        shown = set()
        for r, g, hay in self.rows:
            visible = not text or all(w in hay for w in text.split())
            r.set_visible(visible)
            if visible:
                shown.add(g)
        for g in self.groups:
            g.set_visible(g in shown)
        self.custom.set_visible(not text or self.custom in shown)
        for r in self.custom_rows[-1:]:
            r.set_visible(not text)

    # ---- conflicts and reset ------------------------------------------------------

    def check_conflict(self, binding, exclude, title, apply, parent=None):
        """Run apply(), first asking to take the binding away from another shortcut."""
        clash = _store().conflict(binding, exclude) if binding else None
        if not clash:
            apply()
            return
        section, key, other = clash
        if any((section, key) == (s, k) for s, k, _, _ in K.RESERVED):
            d = Adw.AlertDialog(heading="Shortcut Not Available",
                                body=f"{label(binding)} is reserved for “{other}”.")
            d.add_response("ok", "OK")
            d.present(parent or self)
            return
        d = Adw.AlertDialog(heading="Replace Shortcut?",
                            body=f"{label(binding)} is already used for “{other}”. "
                                 f"Replacing it will disable “{other}”.")
        d.add_response("cancel", "Cancel")
        d.add_response("replace", "Replace")
        d.set_response_appearance("replace", Adw.ResponseAppearance.DESTRUCTIVE)

        def response(_d, rid):
            if rid != "replace":
                return
            store = _store()
            store.set_binding(section, key, None)
            store.ini.save()
            apply()
            self.refresh_all()
        d.connect("response", response)
        d.present(parent or self)

    def _reset_all(self, *_):
        d = Adw.AlertDialog(heading="Reset All Shortcuts?",
                            body="All built-in shortcuts go back to their defaults. Custom shortcuts are kept.")
        d.add_response("cancel", "Cancel")
        d.add_response("reset", "Reset All")
        d.set_response_appearance("reset", Adw.ResponseAppearance.DESTRUCTIVE)

        def response(_d, rid):
            if rid != "reset":
                return
            store = _store()
            for _, items in K.SHORTCUTS:
                for section, key, _, default in items:
                    store.set_binding(section, key, K.split(default)[0], default)
            store.ini.save()
            self.refresh_all()
        d.connect("response", response)
        d.present(self)


def build():
    return ShortcutsPage()
