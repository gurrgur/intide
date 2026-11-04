"""Start menu: search, all apps (A–Z with letter jump), pinned grid,
user/power menu and folder shortcuts. Windows 10 layout, Windows 11 looks."""

import os

from gi.repository import Gdk, Gio, GLib, Graphene, Gtk, Pango

from wfde.common.apps import Apps, icon_for, launch, open_uri, spawn
from wfde.common.config import Config
from wfde.services import power
from wfde.shell.surface import Flyout, clear

FOLDERS = {
    "documents": ("Documents", "folder-documents-symbolic", GLib.UserDirectory.DIRECTORY_DOCUMENTS),
    "downloads": ("Downloads", "folder-download-symbolic", GLib.UserDirectory.DIRECTORY_DOWNLOAD),
    "pictures": ("Pictures", "folder-pictures-symbolic", GLib.UserDirectory.DIRECTORY_PICTURES),
    "music": ("Music", "folder-music-symbolic", GLib.UserDirectory.DIRECTORY_MUSIC),
    "videos": ("Videos", "folder-videos-symbolic", GLib.UserDirectory.DIRECTORY_VIDEOS),
    "home": ("Home", "user-home-symbolic", None),
}


def _letter(name):
    c = (name or "#")[0].upper()
    return c if c.isalpha() else "#"


def user_avatar():
    user = GLib.get_user_name()
    for p in (f"/var/lib/AccountsService/icons/{user}", os.path.expanduser("~/.face")):
        if os.path.isfile(p) and os.access(p, os.R_OK):
            try:
                return Gdk.Texture.new_from_filename(p)
            except GLib.Error:
                pass
    return None


class AppRow(Gtk.Button):
    def __init__(self, menu, app, subtitle=None, size=24):
        super().__init__()
        self.app = app
        self.menu = menu
        self.add_css_class("flat")
        self.add_css_class("app-row")
        box = Gtk.Box(spacing=12)
        box.append(Gtk.Image(gicon=icon_for(app), pixel_size=size))
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, valign=Gtk.Align.CENTER)
        text.append(Gtk.Label(label=app.get_display_name(), xalign=0, ellipsize=Pango.EllipsizeMode.END))
        if subtitle:
            s = Gtk.Label(label=subtitle, xalign=0, ellipsize=Pango.EllipsizeMode.END)
            s.add_css_class("dim-label")
            s.add_css_class("caption")
            text.append(s)
        box.append(text)
        self.set_child(box)
        self.connect("clicked", lambda *_: menu.launch(app))
        menu.attach_context(self, app)


class PinnedTile(Gtk.Button):
    def __init__(self, menu, app):
        super().__init__()
        self.app = app
        self.add_css_class("flat")
        self.add_css_class("pinned-tile")
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        box.append(Gtk.Image(gicon=icon_for(app), pixel_size=32))
        lbl = Gtk.Label(label=app.get_display_name(), ellipsize=Pango.EllipsizeMode.END, max_width_chars=10,
                        justify=Gtk.Justification.CENTER)
        lbl.add_css_class("caption")
        box.append(lbl)
        self.set_child(box)
        self.set_tooltip_text(app.get_description() or app.get_display_name())
        self.connect("clicked", lambda *_: menu.launch(app))
        menu.attach_context(self, app)
        drag = Gtk.DragSource(actions=Gdk.DragAction.MOVE)
        drag.connect("prepare", lambda *_: Gdk.ContentProvider.new_for_value(app.get_id()))
        self.add_controller(drag)
        drop = Gtk.DropTarget.new(str, Gdk.DragAction.MOVE)
        drop.connect("drop", lambda t, v, x, y: (menu.move_pinned(v, app.get_id()), True)[1])
        self.add_controller(drop)


class StartMenu(Flyout):
    def __init__(self, app, taskbar_pin, caffeine):
        super().__init__("wfde-start-menu", side="left", css_class="start-menu")
        self.caffeine = caffeine
        self.set_application(app)
        self.apps = Apps.get()
        self.cfg = Config.get()
        self.taskbar_pin = taskbar_pin   # (is_pinned(id), pin(id, on))
        self._popover = None

        # search
        self.search = Gtk.SearchEntry(placeholder_text="Search apps, settings and commands", hexpand=True)
        self.search.add_css_class("start-search")
        self.search.set_key_capture_widget(self)
        self.search.connect("search-changed", lambda *_: self._on_search())
        self.search.connect("activate", lambda *_: self._activate_selection())
        # The search entry eats Escape (as "stop-search"); Escape closes Start.
        self.search.connect("stop-search", lambda *_: self.close())
        key = Gtk.EventControllerKey()
        key.connect("key-pressed", self._on_search_key)
        self.search.add_controller(key)
        top = Gtk.Box()
        top.add_css_class("start-top")
        top.append(self.search)
        self.set_body(top)

        self.stack = Gtk.Stack(transition_type=Gtk.StackTransitionType.CROSSFADE, transition_duration=120,
                               vexpand=True)
        self.stack.add_named(self._build_home(), "home")
        self.stack.add_named(self._build_results(), "results")
        self.set_body(self.stack)
        self.set_body(self._build_footer())

        self.apps.connect("changed", lambda *_: self.rebuild())
        self.cfg.connect("changed", lambda c, k: k.startswith("start") and self.rebuild_pinned())
        self.rebuild()

    # ---- building -----------------------------------------------------------

    def _build_home(self):
        home = Gtk.Box(spacing=0)
        home.add_css_class("start-home")

        # all apps
        left = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        left.add_css_class("start-apps")
        lt = Gtk.Label(label="All apps", xalign=0)
        lt.add_css_class("start-heading")
        left.append(lt)
        self.app_overlay = Gtk.Overlay(vexpand=True)
        self.app_scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, vexpand=True)
        self.app_list = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        self.app_scroll.set_child(self.app_list)
        self.app_overlay.set_child(self.app_scroll)
        self.letter_grid = Gtk.FlowBox(max_children_per_line=4, min_children_per_line=4, homogeneous=True,
                                       selection_mode=Gtk.SelectionMode.NONE, valign=Gtk.Align.CENTER,
                                       halign=Gtk.Align.CENTER)
        self.letter_grid.add_css_class("letter-grid")
        self.letter_box = Gtk.Box(hexpand=True, vexpand=True)
        self.letter_box.add_css_class("letter-overlay")
        self.letter_box.append(self.letter_grid)
        self.letter_grid.set_hexpand(True)
        self.letter_box.set_visible(False)
        self.app_overlay.add_overlay(self.letter_box)
        left.append(self.app_overlay)
        home.append(left)

        # pinned
        right = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, hexpand=True)
        right.add_css_class("start-pinned")
        rt = Gtk.Label(label="Pinned", xalign=0)
        rt.add_css_class("start-heading")
        right.append(rt)
        sc = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, vexpand=True)
        self.pinned = Gtk.FlowBox(max_children_per_line=4, min_children_per_line=4, homogeneous=True,
                                  selection_mode=Gtk.SelectionMode.NONE, valign=Gtk.Align.START,
                                  row_spacing=4, column_spacing=4)
        sc.set_child(self.pinned)
        right.append(sc)
        home.append(right)
        return home

    def _build_results(self):
        box = Gtk.Box(spacing=12)
        box.add_css_class("start-results")
        left = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        self.results_heading = Gtk.Label(label="Best match", xalign=0)
        self.results_heading.add_css_class("start-heading")
        left.append(self.results_heading)
        sc = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, vexpand=True)
        self.results = Gtk.ListBox(selection_mode=Gtk.SelectionMode.SINGLE)
        self.results.add_css_class("results-list")
        self.results.connect("row-activated", lambda lb, row: row.activate_cb())
        self.results.connect("row-selected", lambda lb, row: self._show_preview(row))
        sc.set_child(self.results)
        left.append(sc)
        left.set_size_request(300, -1)
        box.append(left)
        self.preview = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, hexpand=True)
        self.preview.add_css_class("start-preview")
        box.append(self.preview)
        return box

    def _build_footer(self):
        foot = Gtk.Box(spacing=4)
        foot.add_css_class("start-footer")
        user = Gtk.MenuButton()
        user.add_css_class("flat")
        user.add_css_class("user-button")
        ub = Gtk.Box(spacing=10)
        avatar = Gtk.Image(pixel_size=32)
        tex = user_avatar()
        if tex:
            avatar.set_from_paintable(tex)
        else:
            avatar.set_from_icon_name("avatar-default-symbolic")
        avatar.add_css_class("avatar")
        ub.append(avatar)
        ub.append(Gtk.Label(label=GLib.get_real_name() if GLib.get_real_name() not in ("", "Unknown")
                            else GLib.get_user_name()))
        user.set_child(ub)
        user.set_popover(self._menu_popover([
            ("system-lock-screen-symbolic", "Lock", power.lock),
            ("avatar-default-symbolic", "Change account settings", lambda: spawn(["wfde-settings", "accounts"])),
        ], close_start=True))
        foot.append(user)
        foot.append(Gtk.Box(hexpand=True))
        for key in self.cfg["start.folders"]:
            if key not in FOLDERS:
                continue
            title, icon, d = FOLDERS[key]
            b = Gtk.Button(icon_name=icon, tooltip_text=title)
            b.add_css_class("flat")
            b.add_css_class("footer-button")
            path = GLib.get_user_special_dir(d) if d is not None else GLib.get_home_dir()
            b.connect("clicked", lambda *_, p=path: (self.close(), open_uri(Gio.File.new_for_path(
                p or GLib.get_home_dir()).get_uri())))
            foot.append(b)
        settings = Gtk.Button(icon_name="emblem-system-symbolic", tooltip_text="Settings")
        settings.add_css_class("flat")
        settings.add_css_class("footer-button")
        settings.connect("clicked", lambda *_: (self.close(), spawn(["wfde-settings"])))
        foot.append(settings)
        pw = Gtk.MenuButton(icon_name="system-shutdown-symbolic", tooltip_text="Power")
        pw.add_css_class("flat")
        pw.add_css_class("footer-button")
        items = [("system-lock-screen-symbolic", "Lock", power.lock),
                 ("system-log-out-symbolic", "Log out", power.logout)]
        if power.can("Suspend"):
            items.append(("weather-clear-night-symbolic", "Sleep", power.suspend))
        if power.can("Hibernate"):
            items.append(("document-save-symbolic", "Hibernate", power.hibernate))
        items += [("system-shutdown-symbolic", "Shut down", power.power_off),
                  ("system-reboot-symbolic", "Restart", power.reboot)]
        pop = self._menu_popover(items, close_start=True)
        self._add_caffeine(pop.get_child())
        pw.set_popover(pop)
        foot.append(pw)
        return foot

    def _add_caffeine(self, box):
        button = Gtk.ToggleButton(label="Caffeine")
        button.add_css_class("flat")
        button.add_css_class("menu-item")
        button.set_tooltip_text("Prevent automatic screen-off, lock and sleep; manual lock, sleep and lid actions still work")
        error = Gtk.Label(xalign=0, wrap=True, max_width_chars=32)
        error.add_css_class("error")

        def refresh(*_):
            button.set_active(self.caffeine.enabled)
            button.set_label("Caffeine — On" if self.caffeine.enabled else "Caffeine — Off")
            error.set_text(self.caffeine.error or "")
            error.set_visible(bool(self.caffeine.error))

        # clicked, not toggled: reflecting backend state must not issue requests.
        button.connect("clicked", lambda *_: (self.caffeine.set_enabled(button.get_active()), refresh()))
        self.caffeine.connect("changed", refresh)
        box.append(button)
        box.append(error)
        refresh()

    def _menu_popover(self, items, *, close_start=False):
        pop = Gtk.Popover(has_arrow=False, position=Gtk.PositionType.TOP)
        pop.add_css_class("wfde-menu")
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        for icon, text, cb in items:
            b = Gtk.Button()
            b.add_css_class("flat")
            b.add_css_class("menu-item")
            r = Gtk.Box(spacing=12)
            r.append(Gtk.Image(icon_name=icon))
            r.append(Gtk.Label(label=text, xalign=0, hexpand=True))
            b.set_child(r)
            b.connect("clicked", lambda *_, cb=cb: (pop.popdown(), self.close() if close_start else None, cb()))
            box.append(b)
        pop.set_child(box)
        return pop

    def rebuild(self):
        clear(self.app_list)
        self.letter_grid.remove_all()
        self.headers = {}
        current = None
        for a in self.apps.visible:
            L = _letter(a.get_display_name())
            if L != current:
                current = L
                h = Gtk.Button(label=L, halign=Gtk.Align.START)
                h.add_css_class("flat")
                h.add_css_class("letter-header")
                h.connect("clicked", lambda *_: self._show_letters(True))
                self.app_list.append(h)
                self.headers[L] = h
            self.app_list.append(AppRow(self, a))
        for L in "#ABCDEFGHIJKLMNOPQRSTUVWXYZ":
            b = Gtk.Button(label=L)
            b.add_css_class("flat")
            b.add_css_class("letter")
            b.set_sensitive(L in self.headers)
            b.connect("clicked", lambda *_, L=L: self._jump(L))
            self.letter_grid.append(b)
        self.rebuild_pinned()

    def rebuild_pinned(self):
        self.pinned.remove_all()
        for did in self.cfg["start.pinned"]:
            a = self.apps.lookup(did)
            if a is not None:
                self.pinned.append(PinnedTile(self, a))

    # ---- letters ------------------------------------------------------------------

    def _show_letters(self, on):
        self.letter_box.set_visible(on)

    def _jump(self, L):
        self._show_letters(False)
        h = self.headers.get(L)
        if h is None:
            return
        ok, p = h.compute_point(self.app_list, Graphene.Point())
        if ok:
            self.app_scroll.get_vadjustment().set_value(p.y)

    # ---- pins -------------------------------------------------------------------

    def is_start_pinned(self, did):
        return did in self.cfg["start.pinned"]

    def pin_start(self, did, on):
        pinned = [p for p in self.cfg["start.pinned"] if p != did]
        if on:
            pinned.append(did)
        self.cfg.set("start.pinned", pinned)

    def move_pinned(self, did, before):
        pinned = list(self.cfg["start.pinned"])
        if did in pinned and before in pinned and did != before:
            pinned.remove(did)
            pinned.insert(pinned.index(before), did)
            self.cfg.set("start.pinned", pinned)

    def attach_context(self, widget, app):
        g = Gtk.GestureClick(button=3)
        g.connect("pressed", lambda *_: self._context(widget, app))
        widget.add_controller(g)

    def _context(self, widget, app):
        did = app.get_id()
        items = []
        for act in app.list_actions()[:6]:
            items.append(("", app.get_action_name(act), lambda act=act: self.launch(app, act)))
        sp = self.is_start_pinned(did)
        items.append(("view-pin-symbolic", "Unpin from Start" if sp else "Pin to Start",
                      lambda: self.pin_start(did, not sp)))
        tp = self.taskbar_pin[0](did)
        items.append(("view-pin-symbolic", "Unpin from taskbar" if tp else "Pin to taskbar",
                      lambda: self.taskbar_pin[1](did, not tp)))
        if self._popover is not None:
            self._popover.unparent()
        pop = self._menu_popover(items)
        pop.set_position(Gtk.PositionType.BOTTOM)
        pop.set_parent(widget)
        pop.connect("closed", lambda p: GLib.idle_add(lambda: p.get_parent() and p.unparent()))
        self._popover = pop
        pop.popup()

    # ---- search ---------------------------------------------------------------------

    def _on_search(self):
        text = self.search.get_text().strip()
        if not text:
            self.stack.set_visible_child_name("home")
            return
        self.stack.set_visible_child_name("results")
        clear(self.results)
        hits = self.apps.search(text)
        for a in hits:
            self.results.append(self._result_row(a.get_display_name(), icon_for(a),
                                                 a.get_generic_name() or "App", lambda a=a: self.launch(a), app=a))
        from wfde.settings.registry import search_pages
        for page_id, title, icon in search_pages(text):
            self.results.append(self._result_row(title, Gio.ThemedIcon.new(icon), "Settings",
                                                 lambda p=page_id: (self.close(), spawn(["wfde-settings", p]))))
        self.results.append(self._result_row(f"Run “{text}”", Gio.ThemedIcon.new("utilities-terminal-symbolic"),
                                             "Command", lambda t=text: (self.close(), spawn(t))))
        first = self.results.get_row_at_index(0)
        if first:
            self.results.select_row(first)
        self.results_heading.set_text("Best match" if hits else "Results")

    def _result_row(self, title, gicon, kind, cb, app=None):
        row = Gtk.ListBoxRow()
        row.add_css_class("result-row")
        box = Gtk.Box(spacing=12)
        box.append(Gtk.Image(gicon=gicon, pixel_size=24))
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, valign=Gtk.Align.CENTER)
        text.append(Gtk.Label(label=title, xalign=0, ellipsize=Pango.EllipsizeMode.END))
        k = Gtk.Label(label=kind, xalign=0)
        k.add_css_class("caption")
        k.add_css_class("dim-label")
        text.append(k)
        box.append(text)
        row.set_child(box)
        row.activate_cb = cb
        row.app = app
        # Hovering selects the row (shows it in the preview) after a short
        # pause, so passing over rows on the way to the preview doesn't
        # change it. Clicking still opens it; right click shows its menu.
        hover = Gtk.EventControllerMotion()
        hover.connect("enter", lambda *_: self._hover_select(row))
        hover.connect("leave", lambda *_: self._hover_cancel(row))
        row.add_controller(hover)
        if app is not None:
            self.attach_context(row, app)
        row.title = title
        row.gicon = gicon
        row.kind = kind
        return row

    _hover_id = 0
    _hover_row = None

    def _hover_select(self, row):
        self._hover_cancel()
        self._hover_row = row
        self._hover_id = GLib.timeout_add(120, self._hover_fire)

    def _hover_cancel(self, row=None):
        if self._hover_id and (row is None or row is self._hover_row):
            GLib.source_remove(self._hover_id)
            self._hover_id = 0
            self._hover_row = None

    def _hover_fire(self):
        row, self._hover_id, self._hover_row = self._hover_row, 0, None
        if row is not None and row.get_parent() is self.results:
            self.results.select_row(row)
        return False

    def _show_preview(self, row):
        clear(self.preview)
        if row is None:
            return
        self.preview.append(Gtk.Image(gicon=row.gicon, pixel_size=64, margin_top=24))
        t = Gtk.Label(label=row.title, wrap=True, justify=Gtk.Justification.CENTER)
        t.add_css_class("title-3")
        self.preview.append(t)
        k = Gtk.Label(label=row.kind)
        k.add_css_class("dim-label")
        self.preview.append(k)
        self.preview.append(Gtk.Separator(margin_top=8, margin_bottom=4))
        acts = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)

        def act(icon, label, cb):
            b = Gtk.Button()
            b.add_css_class("flat")
            b.add_css_class("menu-item")
            r = Gtk.Box(spacing=12)
            r.append(Gtk.Image(icon_name=icon))
            r.append(Gtk.Label(label=label, xalign=0))
            b.set_child(r)
            b.connect("clicked", lambda *_: cb())
            acts.append(b)
        act("document-open-symbolic", "Open", row.activate_cb)
        a = row.app
        if a is not None:
            did = a.get_id()
            for name in a.list_actions()[:5]:
                act("go-next-symbolic", a.get_action_name(name), lambda n=name: self.launch(a, n))
            sp = self.is_start_pinned(did)
            act("view-pin-symbolic", "Unpin from Start" if sp else "Pin to Start",
                lambda: (self.pin_start(did, not sp), self._show_preview(row)))
            tp = self.taskbar_pin[0](did)
            act("view-pin-symbolic", "Unpin from taskbar" if tp else "Pin to taskbar",
                lambda: (self.taskbar_pin[1](did, not tp), self._show_preview(row)))
        self.preview.append(acts)

    def _on_search_key(self, ctl, keyval, code, state):
        if self.stack.get_visible_child_name() != "results":
            return False
        row = self.results.get_selected_row()
        idx = row.get_index() if row else -1
        if keyval in (Gdk.KEY_Down, Gdk.KEY_Up):
            nxt = self.results.get_row_at_index(idx + (1 if keyval == Gdk.KEY_Down else -1))
            if nxt:
                self.results.select_row(nxt)
                nxt.grab_focus()
                self.search.grab_focus()
                self.search.set_position(-1)
            return True
        return False

    def _activate_selection(self):
        row = self.results.get_selected_row() or self.results.get_row_at_index(0)
        if row is not None and self.stack.get_visible_child_name() == "results":
            row.activate_cb()

    # ---- open/close -------------------------------------------------------------

    def launch(self, app, action=None):
        self.close()
        launch(app, action=action)

    def open_search(self, monitor, side):
        if not self.is_open:
            self.popup(monitor, side)
        self.search.grab_focus()

    def on_open(self):
        # Windows 11 size, but never taller than the space above the taskbar.
        geo = self.monitor.get_geometry()
        self.content.set_size_request(min(680, geo.width - 24), min(720, geo.height - 48 - 24))
        self.content.set_vexpand(False)
        self.search.set_text("")
        self.stack.set_visible_child_name("home")
        self._show_letters(False)
        self.app_scroll.get_vadjustment().set_value(0)
        GLib.idle_add(lambda: (self.search.grab_focus(), False)[1])
