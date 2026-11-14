"""Personalization → Themes & fonts → Outline-only apps.

Apps that draw their own title bar (client-side decorations: Chrome, VS Code,
Obsidian, ...) get only windeco's outline, rounded corners and shadow. This page
edits windeco/outline_views; apps can be picked by clicking one of their windows.
"""

import os
import random

from gi.repository import Adw, Gio, Gtk

from wfde.common import view_rules as R
from wfde.common.apps import Apps, icon_for
from wfde.common.ipc import IPCError, Wayfire
from wfde.settings import widgets as W
from wfde.settings.widgets import IniKey
from wfde.common.ini import is_labwc

OPTION = IniKey("windeco/outline_views", str, "none")


def _app_label(app_id):
    info = Apps.get().for_app_id(app_id)
    name = info.get_display_name() if info else app_id
    return name, icon_for(info, app_id) if info else Gio.ThemedIcon.new_with_default_fallbacks(app_id.lower())


# Names for the rules in WFDE's default list (installed web apps get app IDs like
# chrome-<id>-Default, so they are matched by prefix).
RULE_LABELS = {
    "chrome-": "Chrome and Chromium web apps",
    "msedge-": "Microsoft Edge web apps",
    "brave-": "Brave web apps",
}


def _own_view_id():
    for v in Wayfire.get().list_views():
        if v.get("pid") == os.getpid() and v.get("role") == "toplevel":
            return v.get("id")
    return None


def _open_apps():
    seen = {}
    for v in Wayfire.get().list_views():
        app_id = v.get("app-id") or ""
        if v.get("role") != "toplevel" or not app_id or v.get("pid") == os.getpid():
            continue
        seen.setdefault(app_id, v.get("title") or "")
    return seen


def build():
    p = W.page()
    if is_labwc():
        return _build_labwc()
    current = W.group(p, "Outline-only apps",
                      "These apps draw their own title bar. They get only the window outline, "
                      "rounded corners and shadow.")
    add = W.group(p, "Add an app")
    look = W.group(p, "Appearance")
    rows = []
    open_rows = []

    def criteria():
        return OPTION.get() or "none"

    def save(text):
        OPTION.set(text)
        refresh()

    def add_app(app_id):
        app_id = app_id.strip()
        if not app_id:
            return
        if R.matches(criteria(), app_id):
            W.toast(p, f"{_app_label(app_id)[0]} is already in the list")
            return
        save(R.add_app(criteria(), app_id))
        W.toast(p, f"Added {_app_label(app_id)[0]}")

    def refresh():
        for r in rows:
            current.remove(r)
        rows.clear()
        terms = R.split_terms(criteria())
        listed = set()
        for term in terms:
            app_id = R.app_id_of(term)
            if app_id is not None:
                listed.add(app_id)
                name, icon = _app_label(app_id)
                r = W.row(Adw.ActionRow, name, subtitle=app_id)
                r.add_prefix(Gtk.Image(gicon=icon, pixel_size=32))
            elif R.app_id_part_of(term) in RULE_LABELS:
                r = W.row(Adw.ActionRow, RULE_LABELS[R.app_id_part_of(term)], subtitle=term)
                r.add_prefix(Gtk.Image(icon_name="applications-internet-symbolic", pixel_size=32))
            else:
                r = W.row(Adw.ActionRow, "Custom rule", subtitle=term)
                r.add_prefix(Gtk.Image(icon_name="text-x-generic-symbolic", pixel_size=32))
            remove = Gtk.Button(icon_name="user-trash-symbolic", valign=Gtk.Align.CENTER,
                                tooltip_text="Remove", css_classes=["flat"])
            remove.connect("clicked", lambda *_, t=term: save(R.remove_term(criteria(), t)))
            r.add_suffix(remove)
            current.add(r)
            rows.append(r)
        if not terms:
            r = W.row(Adw.ActionRow, "No apps yet", subtitle="Add one below")
            current.add(r)
            rows.append(r)
        refresh_open_windows(listed)

    # -- pick a window on screen --------------------------------------------
    pick_row = W.row(Adw.ActionRow, "Pick a window",
                     subtitle="Click any window to add its app. Esc or right click cancels.")
    pick_btn = Gtk.Button(label="Pick", valign=Gtk.Align.CENTER, css_classes=["suggested-action"])
    pick_row.add_suffix(pick_btn)
    add.add(pick_row)
    state = {"ipc": None}

    def end_pick():
        ipc = state.pop("ipc", None)
        state["ipc"] = None
        if ipc:
            ipc.unwatch()
            ipc.close()
        pick_btn.set_sensitive(True)

    def pick(*_):
        if state.get("ipc"):
            return
        token = random.randint(1, 2**31 - 1)
        own = _own_view_id()
        ipc = Wayfire()

        def on_event(_ipc, name, msg):
            if name != "wfde-pick#" or msg.get("token") != token:
                return
            end_pick()
            if own is not None:
                Wayfire.get().try_call("wfde/activate", {"id": own})
            if not msg.get("cancelled") and msg.get("app-id"):
                add_app(msg["app-id"])
            elif not msg.get("cancelled"):
                W.toast(p, "That window has no app ID")

        def on_disconnected(*_):
            if state.get("ipc") is ipc:
                end_pick()

        try:
            ipc.connect("event", on_event)
            ipc.connect("disconnected", on_disconnected)
            ipc.watch(["wfde-pick#"])
            state["ipc"] = ipc
            # The pick belongs to this connection and ends if it closes.
            ipc.call("wfde/pick-view", {"action": "start", "token": token}, retry=False)
        except (IPCError, OSError) as e:
            end_pick()
            msg = str(e)
            if "method" in msg.lower():
                msg = "Window picking needs the updated wfde plugin. Start a new session."
            W.toast(p, msg)
            return
        pick_btn.set_sensitive(False)
        if own is not None:
            Wayfire.get().try_call("wfde/minimize", {"id": own, "state": True})

    pick_btn.connect("clicked", pick)
    p.connect("unrealize", lambda *_: end_pick())

    # -- open windows ---------------------------------------------------------
    open_exp = W.row(Adw.ExpanderRow, "Open windows", subtitle="Apps with a window open right now")
    add.add(open_exp)

    def refresh_open_windows(listed):
        for r in open_rows:
            open_exp.remove(r)
        open_rows.clear()
        for app_id, title in sorted(_open_apps().items(), key=lambda kv: _app_label(kv[0])[0].lower()):
            if app_id in listed or R.matches(criteria(), app_id):
                continue
            name, icon = _app_label(app_id)
            r = W.row(Adw.ActionRow, name, subtitle=f"{app_id} · {title}" if title else app_id)
            r.add_prefix(Gtk.Image(gicon=icon, pixel_size=24))
            b = Gtk.Button(icon_name="list-add-symbolic", valign=Gtk.Align.CENTER, tooltip_text="Add",
                           css_classes=["flat"])
            b.connect("clicked", lambda *_, a=app_id: add_app(a))
            r.add_suffix(b)
            open_exp.add_row(r)
            open_rows.append(r)
        open_exp.set_sensitive(bool(open_rows))
        open_exp.set_subtitle("Apps with a window open right now" if open_rows
                              else "No other apps have a window open")

    # -- by app ID ----------------------------------------------------------------
    entry = W.row(Adw.EntryRow, "App ID (e.g. google-chrome)", show_apply_button=True)

    def apply_entry(e):
        add_app(e.get_text())
        e.set_text("")
    entry.connect("apply", apply_entry)
    add.add(entry)

    W.scale_row(look, "Corner radius", IniKey("windeco/outline_radius", float, 8.0), 0, 16, 1,
                fmt=lambda v: f"{int(v)} px")
    W.switch_row(look, "Shadows", IniKey("windeco/outline_shadows", bool, True),
                 subtitle="Turn off for apps that draw their own shadow")

    refresh()
    return p


def _build_labwc():
    from wfde.common.labwc_config import LabwcConfig
    p = W.page()
    current = W.group(p, "Outline-only apps",
        "Selected client-decorated/undecorated apps get a thin frame, rounded corners and shadow. "
        "Native server-decorated apps keep their caption. Requires labwc-wfde outlineFrame support. "
        "Only WFDE rules are listed; hand-written rc.xml rules remain separate.")
    add = W.group(p, "Add an app",
        "Matching is case-insensitive. Patterns support * and ?; backslash escapes literals. "
        "A * pattern selects every client-decorated app. Window picking is unavailable with labwc.")
    rows = []

    def read():
        return LabwcConfig().outline_rules()

    def save(rules):
        ini = LabwcConfig()
        ini.set_outline_rules(rules)
        ini.save()

    class Enabled(W.Binding):
        def __init__(self, pattern):
            self.pattern = pattern

        def get(self):
            return dict(read()).get(self.pattern, False)

        def set(self, enabled):
            save([(pattern, enabled if pattern == self.pattern else active) for pattern, active in read()])

    def remove(pattern):
        try:
            save([(value, active) for value, active in read() if value != pattern])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        refresh()

    def refresh():
        for row in rows:
            current.remove(row)
        rows.clear()
        for pattern, enabled in read():
            row = W.switch_row(current, pattern, Enabled(pattern),
                               subtitle="Native app-ID glob; disabled entries explicitly opt out")
            button = Gtk.Button(icon_name="user-trash-symbolic", valign=Gtk.Align.CENTER,
                                tooltip_text="Remove rule", css_classes=["flat"])
            button.connect("clicked", lambda *_, value=pattern: remove(value))
            row.add_suffix(button)
            rows.append(row)
        if not rows:
            row = W.row(Adw.ActionRow, "No WFDE rules", subtitle="Add an exact app ID or pattern below")
            current.add(row)
            rows.append(row)

    match = W.row(Adw.ComboRow, "Match")
    match.set_model(Gtk.StringList.new(["Exact app ID", "App-ID pattern (* and ?)"]))
    match.set_selected(0)
    add.add(match)
    entry = W.row(Adw.EntryRow, "App ID or pattern", show_apply_button=True)

    def apply_entry(_entry):
        try:
            value = entry.get_text().strip()
            pattern = R.labwc_exact(value) if match.get_selected() == 0 else R.validate_labwc_glob(value)
            rules = read()
            if any(existing.casefold() == pattern.casefold() for existing, _ in rules):
                raise ValueError("That app ID or pattern is already in the list")
            save(rules + [(pattern, True)])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        entry.set_text("")
        refresh()
    entry.connect("apply", apply_entry)
    add.add(entry)
    refresh()
    return p
