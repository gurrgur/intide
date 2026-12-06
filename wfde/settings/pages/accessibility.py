"""Accessibility and Accounts."""

import os
import shutil

from gi.repository import Adw, Gio, GLib, Gtk

from wfde.settings import widgets as W
from wfde.settings.widgets import GSetting, IniKey
from wfde.common.ini import is_labwc, set_options

IFACE = "org.gnome.desktop.interface"


def accessibility():
    p = W.page()
    g = W.group(p, "Vision")
    W.scale_row(g, "Text size", GSetting(IFACE, "text-scaling-factor"), 1.0, 2.0, 0.05, digits=2,
                fmt=lambda v: f"{round(v * 100)}%", marks=[(1.0, None), (1.25, None), (1.5, None)])

    class CursorSize(W.Binding):
        def get(self):
            return GSetting(IFACE, "cursor-size").get()

        def set(self, v):
            GSetting(IFACE, "cursor-size").set(int(v))
            if is_labwc():
                set_options({"input/cursor_size": int(v),
                             "input/cursor_theme": GSetting(IFACE, "cursor-theme").get() or "default"})
            else:
                IniKey("input/cursor_size", int).set(int(v))
    W.combo_row(g, "Mouse pointer size", CursorSize(),
                [(24, "Default"), (32, "Large"), (48, "Larger"), (64, "Largest")])
    W.switch_row(g, "Animation effects", GSetting(IFACE, "enable-animations"),
                 subtitle="Animations in apps that respect this setting")
    W.switch_row(g, "High contrast", _HighContrast())
    g2 = W.group(p, "Interaction")
    W.switch_row(g2, "Sticky keys", GSetting("org.gnome.desktop.a11y.keyboard", "stickykeys-enable"),
                 subtitle="Only apps that implement it themselves")
    W.switch_row(g2, "Show the location of the pointer when Ctrl is pressed",
                 GSetting(IFACE, "locate-pointer"))
    return p


class _HighContrast(W.Binding):
    def get(self):
        return GSetting("org.gnome.desktop.a11y.interface", "high-contrast").get() or False

    def set(self, v):
        GSetting("org.gnome.desktop.a11y.interface", "high-contrast").set(bool(v))


def _user_proxy():
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    try:
        r = bus.call_sync("org.freedesktop.Accounts", "/org/freedesktop/Accounts", "org.freedesktop.Accounts",
                          "FindUserByName", GLib.Variant("(s)", (GLib.get_user_name(),)), None,
                          Gio.DBusCallFlags.NONE, 2000, None)
    except GLib.Error:
        return None
    return Gio.DBusProxy.new_sync(bus, Gio.DBusProxyFlags.NONE, None, "org.freedesktop.Accounts",
                                  r.unpack()[0], "org.freedesktop.Accounts.User", None)


def accounts():
    p = W.page()
    user = _user_proxy()
    g = W.group(p, "Your info")
    from wfde.settings.shell_info import user_avatar
    av = Adw.Avatar(size=96, text=GLib.get_real_name(), show_initials=True, halign=Gtk.Align.CENTER)
    tex = user_avatar()
    if tex:
        av.set_custom_image(tex)
    box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, margin_bottom=12)
    box.append(av)
    g.add(box)
    if user is None:
        g.set_description("AccountsService is not available.")
        return p
    name = W.row(Adw.EntryRow, "Name", show_apply_button=True, text=GLib.get_real_name())
    name.connect("apply", lambda r: user.call("SetRealName", GLib.Variant("(s)", (r.get_text(),)),
                                              Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None,
                                              lambda *_: W.toast(p, "Name changed")))
    g.add(name)
    pic = W.row(Adw.ActionRow, "Profile picture")
    b = Gtk.Button(label="Browse files", valign=Gtk.Align.CENTER)

    def browse(*_):
        dlg = Gtk.FileDialog(title="Choose a picture")

        def done(d, res):
            try:
                f = d.open_finish(res)
            except GLib.Error:
                return
            path = f.get_path()
            user.call("SetIconFile", GLib.Variant("(s)", (path,)),
                      Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None, None)
            # ~/.face for apps that read it directly
            try:
                shutil.copyfile(path, os.path.expanduser("~/.face"))
            except OSError:
                pass
            try:
                from gi.repository import Gdk
                av.set_custom_image(Gdk.Texture.new_from_filename(path))
            except GLib.Error:
                pass
        dlg.open(p.get_root(), None, done)
    b.connect("clicked", browse)
    pic.add_suffix(b)
    g.add(pic)
    g2 = W.group(p, "Sign-in options")
    pw = W.row(Adw.ActionRow, "Password", subtitle="Change your password in a terminal")
    pb = Gtk.Button(label="Change", valign=Gtk.Align.CENTER)

    def change_pw(*_):
        from wfde.common.apps import preferred, spawn
        term = preferred("terminal")
        if term is None:
            W.toast(p, "No terminal found")
            return
        exe = term if isinstance(term, str) else term.get_executable()
        spawn([exe, "-e", "passwd"])
    pb.connect("clicked", change_pw)
    pw.add_suffix(pb)
    g2.add(pw)
    return p
