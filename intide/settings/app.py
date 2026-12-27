"""intide Settings — Windows 11 style settings app built with libadwaita."""

import sys
import weakref

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gdk, Gio, GLib, Gtk  # noqa: E402

from intide import data_path  # noqa: E402
from intide.settings import widgets as W  # noqa: E402
from intide.settings.registry import PAGES  # noqa: E402

# category id, title, icon, [subpage ids]
CATEGORIES = [
    ("system", "System", "computer-symbolic",
     ["display", "sound", "notifications", "power", "multitasking", "about"]),
    ("devices", "Bluetooth & devices", "bluetooth-symbolic", ["bluetooth", "mouse", "touchpad", "tablet", "keyboard"]),
    ("net", "Network & internet", "network-wireless-symbolic", ["wifi", "network"]),
    ("personalization", "Personalization", "applications-graphics-symbolic",
     ["background", "colors", "themes", "taskbar", "start"]),
    ("apps", "Apps", "view-app-grid-symbolic", ["default-apps", "startup", "outline-apps"]),
    ("accounts-cat", "Accounts", "avatar-default-symbolic", ["accounts"]),
    ("time", "Time & language", "preferences-system-time-symbolic", ["datetime", "region"]),
    ("access", "Accessibility", "preferences-desktop-accessibility-symbolic", ["accessibility"]),
]

PAGE_INFO = {pid: (title, icon) for pid, title, icon, _ in PAGES}

HOME = ("home", "Home", "go-home-symbolic")

# Home page tiles, like Windows 10 Settings.
CATEGORY_SUBTITLES = {
    "system": "Display, sound, notifications, power",
    "devices": "Bluetooth, mouse, touchpad, pen, keyboard",
    "net": "Wi-Fi, Ethernet, airplane mode, VPN",
    "personalization": "Background, colors, themes, taskbar, Start",
    "apps": "Default apps, startup, app rules",
    "accounts-cat": "Your info, profile picture",
    "time": "Date and time, language, region",
    "access": "Text size, cursor, animations",
}

# Pages reached from another page rather than from a category.
PARENT_PAGES = {"shortcuts": "keyboard"}

SUBTITLES = {
    "display": "Monitors, resolution, scale, night light",
    "sound": "Volume levels, output, input, sound devices",
    "notifications": "Alerts from apps and system, do not disturb",
    "power": "Sleep, screen timeout, battery usage, power mode",
    "multitasking": "Snap windows, desktops, Alt+Tab, Task view",
    "about": "Device specifications, rename PC",
    "bluetooth": "Devices, pairing",
    "mouse": "Buttons, pointer speed, scrolling",
    "touchpad": "Taps, gestures, scrolling, zooming",
    "tablet": "Graphics tablets, pen displays, pressure",
    "keyboard": "Layouts, key repeat, shortcuts",
    "wifi": "Connect, manage known networks",
    "network": "Status, Ethernet, airplane mode, VPN",
    "background": "Picture, solid color",
    "colors": "Light or dark mode, accent color, transparency",
    "themes": "App theme, window frames, icons, cursor, fonts",
    "taskbar": "Taskbar behaviors, system tray",
    "start": "Pinned apps, folders",
    "default-apps": "Defaults for file and link types",
    "startup": "Apps that start when you sign in",
    "outline-apps": "Window frame, title bar, refresh rate and scrolling per app",
    "accounts": "Your info, profile picture",
    "datetime": "Time zone, automatic clock settings",
    "region": "Language, regional format",
    "accessibility": "Text size, cursor, animations",
}


def build_page(pid):
    from intide.settings.pages import (accessibility, apps, devices, display, network, outline, personalization,
                                     shortcuts, system, tablets, timelang)
    builders = {
        "display": display.build, "sound": system.sound, "notifications": system.notifications,
        "power": system.power, "multitasking": system.multitasking, "about": system.about,
        "bluetooth": devices.bluetooth, "mouse": devices.mouse, "touchpad": devices.touchpad,
        "tablet": tablets.build,
        "keyboard": devices.keyboard, "shortcuts": shortcuts.build, "wifi": network.wifi, "network": network.overview,
        "background": personalization.background, "colors": personalization.colors,
        "themes": personalization.themes, "outline-apps": outline.build,
        "taskbar": personalization.taskbar, "start": personalization.start,
        "default-apps": apps.default_apps, "startup": apps.startup, "accounts": accessibility.accounts,
        "datetime": timelang.datetime, "region": timelang.region, "accessibility": accessibility.accessibility,
    }
    return builders[pid]()


def _update_caption_controls(widget, *_):
    window = widget.get_root()
    if not isinstance(window, Gtk.Window):
        return
    integrated = window.has_css_class("intide-integrated")

    def visit(child):
        if isinstance(child, Gtk.WindowControls):
            # Captions fill the headerbar's height, like Windows 11's tall title bars.
            child.set_valign(Gtk.Align.FILL)
            button = child.get_first_child()
            while button:
                image = button.get_child() if isinstance(button, Gtk.Button) else None
                kind = next((name for name in ("minimize", "maximize", "close")
                             if button.has_css_class(name)), None)
                if isinstance(image, Gtk.Image) and kind:
                    if kind == "maximize" and window.is_maximized():
                        kind = "restore"
                    # GTK4 GtkImage ignores CSS -gtk-icon-source; FileIcon keeps symbolic recoloring.
                    if integrated:
                        icon = Gio.FileIcon.new(Gio.File.new_for_path(
                            data_path(f"caption-icons/{kind}-symbolic.svg")))
                        current = image.get_gicon()
                        if current is None or not current.equal(icon):
                            image.set_from_gicon(icon)
                    else:
                        image.set_from_icon_name(f"window-{kind}-symbolic")
                button = button.get_next_sibling()
        descendant = child.get_first_child()
        while descendant:
            visit(descendant)
            descendant = descendant.get_next_sibling()

    visit(widget)


def _scroll_border(tv):
    """Flat header over the page; a border under it only while the page is
    scrolled, so content doesn't look cut off at an invisible edge."""
    def find(widget):
        if isinstance(widget, Gtk.ScrolledWindow):
            return widget
        child = widget.get_first_child()
        while child:
            found = find(child)
            if found:
                return found
            child = child.get_next_sibling()
        return None

    def update(adj):
        tv.set_top_bar_style(Adw.ToolbarStyle.RAISED_BORDER if adj.get_value() > 0 else Adw.ToolbarStyle.FLAT)

    def attach(*_):
        content = tv.get_content()
        sc = find(content) if content else None
        if sc is None or getattr(tv, "_scroll_watched", None) is sc:
            return
        tv._scroll_watched = sc
        adj = sc.get_vadjustment()
        adj.connect("value-changed", update)
        update(adj)
    tv.connect("map", attach)
    return tv


def _configure_headerbar(bar):
    bar.connect("map", _update_caption_controls)
    return bar


def navigation_page(title, content, tag=None):
    """content under a header bar, as a page of the content NavigationView."""
    tv = Adw.ToolbarView()
    tv.add_top_bar(_configure_headerbar(Adw.HeaderBar()))
    tv.set_content(content)
    _scroll_border(tv)
    page = Adw.NavigationPage(title=title, child=tv)
    if tag:
        page.set_tag(tag)
    return page


def _follow_appearance(window):
    style = Adw.StyleManager.get_default()
    window_ref = weakref.ref(window)

    def update_style(*_):
        current = window_ref()
        if current is None:
            return
        for name, enabled in (("intide-integrated", not style.get_high_contrast()),
                              ("intide-dark", style.get_dark())):
            (current.add_css_class if enabled else current.remove_css_class)(name)

    window.connect("notify::css-classes", _update_caption_controls)
    window.connect("notify::maximized", _update_caption_controls)
    update_style()
    for prop in ("dark", "high-contrast"):
        handler = style.connect(f"notify::{prop}", update_style)
        window.connect("destroy", lambda *_, h=handler: style.disconnect(h))


class SettingsWindow(Adw.ApplicationWindow):
    """Windows 10 style: a full-width Home page with search and category tiles;
    inside a category, the sidebar lists that category's pages under a Home
    button, and the content shows the selected page."""

    def __init__(self, app):
        super().__init__(application=app, title="Settings", default_width=1080, default_height=760)
        self.set_size_request(360, 400)
        self.add_css_class("intide-settings")
        _follow_appearance(self)
        self._cat = None

        self.stack = Gtk.Stack(transition_type=Gtk.StackTransitionType.CROSSFADE, transition_duration=150)
        self.stack.add_named(self._home_page(), "home")
        self.split = Adw.NavigationSplitView(min_sidebar_width=260, max_sidebar_width=300)
        self.stack.add_named(self.split, "category")
        self.toast_overlay = Adw.ToastOverlay(child=self.stack)
        self.set_content(self.toast_overlay)

        bp = Adw.Breakpoint.new(Adw.BreakpointCondition.parse("max-width: 720sp"))
        bp.add_setter(self.split, "collapsed", True)
        self.add_breakpoint(bp)

        # sidebar: Home, search, the current category's pages
        side = Adw.ToolbarView()
        sh = _configure_headerbar(Adw.HeaderBar())
        sh.set_title_widget(Adw.WindowTitle(title="Settings"))
        side.add_top_bar(sh)
        sbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        home = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE)
        home.add_css_class("navigation-sidebar")
        home.append(self._nav_row(*HOME))
        home.connect("row-activated", lambda *_: self.open_page("home"))
        sbox.append(home)
        self.search = Gtk.SearchEntry(placeholder_text="Find a setting", margin_start=12, margin_end=12,
                                      margin_top=4, margin_bottom=8)
        self.search.connect("search-changed", lambda *_: self._on_search())
        self.search.connect("activate", lambda *_: self._activate_first_result())
        sbox.append(self.search)
        self.cat_title = Gtk.Label(xalign=0, margin_start=18, margin_top=8, margin_bottom=4)
        self.cat_title.add_css_class("heading")
        sbox.append(self.cat_title)
        self.sidebar = Gtk.ListBox(selection_mode=Gtk.SelectionMode.SINGLE)
        self.sidebar.add_css_class("navigation-sidebar")
        self.sidebar.connect("row-selected", self._on_sidebar)
        # Narrow window: tapping the current page again goes back to it.
        self.sidebar.connect("row-activated", lambda *_: self.split.set_show_content(True))
        self.results = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE, visible=False)
        self.results.add_css_class("navigation-sidebar")
        self.results.connect("row-activated", lambda lb, row: self.open_page(row.pid))
        sc = Gtk.ScrolledWindow(vexpand=True, hscrollbar_policy=Gtk.PolicyType.NEVER)
        sb2 = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        sb2.append(self.results)
        sb2.append(self.sidebar)
        sc.set_child(sb2)
        sbox.append(sc)
        side.set_content(sbox)
        _scroll_border(side)
        self.split.set_sidebar(Adw.NavigationPage(title="Settings", child=side))

        # content
        self.nav = Adw.NavigationView()
        self.split.set_content(Adw.NavigationPage(title="Content", child=self.nav))

    @staticmethod
    def _nav_row(key, title, icon):
        row = Gtk.ListBoxRow()
        row.pid = key
        b = Gtk.Box(spacing=12, margin_top=6, margin_bottom=6, margin_start=6)
        b.append(Gtk.Image(icon_name=icon))
        b.append(Gtk.Label(label=title, xalign=0))
        row.set_child(b)
        return row

    def _user_card(self):
        from intide.settings.shell_info import user_avatar
        box = Gtk.Box(spacing=12, margin_start=4, margin_end=12, margin_bottom=4, margin_top=4)
        av = Adw.Avatar(size=56, text=GLib.get_real_name(), show_initials=True)
        tex = user_avatar()
        if tex:
            av.set_custom_image(tex)
        box.append(av)
        tb = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, valign=Gtk.Align.CENTER)
        name = Gtk.Label(label=GLib.get_real_name() or GLib.get_user_name(), xalign=0)
        name.add_css_class("heading")
        tb.append(name)
        sub = Gtk.Label(label="Local account", xalign=0)
        sub.add_css_class("dim-label")
        sub.add_css_class("caption")
        tb.append(sub)
        box.append(tb)
        btn = Gtk.Button(child=box, halign=Gtk.Align.START)
        btn.add_css_class("flat")
        btn.connect("clicked", lambda *_: self.open_page("accounts"))
        return btn

    # ---- home ------------------------------------------------------------------------

    def _home_page(self):
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=24, margin_top=12, margin_bottom=36,
                      margin_start=24, margin_end=24)
        box.append(self._user_card())
        title = Gtk.Label(label="Settings")
        title.add_css_class("title-1")
        box.append(title)

        search = Gtk.SearchEntry(placeholder_text="Find a setting", halign=Gtk.Align.CENTER, hexpand=True)
        search.set_size_request(420, -1)
        search.add_css_class("home-search")
        box.append(search)
        self.home_search = search

        results = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE, visible=False, halign=Gtk.Align.CENTER)
        results.set_size_request(420, -1)
        results.add_css_class("boxed-list")
        results.connect("row-activated", lambda lb, row: self.open_page(row.pid))
        box.append(results)
        none = Gtk.Label(label="No settings found", visible=False)
        none.add_css_class("dim-label")
        box.append(none)

        tiles = Gtk.FlowBox(selection_mode=Gtk.SelectionMode.NONE, homogeneous=True, min_children_per_line=1,
                            max_children_per_line=4, column_spacing=12, row_spacing=12, valign=Gtk.Align.START)
        for cid, ctitle, icon, _ in CATEGORIES:
            b = Gtk.Box(spacing=14, margin_top=14, margin_bottom=14, margin_start=14, margin_end=14)
            b.append(Gtk.Image(icon_name=icon, pixel_size=32, valign=Gtk.Align.CENTER))
            text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2, hexpand=True, valign=Gtk.Align.CENTER)
            t = Gtk.Label(label=ctitle, xalign=0, wrap=True)
            t.add_css_class("heading")
            sub = Gtk.Label(label=CATEGORY_SUBTITLES.get(cid, ""), xalign=0, wrap=True, max_width_chars=24,
                            natural_wrap_mode=Gtk.NaturalWrapMode.WORD)
            sub.add_css_class("dim-label")
            sub.add_css_class("caption")
            text.append(t)
            text.append(sub)
            b.append(text)
            btn = Gtk.Button(child=b)
            btn.add_css_class("card")
            btn.add_css_class("home-tile")
            btn.connect("clicked", lambda *_, cid=cid: self.open_page(cid))
            tiles.append(btn)
        box.append(tiles)

        def on_search(*_):
            from intide.settings.registry import search_pages
            text = search.get_text()
            while (r := results.get_row_at_index(0)) is not None:
                results.remove(r)
            hits = search_pages(text, limit=12) if text else []
            for pid, ptitle, picon in hits:
                r = W.row(Adw.ActionRow, ptitle, subtitle=SUBTITLES.get(pid, ""), activatable=True)
                r.pid = pid
                r.add_prefix(Gtk.Image(icon_name=picon))
                r.add_suffix(Gtk.Image(icon_name="go-next-symbolic"))
                results.append(r)
            results.set_visible(bool(hits))
            none.set_visible(bool(text) and not hits)
            tiles.set_visible(not text)

        def on_activate(*_):
            r = results.get_row_at_index(0)
            if r is not None:
                self.open_page(r.pid)
        search.connect("search-changed", on_search)
        search.connect("activate", on_activate)

        clamp = Adw.Clamp(maximum_size=1000, child=box)
        sc = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, child=clamp, vexpand=True)
        tv = Adw.ToolbarView()
        tv.add_top_bar(_configure_headerbar(Adw.HeaderBar(show_title=False)))
        tv.set_content(sc)
        _scroll_border(tv)
        return tv

    # ---- navigation ------------------------------------------------------------

    def _show_category(self, cid):
        """Fill the sidebar with the category's pages (no selection yet)."""
        if cid == self._cat:
            return
        self._cat = cid
        _, title, _, subs = next(c for c in CATEGORIES if c[0] == cid)
        self.cat_title.set_text(title)
        self._filling = True
        while (r := self.sidebar.get_row_at_index(0)) is not None:
            self.sidebar.remove(r)
        for pid in subs:
            self.sidebar.append(self._nav_row(pid, *PAGE_INFO[pid]))
        self._filling = False

    def _select(self, pid):
        """Select pid's sidebar row without rebuilding the content."""
        self._filling = True
        i = 0
        while (r := self.sidebar.get_row_at_index(i)) is not None:
            if r.pid == pid:
                self.sidebar.select_row(r)
                break
            i += 1
        self._filling = False

    def _on_sidebar(self, lb, row):
        if row is None or getattr(self, "_filling", False):
            return
        self.nav.replace([self._page(row.pid)])
        self.split.set_show_content(True)

    def _page(self, pid):
        title, icon = PAGE_INFO[pid]
        try:
            content = build_page(pid)
        except Exception as e:  # keep the app usable if one page breaks
            import traceback
            traceback.print_exc()
            content = Adw.StatusPage(title="This page couldn't be loaded", description=str(e),
                                     icon_name="dialog-error-symbolic")
        return navigation_page(title, content, pid)

    def push(self, pid, animate=True):
        page = self._page(pid)
        if animate:
            self.nav.push(page)
        else:
            self.nav.set_animate_transitions(False) if hasattr(self.nav, "set_animate_transitions") else None
            self.nav.push(page)
            self.nav.set_animate_transitions(True) if hasattr(self.nav, "set_animate_transitions") else None
        self.split.set_show_content(True)

    def open_page(self, pid):
        """Open Home, a category (its first page) or a page, from anywhere."""
        if pid == "home":
            self.stack.set_visible_child_name("home")
            self.home_search.set_text("")
            self.home_search.grab_focus()
            return
        cat = next((c for c in CATEGORIES if c[0] == pid), None)
        if cat:
            pid = cat[3][0]
        root = PARENT_PAGES.get(pid, pid)
        cat = next((c for c in CATEGORIES if root in c[3]), None)
        if cat is None:
            print(f"intide-settings: unknown page {pid}")
            return
        self.search.set_text("")
        self._show_category(cat[0])
        self._select(root)
        stack = [self._page(root)] + ([self._page(pid)] if pid != root else [])
        self.nav.replace(stack)
        self.split.set_show_content(True)
        self.stack.set_visible_child_name("category")

    # ---- search -------------------------------------------------------------------

    def _on_search(self):
        from intide.settings.registry import search_pages
        text = self.search.get_text()
        while (r := self.results.get_row_at_index(0)) is not None:
            self.results.remove(r)
        hits = search_pages(text, limit=12) if text else []
        for pid, title, icon in hits:
            self.results.append(self._nav_row(pid, title, icon))
        self.results.set_visible(bool(text))
        self.sidebar.set_visible(not text)
        self.cat_title.set_visible(not text)

    def _activate_first_result(self):
        r = self.results.get_row_at_index(0)
        if r:
            self.open_page(r.pid)


class SettingsApp(Adw.Application):
    def __init__(self):
        super().__init__(application_id="org.intide.Settings", flags=Gio.ApplicationFlags.HANDLES_COMMAND_LINE)
        self.win = None

    def do_startup(self):
        Adw.Application.do_startup(self)
        Gtk.Settings.get_default().set_property("gtk-decoration-layout", ":minimize,maximize,close")
        Gtk.IconTheme.get_for_display(Gdk.Display.get_default()).add_search_path(data_path("icons"))
        css = Gtk.CssProvider()
        css.load_from_path(data_path("settings.css"))
        Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), css,
                                                  Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        quit_ = Gio.SimpleAction.new("quit", None)
        quit_.connect("activate", lambda *_: self.quit())
        self.add_action(quit_)
        self.set_accels_for_action("app.quit", ["<Ctrl>q"])
        self.set_accels_for_action("window.close", ["<Ctrl>w"])

    def do_command_line(self, cmdline):
        args = cmdline.get_arguments()[1:]
        if self.win is None:
            self.win = SettingsWindow(self)
            if not args:
                self.win.open_page("home")
        if args:
            self.win.open_page(args[0])
        self.win.present()
        if not args and self.win.stack.get_visible_child_name() == "home":
            # Type right away to search, like Windows Settings' home page.
            GLib.idle_add(lambda: self.win.home_search.grab_focus() and False)
        return 0


def main():
    return SettingsApp().run(sys.argv)
