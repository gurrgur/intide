"""Bluetooth & devices → Keyboard → Keyboard shortcuts.

Like GNOME Settings' keyboard shortcuts: every compositor shortcut by
category, a click records a new one, conflicts are offered to be replaced,
and custom shortcuts run a command. Everything is stored as keybinds in
labwc's rc.xml through the labwc profile editor (see intide.common.keybinds),
and labwc reloads it live.
"""

from gi.repository import Adw, Gdk, GLib, Gtk

from intide.common import keybinds as K
from intide.common.labwc_config import LabwcConfig
from intide.settings import widgets as W

_MOD_LABELS = {"W": "Super", "C": "Ctrl", "A": "Alt", "S": "Shift", "H": "Hyper", "M": "Meta",
               "Mod1": "Alt", "Mod3": "Hyper", "Mod4": "Super", "Mod5": "Meta"}
_MOD_MASKS = (("W", Gdk.ModifierType.SUPER_MASK), ("C", Gdk.ModifierType.CONTROL_MASK),
              ("A", Gdk.ModifierType.ALT_MASK), ("S", Gdk.ModifierType.SHIFT_MASK))
_MOD_KEYVALS = {
    Gdk.KEY_Super_L: "W", Gdk.KEY_Super_R: "W", Gdk.KEY_Meta_L: "W", Gdk.KEY_Meta_R: "W",
    Gdk.KEY_Control_L: "C", Gdk.KEY_Control_R: "C", Gdk.KEY_Alt_L: "A", Gdk.KEY_Alt_R: "A",
    Gdk.KEY_Shift_L: "S", Gdk.KEY_Shift_R: "S",
}


def _keyval(keycode):
    """Keyval of a hardware key code on the first layout, unshifted."""
    display = Gdk.Display.get_default()
    if not display:
        return 0
    ok, keys, keyvals = display.map_keycode(keycode)
    if not ok or not keyvals:
        return 0
    for k, v in zip(keys, keyvals):
        if k.group == 0 and k.level == 0:
            return v
    return keyvals[0]


def key_label(keysym):
    kv = Gdk.keyval_from_name(keysym)
    if kv in _MOD_KEYVALS:
        return _MOD_LABELS[_MOD_KEYVALS[kv]]
    label = Gtk.accelerator_get_label(kv, 0) if kv not in (0, Gdk.KEY_VoidSymbol) else ""
    return label or keysym.replace("_", " ")


def label(keys):
    """Human text for labwc keys, e.g. "Super+Shift+S"; "Disabled" for none."""
    if isinstance(keys, str):
        keys = [keys]
    labels = []
    for key in keys or ():
        mods, keysym = K.parse(key)
        text = "+".join([_MOD_LABELS.get(m, m) for m in mods] + [key_label(keysym)])
        if text not in labels:
            labels.append(text)
    return ", ".join(labels) or "Disabled"


class CaptureDialog(Adw.Dialog):
    """Records one key combination. on_done(keys) gets [] to disable or the
    new labwc keys; nothing is called on cancel."""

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

    def _finish(self, keys):
        self._restore()
        self.close()
        if keys is not None:
            self.on_done(keys)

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
            self._finish([])
            return True
        # labwc matches the key's keysyms, so name it as unshifted.
        name = Gdk.keyval_name(_keyval(keycode) or Gdk.keyval_to_lower(keyval))
        if not name:
            return True
        key = K.recorded(name, mods)
        if not key:
            self.hint.set_text("Shortcuts need a modifier key such as Super, Ctrl or Alt.")
            return True
        self._finish([key])
        return True

    def _released(self, _ctrl, keyval, _keycode, _state):
        # Super pressed and released alone (like the Start menu shortcut).
        if self.pending_mods == {"W"} and _MOD_KEYVALS.get(keyval) == "W":
            self._finish(["Super_L", "Super_R"])
        self.pending_mods = None


class CustomDialog(Adw.Dialog):
    """Add or edit a custom shortcut. index: its position in
    LabwcConfig.custom_shortcuts(), or None to add one."""

    def __init__(self, page, index):
        entry = page.config.custom_shortcuts()[index] if index is not None else None
        super().__init__(title="Edit Custom Shortcut" if entry else "Add Custom Shortcut", content_width=440)
        self.page, self.index = page, index
        self.take = None  # Frees the key from other shortcuts on save.
        entry = entry or {"name": "", "command": "", "key": None}
        name, command, self.binding = entry["name"], entry["command"], entry["key"]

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
        self.shortcut_label = Gtk.Label(label=label(self.binding) if self.binding else "Set Shortcut…")
        self.shortcut_label.add_css_class("dim-label")
        self.shortcut.add_suffix(self.shortcut_label)
        self.shortcut.connect("activated", self._capture)
        for w in (self.name, self.command, self.shortcut):
            g.add(w)
            if isinstance(w, Adw.EntryRow):
                w.connect("changed", lambda *_: self._validate())
        pp.add(g)
        if index is not None:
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
        name = self.name.get_text().strip()
        # The editor keeps the name in an XML comment, which cannot hold "--".
        self.save.set_sensitive(bool(name and "--" not in name and self.command.get_text().strip()))

    def _capture(self, *_):
        title = self.name.get_text().strip() or "the custom shortcut"

        def done(keys):
            keys = keys[:1]  # One key per custom shortcut.
            self.page.check_conflict(keys, title, lambda take: self._set(keys, take), custom=self.index, parent=self)
        CaptureDialog(title, done).present(self)

    def _set(self, keys, take):
        self.take = take
        self.binding = keys[0] if keys else None
        self.shortcut_label.set_text(label(self.binding) if self.binding else "Set Shortcut…")

    def _change(self, edit):
        """Save edit(custom shortcuts) and close."""
        def apply(config):
            if self.take:
                self.take(config)
            shortcuts = config.custom_shortcuts()
            edit(shortcuts)
            config.set_custom_shortcuts(shortcuts)
        if self.page.change(apply):
            self.close()

    def _save(self, *_):
        entry = {"name": self.name.get_text().strip(), "command": self.command.get_text().strip(),
                 "key": self.binding}

        def edit(shortcuts):
            if self.index is None:
                shortcuts.append(entry)
            else:
                shortcuts[self.index] = entry
        self._change(edit)

    def _remove(self, *_):
        self.take = None
        self._change(lambda shortcuts: shortcuts.pop(self.index))


class ShortcutsPage(Adw.PreferencesPage):
    def __init__(self):
        super().__init__()
        self.config = LabwcConfig()
        self.rows = []      # (row, group, search text)
        self.groups = []

        search = W.group(self)
        self.search = Gtk.SearchEntry(placeholder_text="Search shortcuts", hexpand=True)
        self.search.connect("search-changed", lambda *_: self._filter())
        search.add(self.search)

        available = self.config.shortcuts()
        for category, items in K.SHORTCUTS:
            g = W.group(self, category)
            self.groups.append(g)
            for sid, title in items:
                if sid in available:
                    self._shortcut_row(g, sid, title)

        self.custom = W.group(self, "Custom shortcuts", "Run a command with a key combination")
        self.custom_rows = []
        self._fill_customs()

        bottom = W.group(self)
        reset = Gtk.Button(label="Reset All…", halign=Gtk.Align.CENTER)
        reset.add_css_class("pill")
        reset.connect("clicked", self._reset_all)
        bottom.add(reset)

    # ---- rows ------------------------------------------------------------------

    def _shortcut_row(self, g, sid, title):
        r = W.row(Adw.ActionRow, title, activatable=True)
        lbl = Gtk.Label(valign=Gtk.Align.CENTER)
        lbl.add_css_class("dim-label")
        undo = Gtk.Button(icon_name="edit-undo-symbolic", valign=Gtk.Align.CENTER,
                          tooltip_text="Reset to default")
        undo.add_css_class("flat")
        r.add_suffix(undo)
        r.add_suffix(lbl)

        def refresh():
            shortcut = self.config.shortcuts().get(sid, {"keys": [], "is_default": True})
            lbl.set_text(label(shortcut["keys"]))
            undo.set_visible(not shortcut["is_default"])
        r.refresh = refresh
        refresh()

        def set_keys(keys):
            self.check_conflict(keys, title, lambda take: self.change(
                lambda c: (take(c), c.set_shortcut(sid, keys))), shortcut=sid)
        r.connect("activated", lambda *_: CaptureDialog(title, set_keys).present(self))
        undo.connect("clicked", lambda *_: set_keys(self.config.shortcuts()[sid]["default"]))
        g.add(r)
        self.rows.append((r, g, f"{title} {g.get_title()}".lower()))

    def _fill_customs(self):
        for r in self.custom_rows:
            self.custom.remove(r)
            self.rows = [t for t in self.rows if t[0] is not r]
        self.custom_rows.clear()
        for index, entry in enumerate(self.config.custom_shortcuts()):
            name, command = entry["name"], entry["command"]
            r = W.row(Adw.ActionRow, name, subtitle=command, activatable=True)
            r.set_subtitle_lines(1)
            lbl = Gtk.Label(label=label(entry["key"]), valign=Gtk.Align.CENTER)
            lbl.add_css_class("dim-label")
            r.add_suffix(lbl)
            r.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
            r.connect("activated", lambda *_, i=index: CustomDialog(self, i).present(self))
            self.custom.add(r)
            self.custom_rows.append(r)
            self.rows.append((r, self.custom, f"{name} {command} custom".lower()))
        add = W.row(Adw.ButtonRow if hasattr(Adw, "ButtonRow") else Adw.ActionRow, "Add Shortcut")
        if isinstance(add, Adw.ActionRow):
            add.set_activatable(True)
            add.add_prefix(Gtk.Image(icon_name="list-add-symbolic"))
        else:
            add.set_start_icon_name("list-add-symbolic")
        add.connect("activated", lambda *_: CustomDialog(self, None).present(self))
        self.custom.add(add)
        self.custom_rows.append(add)
        self._filter()

    def refresh_all(self):
        try:
            self.config = LabwcConfig()
        except (OSError, ValueError) as error:
            W.toast(self, str(error))
        for r, _, _ in self.rows:
            if hasattr(r, "refresh"):
                r.refresh()
        self._fill_customs()

    def change(self, apply):
        """Save apply(config) at once; False (and a toast) when it fails."""
        try:
            apply(self.config)
            self.config.save()
            ok = True
        except (OSError, ValueError, NotImplementedError) as error:
            W.toast(self, str(error))
            ok = False
        self.refresh_all()
        return ok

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

    def _owner(self, kb):
        if kb["shortcut"]:
            return K.TITLES.get(kb["shortcut"], kb["shortcut"])
        if kb["labwc_default"]:
            return f"labwc’s {kb['action']}"
        return self.config.custom_shortcuts()[kb["custom"]]["name"]

    def check_conflict(self, keys, title, proceed, shortcut=None, custom=None, parent=None):
        """Call proceed(take) unless keys clash with other shortcuts and the
        user declines to replace them; take(config) frees the keys. Key
        bindings Settings does not manage are never replaced."""
        try:
            found = self.config.conflicts(keys, shortcut, custom)
        except (OSError, ValueError) as error:
            W.toast(self, str(error))
            return
        clashes = [(key, kb) for key, kb in zip(keys, found) if kb]
        if not clashes:
            proceed(lambda _config: None)
            return
        available = self.config.shortcuts()
        foreign = [(key, kb) for key, kb in clashes
                   if kb["shortcut"] not in available and kb["custom"] is None and not kb["labwc_default"]]
        if foreign:
            key, kb = foreign[0]
            d = Adw.AlertDialog(heading="Shortcut Not Available",
                                body=f"{label(key)} is used by another key binding (“{kb['action']}”).")
            d.add_response("ok", "OK")
            d.present(parent or self)
            return
        key, kb = clashes[0]
        other = self._owner(kb)
        d = Adw.AlertDialog(heading="Replace Shortcut?",
                            body=f"{label(key)} is already used for “{other}”. "
                                 f"Replacing it will remove it from “{other}”.")
        d.add_response("cancel", "Cancel")
        d.add_response("replace", "Replace")
        d.set_response_appearance("replace", Adw.ResponseAppearance.DESTRUCTIVE)

        def take(config):
            for key, kb in clashes:
                if kb["labwc_default"]:
                    config.unbind_default(kb["key"])
                elif kb["shortcut"]:
                    keys_now = config.shortcuts()[kb["shortcut"]]["keys"]
                    config.set_shortcut(kb["shortcut"], [k for k in keys_now if k != kb["key"]])
                else:
                    customs = config.custom_shortcuts()
                    customs[kb["custom"]]["key"] = None
                    config.set_custom_shortcuts(customs)

        def response(_d, rid):
            if rid == "replace":
                proceed(take)
        d.connect("response", response)
        d.present(parent or self)

    def _reset_all(self, *_):
        d = Adw.AlertDialog(heading="Reset All Shortcuts?",
                            body="All built-in shortcuts go back to their defaults. Custom shortcuts are kept.")
        d.add_response("cancel", "Cancel")
        d.add_response("reset", "Reset All")
        d.set_response_appearance("reset", Adw.ResponseAppearance.DESTRUCTIVE)

        skipped = []

        def reset(config):
            shortcuts = config.shortcuts()
            changed = {sid: s["default"] for sid, s in shortcuts.items() if not s["is_default"]}
            keys = [k for default in changed.values() for k in default]
            # Keys now used by custom shortcuts or other key bindings stay theirs.
            taken = {k for k, kb in zip(keys, config.conflicts(keys)) if kb and kb["shortcut"] not in shortcuts}
            # A shortcut with no default key left keeps its keys; others don't take them.
            stuck = {sid for sid, default in changed.items() if default and set(default) <= taken}
            taken |= {k for sid in stuck for k in shortcuts[sid]["keys"]}
            for sid, default in changed.items():
                free = [k for k in default if k not in taken]
                skipped.extend(k for k in default if k in taken)
                if free or not default:  # Never leave a bound shortcut disabled.
                    config.set_shortcut(sid, free)

        def response(_d, rid):
            if rid == "reset" and self.change(reset) and skipped:
                W.toast(self, f"Kept {', '.join(map(label, skipped))}: in use by other shortcuts")
        d.connect("response", response)
        d.present(self)


def build():
    try:
        return ShortcutsPage()
    except (OSError, ValueError) as error:
        p = W.page()
        W.group(p, description=f"Keyboard shortcuts need the Intide labwc session: {error}")
        return p
