"""Apps: default apps and startup apps."""

import os

from gi.repository import Adw, Gio, GLib, Gtk

from intide.common.config import Config
from intide.settings import widgets as W

ROLES = [
    ("Web browser", "x-scheme-handler/https", ["x-scheme-handler/http", "text/html"], "web-browser-symbolic"),
    ("Email", "x-scheme-handler/mailto", [], "mail-unread-symbolic"),
    ("File manager", "inode/directory", [], "system-file-manager-symbolic"),
    ("Music player", "audio/mpeg", ["audio/flac", "audio/x-vorbis+ogg", "audio/ogg", "audio/x-wav"],
     "audio-x-generic-symbolic"),
    ("Video player", "video/mp4", ["video/x-matroska", "video/webm", "video/x-msvideo"], "video-x-generic-symbolic"),
    ("Photo viewer", "image/jpeg", ["image/png", "image/webp", "image/gif"], "image-x-generic-symbolic"),
    ("Text editor", "text/plain", [], "text-x-generic-symbolic"),
    ("PDF reader", "application/pdf", [], "x-office-document-symbolic"),
]


def default_apps():
    p = W.page()
    g = W.group(p, "Set defaults for applications")
    for title, main, extra, icon in ROLES:
        apps = Gio.AppInfo.get_all_for_type(main)
        if not apps:
            continue
        r = W.row(Adw.ComboRow, title)
        r.add_prefix(Gtk.Image(icon_name=icon))
        r.set_model(Gtk.StringList.new([a.get_display_name() for a in apps]))
        cur = Gio.AppInfo.get_default_for_type(main, False)
        for i, a in enumerate(apps):
            if cur and a.get_id() == cur.get_id():
                r.set_selected(i)

        def changed(row, _, apps=apps, main=main, extra=extra):
            a = apps[row.get_selected()]
            for t in [main] + extra:
                try:
                    a.set_as_default_for_type(t)
                except GLib.Error:
                    pass
        r.connect("notify::selected", changed)
        g.add(r)
    g2 = W.group(p, "Terminal and tools", "Commands used by Start, the Win+X menu and keyboard shortcuts")
    cfg = Config.get()
    W.entry_row(g2, "Terminal command (empty: automatic)", W.ConfigKey("commands.terminal"))
    W.entry_row(g2, "Task manager command (empty: automatic)", W.ConfigKey("commands.task_manager"))
    W.entry_row(g2, "Lock screen command", W.ConfigKey("commands.lock"))
    return p


def _autostart_entries():
    seen = {}
    dirs = [os.path.join(d, "autostart") for d in reversed(GLib.get_system_config_dirs())]
    dirs.append(os.path.join(GLib.get_user_config_dir(), "autostart"))
    for d in dirs:
        try:
            for name in os.listdir(d):
                if name.endswith(".desktop"):
                    seen[name] = os.path.join(d, name)
        except OSError:
            continue
    return seen


def _enabled(path):
    kf = GLib.KeyFile()
    try:
        kf.load_from_file(path, GLib.KeyFileFlags.NONE)
    except GLib.Error:
        return False, None
    def get_bool(k):
        try:
            return kf.get_boolean("Desktop Entry", k)
        except GLib.Error:
            return None
    hidden = get_bool("Hidden")
    gnome = get_bool("X-GNOME-Autostart-enabled")
    enabled = not hidden and gnome is not False
    # OnlyShowIn / NotShowIn against our desktop name
    desk = (os.environ.get("XDG_CURRENT_DESKTOP") or "intide").split(":")
    try:
        only = kf.get_string_list("Desktop Entry", "OnlyShowIn")
        if only and not set(only) & set(desk):
            return enabled, "Not started in this desktop"
    except GLib.Error:
        pass
    return enabled, kf


def startup():
    p = W.page()
    g = W.group(p, "Startup apps", "Apps that start when you sign in")
    user_dir = os.path.join(GLib.get_user_config_dir(), "autostart")
    for name, path in sorted(_autostart_entries().items()):
        try:
            info = Gio.DesktopAppInfo.new_from_filename(path)
        except TypeError:
            info = None
        if info is None:
            continue
        enabled, extra = _enabled(path)
        r = W.row(Adw.SwitchRow, info.get_display_name(), subtitle=(extra if isinstance(extra, str) else
                                                                   info.get_description() or "") or "",
                          active=enabled)
        r.add_prefix(Gtk.Image(gicon=info.get_icon() or Gio.ThemedIcon.new("application-x-executable"),
                               pixel_size=24))
        if isinstance(extra, str):
            r.set_sensitive(False)

        def toggle(row, _, name=name, path=path):
            os.makedirs(user_dir, exist_ok=True)
            target = os.path.join(user_dir, name)
            kf = GLib.KeyFile()
            kf.load_from_file(path, GLib.KeyFileFlags.KEEP_COMMENTS | GLib.KeyFileFlags.KEEP_TRANSLATIONS)
            kf.set_boolean("Desktop Entry", "Hidden", not row.get_active())
            kf.set_boolean("Desktop Entry", "X-GNOME-Autostart-enabled", row.get_active())
            kf.save_to_file(target)
        r.connect("notify::active", toggle)
        g.add(r)
    return p
