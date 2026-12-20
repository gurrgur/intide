"""Personalization: background, colors, themes & fonts, taskbar, start."""

import glob
import os
from gettext import gettext as _

from gi.repository import Adw, Gdk, Gio, GLib, Gtk

from intide.common import theme, thumbnails
from intide.common.config import Config
from intide.settings import widgets as W
from intide.settings.widgets import ConfigKey, GSetting, IniKey

IMG_EXT = (".jpg", ".jpeg", ".png", ".webp", ".jxl", ".avif")


def _wallpapers():
    dirs = ["/usr/share/backgrounds", "/usr/share/wallpapers", os.path.expanduser("~/Pictures/Wallpapers"),
            os.path.expanduser("~/.local/share/backgrounds")]
    files = []
    for d in dirs:
        for path in glob.glob(os.path.join(d, "**", "*"), recursive=True):
            if path.lower().endswith(IMG_EXT) and "/contents/screenshot" not in path:
                files.append(path)
    return sorted(set(files))[:60]


def _tides_settings(p):
    g = W.group(p, _("Tides"))
    location = W.combo_row(g, _("Location"), ConfigKey("appearance.tides_location"),
                           [("timezone", _("Time zone")), ("manual", _("Manual"))],
                           subtitle=_("Your location is estimated from a city in your time zone. "
                                      "Enter coordinates for greater accuracy. No IP lookup."))

    def coordinate(title, key, limit):
        binding = ConfigKey(key)
        row = Adw.SpinRow.new_with_range(-limit, limit, 0.01)
        row.set_title(title)
        row.set_digits(4)
        row.set_update_policy(Gtk.SpinButtonUpdatePolicy.IF_VALID)

        pending = 0

        def cancel():
            nonlocal pending
            if pending:
                GLib.source_remove(pending)
                pending = 0

        def refresh():
            cancel()
            value = binding.get()
            if type(value) not in (float, int) or value != value:
                value = 0.0
            with row.handler_block(changed_id):
                row.set_value(max(-limit, min(limit, value)))

        def commit():
            nonlocal pending
            pending = 0
            if not W._save(binding, round(row.get_value(), 4), row):
                refresh()
            return GLib.SOURCE_REMOVE

        def changed(*args):
            nonlocal pending
            cancel()
            pending = GLib.timeout_add(400, commit)

        def flush():
            if pending:
                # Propagate save errors to the weather row before enabling Live.
                binding.set(round(row.get_value(), 4))
                cancel()

        def unrealize(*args):
            if pending:
                cancel()
                commit()

        changed_id = row.connect("notify::value", changed)
        row.connect("unrealize", unrealize)
        refresh()
        binding.watch(refresh)
        g.add(row)
        return row, flush

    lat, flush_lat = coordinate(_("Latitude (°)"), "appearance.tides_latitude", 90)
    lon, flush_lon = coordinate(_("Longitude (°)"), "appearance.tides_longitude", 180)

    class WeatherKey(ConfigKey):
        def set(self, value):
            if value == "live":
                flush_lat()
                flush_lon()
            super().set(value)

    def show_coordinates(*args):
        manual = location.get_selected() == 1
        lat.set_visible(manual)
        lon.set_visible(manual)
    location.connect("notify::selected", show_coordinates)
    show_coordinates()

    W.combo_row(g, _("Motion"), ConfigKey("appearance.tides_motion"),
                [("auto", _("Automatic")), ("static", _("Static"))],
                subtitle=_("Automatic slows animation on battery and stops it on low power. "
                           "Static still follows daylight."))
    W.combo_row(g, _("Weather"), WeatherKey("appearance.tides_weather"),
                [("clear", _("Clear")), ("overcast", _("Overcast")), ("rain", _("Rain")),
                 ("snow", _("Snow")), ("live", _("Live"))],
                subtitle=_("Only Live sends coordinates rounded to 0.1° to Open-Meteo via curl. "
                           "If unavailable, skies stay clear."))
    credit = Gtk.LinkButton.new_with_label("https://open-meteo.com/", _("Weather data by Open-Meteo"))
    credit.set_halign(Gtk.Align.START)
    g.add(credit)
    return g


def background():
    cfg = Config.get()
    p = W.page()
    g = W.group(p)
    preview = Gtk.Picture(content_fit=Gtk.ContentFit.COVER, height_request=200, can_shrink=True)
    preview.add_css_class("wallpaper-thumb")
    preview.set_overflow(Gtk.Overflow.HIDDEN)
    g.add(preview)

    modes = ("lunation", "lowrise", "almanac")
    kind = W.row(Adw.ComboRow, _("Personalize your background"))
    kind.set_model(Gtk.StringList.new([_("Picture"), _("Solid color"), _("Tides")]))
    g.add(kind)
    mode = W.row(Adw.ComboRow, _("Mode"))
    mode.set_model(Gtk.StringList.new([_("Lunation"), _("Lowrise"), _("Almanac")]))
    g.add(mode)

    def update_preview():
        path = os.path.expanduser(cfg["appearance.wallpaper"] or "") if kind.get_selected() == 0 else ""
        preview.want = path
        if path and os.path.exists(path):
            # Decoding a full-size wallpaper on the UI thread stalls the page.
            def show(tex):
                if preview.want == path:
                    preview.set_paintable(tex)
            thumbnails.load(path, "x-large", show)
            preview.set_visible(True)
        else:
            preview.set_paintable(None)
            preview.set_visible(False)

    tides = _tides_settings(p)

    pics = W.group(p, "Recent images")
    flow = Gtk.FlowBox(selection_mode=Gtk.SelectionMode.NONE, max_children_per_line=5, min_children_per_line=2,
                       row_spacing=8, column_spacing=8, homogeneous=True)
    pics.add(flow)
    scanned = False

    def choose_picture(path):
        cfg.set("appearance.wallpaper", path)
        cfg.set("appearance.wallpaper_solid", False)
        kind.set_selected(0)

    def populate():
        nonlocal scanned
        if scanned:
            return
        scanned = True
        for path in _wallpapers():
            btn = Gtk.Button()
            btn.add_css_class("flat")
            pic = Gtk.Picture(content_fit=Gtk.ContentFit.COVER, width_request=140, height_request=90,
                              can_shrink=True)
            pic.add_css_class("wallpaper-thumb")
            pic.set_overflow(Gtk.Overflow.HIDDEN)
            thumbnails.load(path, "large", pic.set_paintable)
            btn.set_child(pic)
            btn.set_tooltip_text(os.path.basename(path))
            btn.connect("clicked", lambda *_, path=path: choose_picture(path))
            flow.append(btn)

    browse = W.row(Adw.ActionRow, "Choose a photo")
    bb = Gtk.Button(label="Browse photos", valign=Gtk.Align.CENTER)

    def pick(*_):
        dlg = Gtk.FileDialog(title="Choose a background")
        f = Gtk.FileFilter()
        f.add_pixbuf_formats()
        f.set_name("Images")
        store = Gio.ListStore.new(Gtk.FileFilter)
        store.append(f)
        dlg.set_filters(store)

        def done(d, res):
            try:
                file = d.open_finish(res)
            except GLib.Error:
                return
            choose_picture(file.get_path())
        dlg.open(p.get_root(), None, done)
    bb.connect("clicked", pick)
    browse.add_suffix(bb)
    pics.add(browse)
    W.combo_row(pics, "Choose a fit for your desktop image", ConfigKey("appearance.wallpaper_mode"),
                [("fill", "Fill"), ("fit", "Fit"), ("stretch", "Stretch"), ("center", "Center")])

    colors = W.group(p, "Background color")
    crow = W.row(Adw.ActionRow, "Color", subtitle="Also shown around pictures that don't fill the screen")
    cb = Gtk.ColorDialogButton(dialog=Gtk.ColorDialog(with_alpha=False), valign=Gtk.Align.CENTER)
    rgba = Gdk.RGBA()
    rgba.parse(cfg["appearance.wallpaper_color"] or "#1c3f6e")
    cb.set_rgba(rgba)
    cb.connect("notify::rgba", lambda b, _: cfg.set("appearance.wallpaper_color", "#%02x%02x%02x" % (
        int(b.get_rgba().red * 255), int(b.get_rgba().green * 255), int(b.get_rgba().blue * 255))))
    crow.add_suffix(cb)
    colors.add(crow)

    def display():
        dynamic = kind.get_selected() == 2
        mode.set_visible(dynamic)
        tides.set_visible(dynamic)
        colors.set_visible(not dynamic)
        pics.set_visible(kind.get_selected() == 0)
        if pics.get_visible():
            populate()
        mode.set_subtitle((
            _("Centered Sun or Moon following local time and the actual lunar phase."),
            _("The centered Sun or Moon stays lower in the sky, following local time and lunar phase."),
            _("Panoramic sky with the Sun and Moon at their true azimuth and elevation."),
        )[mode.get_selected()])
        update_preview()

    def refresh(config, key):
        if key not in ("appearance.tides", "appearance.wallpaper", "appearance.wallpaper_solid"):
            return
        current = config["appearance.tides"]
        with kind.handler_block(kind_id), mode.handler_block(mode_id):
            if current in modes:
                mode.set_selected(modes.index(current))
                kind.set_selected(2)
            else:
                kind.set_selected(1 if config.lookup("appearance.wallpaper_solid") else 0)
        display()

    def on_kind(*args):
        selected = kind.get_selected()
        try:
            with cfg.handler_block(config_id):
                if selected != 2:
                    cfg.set("appearance.wallpaper_solid", selected == 1)
                cfg.set("appearance.tides", modes[mode.get_selected()] if selected == 2 else "off")
        except OSError as error:
            W.toast(kind, str(error))
            refresh(cfg, "appearance.tides")
            return
        display()

    kind_id = kind.connect("notify::selected", on_kind)
    mode_id = mode.connect("notify::selected", on_kind)
    config_id = cfg.connect("changed", refresh)
    refresh(cfg, "appearance.tides")
    return p


def colors():
    p = W.page()
    g = W.group(p, "Choose your mode", "Light or dark for the taskbar, Start, apps and window frames")

    class Mode(W.Binding):
        def get(self):
            return "dark" if theme.is_dark() else "light"

        def set(self, v):
            theme.set_dark(v == "dark")

        def watch(self, cb):
            s = theme.settings()
            if s is not None:
                self._s = s
                self._s.connect("changed::color-scheme", lambda *_: cb())
    W.combo_row(g, "Choose your mode", Mode(), [("light", "Light"), ("dark", "Dark")])
    W.switch_row(g, "Dark taskbar and Start", ConfigKey("appearance.dark_shell"),
                 subtitle="Keep the taskbar, Start and their popups dark in light mode")
    W.switch_row(g, "Transparency effects", ConfigKey("appearance.transparency"),
                 subtitle="The taskbar is slightly see-through")

    acc = W.group(p, "Accent color", "Used by apps, Start, the taskbar and quick settings")
    if GSetting(theme.IFACE, "accent-color").available:
        row = W.row(Adw.ActionRow, "Accent color")
        box = Gtk.Box(spacing=8, valign=Gtk.Align.CENTER)
        group_btn = None
        current = theme.accent()
        css = Gtk.CssProvider()
        css.load_from_string("\n".join(f".accent-{n} {{ background: {c}; }}" for n, c in theme.ACCENT_HEX.items()))
        Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), css,
                                                  Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        for name in theme.ACCENTS:
            b = Gtk.ToggleButton(tooltip_text=name.title())
            b.add_css_class("accent-chip")
            b.add_css_class(f"accent-{name}")
            if group_btn:
                b.set_group(group_btn)
            else:
                group_btn = b
            b.set_active(name == current)
            def select_accent(button, n=name):
                if button.get_active():
                    try:
                        theme.set_accent(n)
                    except (OSError, ValueError, NotImplementedError) as error:
                        W.toast(p, str(error))
            b.connect("toggled", select_accent)
            box.append(b)
        row.add_suffix(box)
        acc.add(row)
    else:
        acc.set_description("Your GNOME settings schemas don't support accent colors.")
    _qt_colors(p)
    return p


_QT_STATUS = {
    "missing": "intide's Qt platform theme plugin is missing, so Qt and KDE apps can't use these colors. "
               "Reinstall intide, then sign in again.",
    "relogin": "Sign out and back in so Qt and KDE apps start using these colors.",
    "other": "Qt apps use the \u201c{}\u201d platform theme (QT_QPA_PLATFORMTHEME), so they ignore these colors.",
}


def _qt_colors(p):
    from intide.common import qt_theme
    g = W.group(p, "Qt and KDE apps", "Color schemes that Qt and KDE apps use in light and dark mode")
    status, detail = qt_theme.platform_theme_status()
    if status in _QT_STATUS:
        note = W.row(Adw.ActionRow, _QT_STATUS[status].format(detail))
        note.add_css_class("property")
        note.add_prefix(Gtk.Image(icon_name="dialog-information-symbolic"))
        g.add(note)
    found = qt_theme.schemes()
    options = sorted(((sid, name) for sid, (name, _) in found.items()), key=lambda o: o[1].lower())
    cfg = Config.get()
    for key, title, default in (("appearance.qt_light_scheme", "Light mode colors", qt_theme.DEFAULT_LIGHT),
                                ("appearance.qt_dark_scheme", "Dark mode colors", qt_theme.DEFAULT_DARK)):
        current = cfg[key]
        current = current if isinstance(current, str) else default
        opts = list(options)
        if current not in found:
            # Missing (uninstalled) scheme: show it, the shell falls back to intide's own.
            opts.insert(0, (current, f"{current} (not installed)"))
        W.combo_row(g, title, ConfigKey(key), opts,
                    subtitle="Default: " + (found[default][0] if default in found else default))
    W.switch_row(g, "Use my accent color", ConfigKey("appearance.qt_accent"),
                 subtitle="Selection and focus highlights in Qt apps follow the accent color")


def _theme_names(kind):
    """kind: "gtk3" (has gtk-3.0/), "icons" (has index.theme and real icons), "cursors"."""
    if kind == "gtk3":
        bases = [os.path.expanduser("~/.themes"), os.path.expanduser("~/.local/share/themes")] + \
            [os.path.join(d, "themes") for d in GLib.get_system_data_dirs()]
    else:
        bases = _icon_bases()
    names = set()
    for b in bases:
        try:
            entries = os.listdir(b)
        except OSError:
            continue
        for n in entries:
            d = os.path.join(b, n)
            if kind == "gtk3" and os.path.isdir(os.path.join(d, "gtk-3.0")):
                names.add(n)
            elif kind == "cursors" and os.path.isdir(os.path.join(d, "cursors")):
                names.add(n)
            elif kind == "icons" and os.path.isfile(os.path.join(d, "index.theme")) and n not in (
                    "default", "hicolor", "locolor") and len(os.listdir(d)) > 2:
                names.add(n)
    return sorted(names, key=str.lower)


def _labwc_title_font_rows(g):
    """Title bars follow the interface font unless a custom font is chosen."""
    from gi.repository import Pango
    follow = ConfigKey("appearance.title_font_follow")
    custom = ConfigKey("appearance.title_font")
    font = W.row(Adw.ActionRow, "Title bar font", subtitle="Family, style and size")
    btn = Gtk.FontDialogButton(dialog=Gtk.FontDialog(), valign=Gtk.Align.CENTER,
                               level=Gtk.FontLevel.FONT, use_font=True, use_size=True)
    font.add_suffix(btn)
    busy = [False]

    def refresh():
        busy[0] = True
        btn.set_font_desc(Pango.FontDescription.from_string(theme.title_font()))
        font.set_sensitive(not follow.get())
        busy[0] = False

    def chosen(b, _):
        if busy[0] or follow.get() or not b.get_font_desc():
            return
        custom.set(b.get_font_desc().to_string())

    def follow_changed(on):
        if not on and not custom.get():
            # Start the custom font from what the title bars use now.
            custom.set(theme.title_font())
        refresh()

    W.switch_row(g, "Use interface font for title bars", follow, on_change=follow_changed)
    btn.connect("notify::font-desc", chosen)
    follow.watch(refresh)
    custom.watch(refresh)
    refresh()
    g.add(font)


def themes():
    p = W.page()
    iface = "org.gnome.desktop.interface"
    g = W.group(p, "Themes")
    gtk3 = _theme_names("gtk3")
    W.combo_row(g, "GTK 3 app theme", GSetting(iface, "gtk-theme"), [(t, t) for t in gtk3],
                subtitle="GTK 4 apps follow light/dark mode and the accent color")
    icon_themes = _theme_names("icons")
    W.combo_row(g, "Icons", GSetting(iface, "icon-theme"), [(t, t) for t in icon_themes])

    cursors = _theme_names("cursors")

    class Cursor(W.Binding):
        def get(self):
            return GSetting(iface, "cursor-theme").get()

        def set(self, v):
            GSetting(iface, "cursor-theme").set(v)
            IniKey("input/cursor_theme").set(v)

    class CursorSize(W.Binding):
        def get(self):
            return GSetting(iface, "cursor-size").get()

        def set(self, v):
            GSetting(iface, "cursor-size").set(int(v))
            from intide.common.ini import set_options
            set_options({"input/cursor_size": int(v),
                         "input/cursor_theme": GSetting(iface, "cursor-theme").get() or "default"})
    W.combo_row(g, "Mouse pointer", Cursor(), [(c, c) for c in cursors])
    W.combo_row(g, "Pointer size", CursorSize(), [(24, "Default (24)"), (32, "Large (32)"), (48, "Larger (48)"),
                                                  (64, "Largest (64)")])

    frames = W.group(p, "Window frames",
                     "Windows 11 native frames. Colors follow Personalization → Colors with the Intide theme. "
                     "App rules set outline-only frames, title bar colors and more per app.")
    W.spin_row(frames, "Corner radius (px)", IniKey("labwc/corner_radius", int, 8), 0, 16, 1)
    _labwc_title_font_rows(frames)
    W.nav_row(frames, "App rules", "Frame, title bar color and fullscreen refresh rate per app",
              None, lambda: p.get_root().open_page("outline-apps"))

    f = W.group(p, "Fonts")

    def font_row(title, key):
        r = W.row(Adw.ActionRow, title)
        s = GSetting(iface, key)
        btn = Gtk.FontDialogButton(dialog=Gtk.FontDialog(), valign=Gtk.Align.CENTER,
                                   level=Gtk.FontLevel.FONT)
        from gi.repository import Pango
        if s.get():
            btn.set_font_desc(Pango.FontDescription.from_string(s.get()))
        btn.connect("notify::font-desc", lambda b, _: b.get_font_desc() and s.set(b.get_font_desc().to_string()))
        r.add_suffix(btn)
        f.add(r)
    font_row("Interface text", "font-name")
    font_row("Documents", "document-font-name")
    font_row("Monospace", "monospace-font-name")
    W.combo_row(f, "Font smoothing", GSetting(iface, "font-antialiasing"),
                [("grayscale", "Standard (grayscale)"), ("rgba", "Subpixel (LCD)"), ("none", "None")])
    W.combo_row(f, "Hinting", GSetting(iface, "font-hinting"),
                [("none", "None"), ("slight", "Slight"), ("medium", "Medium"), ("full", "Full")])
    return p


def _icon_bases():
    return [os.path.expanduser("~/.icons"), os.path.expanduser("~/.local/share/icons")] + \
        [os.path.join(d, "icons") for d in GLib.get_system_data_dirs()]


def taskbar():
    p = W.page()
    g = W.group(p, "Taskbar items")
    task_view = W.switch_row(g, "Task view", ConfigKey("taskbar.task_view"))
    from intide.common.overview import observe
    def update(row, supported, enabled):
        row.set_sensitive(supported and enabled)
        row.set_subtitle("" if supported and enabled else
                         "Unavailable: overview is disabled or unsupported by the running compositor")
    observe(task_view, update)
    g2 = W.group(p, "Taskbar behaviors")
    W.combo_row(g2, "Taskbar alignment", ConfigKey("taskbar.alignment"),
                [("left", "Left"), ("center", "Center"), ("auto", "Auto (center on displays wider than 16:9)")])
    W.combo_row(g2, "Combine taskbar buttons and hide labels", ConfigKey("taskbar.combine"),
                [("always", "Always"), ("never", "Never")])
    W.combo_row(g2, "When using multiple displays, show my taskbar apps on", ConfigKey("taskbar.buttons_on"),
                [("all", "All taskbars"), ("own", "Taskbar where the window is open")])
    workspace = W.switch_row(g2, "Show windows of the current desktop only", ConfigKey("taskbar.current_workspace_only"))
    W.switch_row(g2, "Select the far corner of the taskbar to show the desktop", ConfigKey("taskbar.show_desktop"))
    workspace.set_sensitive(False)
    workspace.set_subtitle("Unavailable: labwc does not expose window workspace membership")
    W.switch_row(g2, "Show seconds in the system tray clock", ConfigKey("taskbar.seconds"))
    g3 = W.group(p, "System tray")
    W.switch_row(g3, "Hide icons in the overflow menu", ConfigKey("taskbar.tray_overflow"),
                 subtitle="Tray icons go behind the ^ button")
    W.combo_row(g3, "Touch keyboard", ConfigKey("taskbar.touch_keyboard"),
                [("auto", "When a touchscreen or pen is connected"), ("always", "Always"), ("never", "Never")])
    return p


def start():
    p = W.page()
    cfg = Config.get()
    lg = W.group(p, "Start button")
    W.combo_row(lg, "Logo", ConfigKey("appearance.start_logo"),
                [("intide", "intide"), ("distro", "Distribution logo")])
    g = W.group(p, "Folders", "Choose which folders appear on Start next to the power button")
    from intide.settings.shell_info import FOLDERS

    for key, (title, icon, _) in FOLDERS.items():
        r = W.row(Adw.SwitchRow, title, active=key in cfg["start.folders"])
        r.add_prefix(Gtk.Image(icon_name=icon))

        def toggled(row, _, key=key):
            cur = [k for k in cfg["start.folders"] if k != key]
            if row.get_active():
                cur.append(key)
            order = list(FOLDERS)
            cfg.set("start.folders", sorted(cur, key=order.index))
        r.connect("notify::active", toggled)
        g.add(r)
    g2 = W.group(p, "Pinned", "Right-click an app in Start to pin or unpin it. Drag pinned apps to reorder them.")
    reset = W.row(Adw.ActionRow, "Reset pinned apps")
    b = Gtk.Button(label="Reset", valign=Gtk.Align.CENTER)
    from intide.common.config import DEFAULTS
    b.connect("clicked", lambda *_: cfg.set("start.pinned", DEFAULTS["start"]["pinned"]))
    reset.add_suffix(b)
    g2.add(reset)
    return p
