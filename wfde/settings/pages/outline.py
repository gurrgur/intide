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


# Labwc app rules: (setting, title, subtitle, [(value, label)]) per row.
APP_RULE_ROWS = (
    ("frame", "Window frame",
     "No titlebar removes the compositor's title bar and keeps the outline; apps that draw "
     "their own title bar keep theirs",
     [("default", "Default"), ("outline", "Outline only"), ("no-titlebar", "No titlebar"),
      ("normal", "Never outline")]),
    ("titlebar", "Title bar color", "Light or dark regardless of the system color mode",
     [("default", "Follow system"), ("light", "Light"), ("dark", "Dark")]),
    ("vrr", "Variable refresh rate in fullscreen",
     "Off avoids flicker in apps that redraw irregularly, like browsers and editors",
     [("default", "Default"), ("never", "Off")]),
)


def _rule_summary(rule):
    parts = [label for field, _, _, options in APP_RULE_ROWS for value, label in options
             if rule[field] == value and value != "default"]
    return " · ".join(parts) or "No changes"


def _rule_subtitle(rule):
    identifier = rule["identifier"]
    title, _ = _rule_title(identifier)
    return f"{identifier} · {_rule_summary(rule)}" if title != identifier else _rule_summary(rule)


def _rule_title(identifier):
    """App name for an exact app ID, else the pattern itself."""
    from wfde.common.labwc_config import _is_glob
    if _is_glob(identifier):
        return identifier, None
    app_id, escaped = "", False
    for char in identifier:
        if char == "\\" and not escaped:
            escaped = True
            continue
        app_id += char
        escaped = False
    return _app_label(app_id)


def _build_labwc():
    from wfde.common.labwc_config import LabwcConfig
    p = W.page()
    current = W.group(p, "App rules",
        "Window settings for single apps or app-ID patterns. An app's own rule overrides a pattern. "
        "Only WFDE rules are listed; hand-written rc.xml rules remain separate.")
    add = W.group(p, "Add an app",
        "Matching is case-insensitive. Patterns support * and ?; backslash escapes literals. "
        "Window picking is unavailable with labwc.")
    rows = []
    expanded = set()

    def read():
        return LabwcConfig().app_rules()

    def save(rules):
        ini = LabwcConfig()
        ini.set_app_rules(rules)
        ini.save()

    def update(row, rule, field, value):
        identifier = rule["identifier"]
        try:
            save([dict(other, **{field: value}) if other["identifier"] == identifier else other
                  for other in read()])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            refresh()
            return
        # In place: rebuilding the list would lose the scroll position and focus
        rule[field] = value
        row.set_subtitle(_rule_subtitle(rule))

    def remove(identifier):
        try:
            save([rule for rule in read() if rule["identifier"] != identifier])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        expanded.discard(identifier)
        refresh()

    def rule_row(rule):
        identifier = rule["identifier"]
        title, icon = _rule_title(identifier)
        row = W.row(Adw.ExpanderRow, title, subtitle=_rule_subtitle(rule))
        row.add_prefix(Gtk.Image(gicon=icon, pixel_size=32) if icon else
                       Gtk.Image(icon_name="text-x-generic-symbolic", pixel_size=32))
        button = Gtk.Button(icon_name="user-trash-symbolic", valign=Gtk.Align.CENTER,
                            tooltip_text="Remove rule", css_classes=["flat"])
        button.connect("clicked", lambda *_: remove(identifier))
        row.add_suffix(button)
        for field, label, subtitle, options in APP_RULE_ROWS:
            combo = W.row(Adw.ComboRow, label, subtitle=subtitle)
            combo.set_model(Gtk.StringList.new([text for _, text in options]))
            combo.set_selected(next(i for i, (value, _) in enumerate(options) if value == rule[field]))
            combo.connect("notify::selected", lambda c, _, f=field, o=options:
                          o[c.get_selected()][0] != rule[f] and update(row, rule, f, o[c.get_selected()][0]))
            row.add_row(combo)
        row.set_expanded(identifier in expanded)
        row.connect("notify::expanded", lambda r, _: (expanded.add if r.get_expanded()
                                                       else expanded.discard)(identifier))
        return row

    def refresh():
        for row in rows:
            current.remove(row)
        rows.clear()
        try:
            rules = read()
        except (OSError, ValueError) as error:
            rules = []
            W.toast(p, str(error))
        for rule in rules:
            row = rule_row(rule)
            current.add(row)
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
            if any(rule["identifier"].casefold() == pattern.casefold() for rule in rules):
                raise ValueError("That app ID or pattern is already in the list")
            save(rules + [{"identifier": pattern}])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        entry.set_text("")
        expanded.add(pattern)
        refresh()
    entry.connect("apply", apply_entry)
    add.add(entry)
    refresh()
    return p
