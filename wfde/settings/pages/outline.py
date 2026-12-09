"""Personalization → Themes & fonts → App rules (labwc) / Outline-only apps (Wayfire).

labwc: per-app window rules (frame, title bar color, fullscreen VRR, screen
tearing) in rc.xml.
A rule is added for an app ID, a pattern, or an app chosen from the open
windows; what a rule matches is editable like its settings.

Wayfire: apps that draw their own title bar get only windeco's outline, rounded
corners and shadow (windeco/outline_views); apps can be picked by clicking one
of their windows.
"""

import os
import random

from gi.repository import Adw, Gio, GLib, Gtk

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
    ("tearing", "Allow tearing",
     "Less input lag, visible tear lines. Fullscreen and Always tear even if the app does not "
     "ask and whatever the display setting says; Always also when not fullscreen",
     [("default", "Default"), ("no", "No"), ("fullscreen", "Fullscreen"), ("always", "Always")]),
)


def _rule_summary(rule):
    parts = [label for field, _, _, options in APP_RULE_ROWS for value, label in options
             if rule[field] == value and value != "default"]
    factor = rule.get("touchpad_scroll", 1.0)
    if factor != 1.0:
        parts.append(f"Touchpad scroll ×{factor:g}")
    return " · ".join(parts) or "No changes"


def _rule_subtitle(rule):
    identifier = rule["identifier"]
    title, _ = _rule_title(identifier)
    return f"{identifier} · {_rule_summary(rule)}" if title != identifier else _rule_summary(rule)


def _unescape(identifier):
    """The literal app ID an exact (non-glob) labwc identifier matches."""
    app_id, escaped = "", False
    for char in identifier:
        if char == "\\" and not escaped:
            escaped = True
            continue
        app_id += char
        escaped = False
    return app_id


def _rule_title(identifier):
    """App name for an exact app ID, else the pattern itself."""
    from wfde.common.labwc_config import _is_glob
    if _is_glob(identifier):
        return identifier, None
    return _app_label(_unescape(identifier))


def _identifier(text, pattern):
    """The labwc identifier for what the user typed: an exact app ID or a pattern."""
    text = text.strip()
    return R.validate_labwc_glob(text) if pattern else R.labwc_exact(text)


SETTINGS_APP_ID = "org.wfde.Settings"


def _open_windows():
    """(app ID, title) of open windows, one per app, Settings itself excluded."""
    seen = {}
    for view in Wayfire.get().list_views():
        app_id = view.get("app-id") or ""
        if view.get("role") != "toplevel" or not app_id or app_id == SETTINGS_APP_ID:
            continue
        # A main window describes the app better than its dialogs.
        if app_id not in seen or view.get("parent", -1) in (-1, None):
            seen.setdefault(app_id, view.get("title") or "")
            if view.get("parent", -1) in (-1, None):
                seen[app_id] = view.get("title") or seen[app_id]
    return sorted(seen.items(), key=lambda item: _app_label(item[0])[0].casefold())


def choose_window(parent, on_chosen):
    """Dialog listing the apps with an open window; on_chosen(app_id) on a pick."""
    dialog = Adw.Dialog(title="Choose a window", content_width=460, content_height=520)
    view = Adw.ToolbarView()
    header = Adw.HeaderBar()
    reload = Gtk.Button(icon_name="view-refresh-symbolic", tooltip_text="Refresh")
    header.pack_start(reload)
    view.add_top_bar(header)
    page = Adw.PreferencesPage()
    group = Adw.PreferencesGroup(description="Apps with a window open right now")
    page.add(group)
    view.set_content(page)
    dialog.set_child(view)
    rows = []

    def pick(app_id):
        dialog.close()
        on_chosen(app_id)

    def fill(*_):
        for row in rows:
            group.remove(row)
        rows.clear()
        windows = _open_windows()
        for app_id, title in windows:
            name, icon = _app_label(app_id)
            row = W.row(Adw.ActionRow, name, subtitle=f"{app_id} · {title}" if title else app_id,
                        activatable=True)
            row.set_subtitle_lines(1)
            row.add_prefix(Gtk.Image(gicon=icon, pixel_size=32))
            row.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
            row.connect("activated", lambda _r, a=app_id: pick(a))
            group.add(row)
            rows.append(row)
        if not windows:
            row = W.row(Adw.ActionRow, "No open windows", subtitle="Open the app, then refresh")
            group.add(row)
            rows.append(row)

    reload.connect("clicked", fill)
    fill()
    dialog.present(parent)
    return dialog


def _build_labwc():
    from wfde.common.labwc_config import LabwcConfig, _is_glob
    p = W.page()
    add = W.group(p, "Add an app",
        "Matching is case-insensitive. Patterns support * and ?; backslash escapes literals.")
    current = W.group(p, "App rules",
        "Window settings for single apps or app-ID patterns. An app's own rule overrides a pattern. "
        "Only WFDE rules are listed; hand-written rc.xml rules remain separate.")
    rows = []
    expanded = set()

    def read():
        return LabwcConfig().app_rules()

    def save(rules):
        ini = LabwcConfig()
        ini.set_app_rules(rules)
        ini.save()

    def check_unique(rules, identifier, ignore=None):
        if any(rule["identifier"].casefold() == identifier.casefold() and rule["identifier"] != ignore
               for rule in rules):
            raise ValueError("That app ID or pattern is already in the list")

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

    def rename(rule, identifier):
        """Change what a rule matches, keeping its settings."""
        old = rule["identifier"]
        if identifier == old:
            return True
        try:
            rules = read()
            check_unique(rules, identifier, ignore=old)
            save([dict(other, identifier=identifier) if other["identifier"] == old else other
                  for other in rules])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return False
        expanded.discard(old)
        expanded.add(identifier)
        refresh()
        return True

    def remove(identifier):
        try:
            save([rule for rule in read() if rule["identifier"] != identifier])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        expanded.discard(identifier)
        refresh()

    def match_rows(row, rule):
        """Match kind and app ID/pattern of an existing rule, editable like its settings."""
        identifier = rule["identifier"]
        glob = _is_glob(identifier)
        match = W.row(Adw.ComboRow, "Match")
        match.set_model(Gtk.StringList.new(["Exact app ID", "App-ID pattern (* and ?)"]))
        match.set_selected(1 if glob else 0)
        entry = W.row(Adw.EntryRow, "App-ID pattern" if glob else "App ID", show_apply_button=True)
        entry.set_text(identifier if glob else _unescape(identifier))

        def apply(*_):
            pattern = match.get_selected() == 1
            try:
                new = _identifier(entry.get_text(), pattern)
            except ValueError as error:
                W.toast(p, str(error))
                return
            rename(rule, new)

        def on_match(*_):
            entry.set_title("App-ID pattern" if match.get_selected() == 1 else "App ID")
            # A pattern without * or ? matches exactly, so only a change of text renames.
            if entry.get_text().strip():
                apply()

        entry.connect("apply", apply)
        match.connect("notify::selected", on_match)
        pick = Gtk.Button(icon_name="find-location-symbolic", valign=Gtk.Align.CENTER,
                          tooltip_text="Choose a window", css_classes=["flat"])
        pick.connect("clicked", lambda *_: choose_window(p, lambda app_id: (
            match.set_selected(0) if match.get_selected() else None,
            entry.set_text(app_id), apply())))
        entry.add_suffix(pick)
        row.add_row(match)
        row.add_row(entry)

    def scroll_row(row, rule):
        """Touchpad scroll speed; saved once typing or clicking pauses, as each
        save reloads labwc."""
        # labwc-wfde takes 0.01 to 10 in hundredths; the buttons step by tenths.
        spin = Adw.SpinRow.new_with_range(0.01, 10.0, 0.1)
        spin.set_use_markup(False)
        spin.set_title("Touchpad scroll speed")
        spin.set_subtitle("1.0 is the device's speed; lower scrolls slower, higher faster")
        spin.set_digits(2)
        spin.set_value(rule.get("touchpad_scroll", 1.0))
        pending = [0]

        def commit():
            pending[0] = 0
            value = round(spin.get_value(), 2)
            if value != rule.get("touchpad_scroll", 1.0):
                update(row, rule, "touchpad_scroll", value)
            return False

        def changed(*_):
            if pending[0]:
                GLib.source_remove(pending[0])
            pending[0] = GLib.timeout_add(400, commit)

        def flush(*_):
            if pending[0]:
                GLib.source_remove(pending[0])
                commit()
        spin.connect("notify::value", changed)
        spin.connect("unrealize", flush)
        return spin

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
        match_rows(row, rule)
        for field, label, subtitle, options in APP_RULE_ROWS:
            combo = W.row(Adw.ComboRow, label, subtitle=subtitle)
            combo.set_model(Gtk.StringList.new([text for _, text in options]))
            combo.set_selected(next(i for i, (value, _) in enumerate(options) if value == rule[field]))
            combo.connect("notify::selected", lambda c, _, f=field, o=options:
                          o[c.get_selected()][0] != rule[f] and update(row, rule, f, o[c.get_selected()][0]))
            row.add_row(combo)
        row.add_row(scroll_row(row, rule))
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
            row = W.row(Adw.ActionRow, "No WFDE rules", subtitle="Choose a window or add an app ID below")
            current.add(row)
            rows.append(row)

    def add_rule(pattern):
        try:
            rules = read()
            if any(rule["identifier"] == pattern for rule in rules):
                # Already there: open it rather than complain.
                expanded.add(pattern)
                refresh()
                return True
            check_unique(rules, pattern)
            save(rules + [{"identifier": pattern}])
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return False
        expanded.add(pattern)
        refresh()
        return True

    pick_row = W.row(Adw.ActionRow, "Choose a window", subtitle="Add a rule for an app that is open now",
                     activatable=True)
    pick_row.add_prefix(Gtk.Image(icon_name="find-location-symbolic"))
    pick_row.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
    pick_row.connect("activated", lambda *_: choose_window(p, lambda app_id: add_rule(R.labwc_exact(app_id))))
    add.add(pick_row)
    match = W.row(Adw.ComboRow, "Match")
    match.set_model(Gtk.StringList.new(["Exact app ID", "App-ID pattern (* and ?)"]))
    match.set_selected(0)
    add.add(match)
    entry = W.row(Adw.EntryRow, "App ID or pattern", show_apply_button=True)

    def apply_entry(_entry):
        try:
            pattern = _identifier(entry.get_text(), match.get_selected() == 1)
            check_unique(read(), pattern)
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return
        if add_rule(pattern):
            entry.set_text("")
    entry.connect("apply", apply_entry)
    add.add(entry)
    refresh()
    return p
