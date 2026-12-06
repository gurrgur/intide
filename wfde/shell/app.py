"""wfde shell entry point: taskbars, flyouts, notifications, tray, OSD."""

import logging
import os
import signal
import sys

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
gi.require_version("Gtk4LayerShell", "1.0")
# Layer shell is Wayland-only: never fall back to X11 (Xwayland). PyGObject
# initializes GTK on import, so the backend is set around the import and
# restored afterwards, so apps launched from the shell don't inherit it.
_backend = os.environ.get("GDK_BACKEND")
os.environ["GDK_BACKEND"] = "wayland"
from gi.repository import Adw, Gdk, Gio, GLib, Gtk  # noqa: E402
if _backend is None:
    os.environ.pop("GDK_BACKEND", None)
else:
    os.environ["GDK_BACKEND"] = _backend

from wfde import data_path  # noqa: E402
from wfde.common.config import Config  # noqa: E402
from wfde.common.ipc import Wayfire  # noqa: E402

DBUS_XML = """
<node><interface name="org.wfde.Shell">
  <method name="Action"><arg type="s" name="name" direction="in"/></method>
  <method name="ShowOSD"><arg type="s" name="icon" direction="in"/><arg type="d" name="value" direction="in"/></method>
</interface></node>
"""


class Shell:
    def __init__(self, app):
        self.app = app
        from wfde.shell.windows import WindowTracker
        self.tracker = WindowTracker.get()
        self.cfg = Config.get()
        self.taskbars = {}
        self.desktops = {}
        self._load_css()

        from wfde.shell.clock import CalendarFlyout
        from wfde.shell.menus import PowerMenu, RunDialog
        from wfde.shell.notifications import Banners
        from wfde.shell.osd import OSD
        from wfde.shell.quicksettings import QuickSettings
        from wfde.shell.startmenu import StartMenu
        from wfde.services.caffeine import Caffeine
        self.caffeine = Caffeine(self.cfg)
        app.connect("shutdown", self._shutdown)
        self.start = StartMenu(app, (self._is_taskbar_pinned, self._pin_taskbar))
        self.quick = QuickSettings(app, self.caffeine)
        self.calendar = CalendarFlyout(app)
        self.run = RunDialog(app)
        self.power_menu = PowerMenu(app, self)
        self.banners = Banners(app)
        self.banners.suppress = self._fullscreen_focused
        self.osd = OSD(app)
        self.caffeine.restore()

        display = Gdk.Display.get_default()
        self.monitors = display.get_monitors()
        self.monitors.connect("items-changed", lambda *_: GLib.timeout_add(200, self._sync_monitors))
        self._sync_monitors()

        self.tracker.connect("action", lambda t, a: self.action(a))

        from wfde.services.nightlight import NightLight
        try:
            NightLight.get().apply()
        except Exception:
            logging.getLogger(__name__).exception("wfde: night light startup failed")
        from wfde.common.ini import is_labwc
        if is_labwc():
            from wfde.common.theme import TitleFontSync
            self.title_font = TitleFontSync(self.cfg)
        from wfde.shell.idle import Idle
        self.idle = Idle()
        from wfde.services.bluetooth import Bluetooth
        Bluetooth.get().connect("agent-request", self._on_bt_agent)

        self._register_dbus()
        # Theme integration is optional; initialize it after the shell starts.
        GLib.idle_add(self._start_qt_theme)

    def _start_qt_theme(self):
        try:
            from wfde.common.qt_theme import Sync
            self.qt_theme = Sync(self.cfg)
        except Exception:
            import traceback
            print("wfde-shell: could not start Qt theme sync", file=sys.stderr)
            traceback.print_exc()
        return GLib.SOURCE_REMOVE

    def _shutdown(self, *_):
        if hasattr(self, "idle"):
            self.idle.stop()
        self.caffeine.close()

    # ---- css / icons -------------------------------------------------------------

    def _load_css(self):
        display = Gdk.Display.get_default()
        Gtk.IconTheme.get_for_display(display).add_search_path(data_path("icons"))
        self.css = Gtk.CssProvider()
        self.css.load_from_path(data_path("shell.css"))
        Gtk.StyleContext.add_provider_for_display(display, self.css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        self.palette = Gtk.CssProvider()
        Gtk.StyleContext.add_provider_for_display(display, self.palette, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        sm = Adw.StyleManager.get_default()
        sm.connect("notify::dark", lambda *_: self._apply_palette())
        self.cfg.connect("changed", lambda c, k: k == "appearance.transparency" and self._apply_palette())
        self.cfg.connect("changed", lambda c, k: k == "appearance.dark_shell" and self._apply_color_scheme())
        self._apply_color_scheme()
        self._apply_palette()

    def _apply_color_scheme(self):
        """"Dark taskbar" option (Windows' separate Windows/app mode): force
        the whole shell dark, so libadwaita widgets in flyouts match too."""
        sm = Adw.StyleManager.get_default()
        sm.set_color_scheme(Adw.ColorScheme.FORCE_DARK if self.cfg["appearance.dark_shell"]
                            else Adw.ColorScheme.DEFAULT)

    def _apply_palette(self):
        dark = Adw.StyleManager.get_default().get_dark()
        name = "shell-dark.css" if dark else "shell-light.css"
        css = open(data_path(name)).read()
        if not self.cfg["appearance.transparency"]:
            css += "\n.wfde-surface { --wfde-alpha: 1; }"
        self.palette.load_from_string(css)

    # ---- monitors -------------------------------------------------------------

    def _sync_monitors(self):
        from wfde.shell.desktop import Desktop
        from wfde.shell.surface import FlyoutManager
        from wfde.shell.taskbar import Taskbar
        current = [self.monitors.get_item(i) for i in range(self.monitors.get_n_items())]
        for mon in list(self.taskbars):
            if mon not in current:
                self.taskbars.pop(mon).destroy()
                self.desktops.pop(mon).destroy()
                FlyoutManager.forget_monitor(mon)
        for mon in current:
            if mon not in self.taskbars:
                self.desktops[mon] = Desktop(self, mon)
                self.taskbars[mon] = Taskbar(self, mon)
                mon.connect("notify::geometry", lambda m, *_: self.taskbars.get(m) and
                            self.taskbars[m].tasklist.schedule_hints())
        return False

    def focused_taskbar(self):
        """Use compositor focus when known; otherwise the first/default monitor."""
        ipc = Wayfire.get()
        o = ipc.try_call("window-rules/get-focused-output") if ipc.supports("focused-output") else None
        name = (o or {}).get("info", {}).get("name") if isinstance(o, dict) else None
        for mon, tb in self.taskbars.items():
            if tb.connector == name:
                return tb
        return next(iter(self.taskbars.values()), None)

    def _tb(self, taskbar):
        return taskbar or self.focused_taskbar()

    def _side(self):
        return "center" if self.cfg["taskbar.alignment"] == "center" else "left"

    # ---- flyouts ----------------------------------------------------------------

    def toggle_start(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.start.toggle(tb.monitor, self._side())

    def open_search(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.start.open_search(tb.monitor, self._side())

    def toggle_quick_settings(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.quick.toggle(tb.monitor)

    def toggle_calendar(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.calendar.toggle(tb.monitor)

    def toggle_power_menu(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.power_menu.toggle(tb.monitor, self._side())

    def open_run(self, taskbar=None):
        tb = self._tb(taskbar)
        if tb:
            self.run.popup(tb.monitor, "left")

    def show_desktop(self):
        ipc = Wayfire.get()
        if ipc.supports("show-desktop"):
            ipc.try_call("wfde/show-desktop")

    def taskbar_menu(self, taskbar, x, y):
        menu = Gio.Menu()
        menu.append("System monitor", "tb.taskmgr")
        menu.append("Taskbar settings", "tb.settings")
        group = Gio.SimpleActionGroup()
        from wfde.common.apps import launch_preferred, spawn
        for name, cb in (("taskmgr", lambda: launch_preferred("task_manager")),
                         ("settings", lambda: spawn(["wfde-settings", "taskbar"]))):
            a = Gio.SimpleAction.new(name, None)
            a.connect("activate", lambda *_, cb=cb: cb())
            group.add_action(a)
        taskbar.insert_action_group("tb", group)
        pop = Gtk.PopoverMenu.new_from_model(menu)
        pop.set_has_arrow(False)
        pop.add_css_class("wfde-menu")
        pop.set_parent(taskbar.bar)
        r = Gdk.Rectangle()
        r.x, r.y, r.width, r.height = int(x), int(y), 1, 1
        pop.set_pointing_to(r)
        pop.set_position(Gtk.PositionType.TOP)
        pop.connect("closed", lambda p: GLib.idle_add(lambda: p.get_parent() and p.unparent()))
        pop.popup()

    def _is_taskbar_pinned(self, did):
        return did in self.cfg["pinned"]

    def _pin_taskbar(self, did, on):
        pinned = [p for p in self.cfg["pinned"] if p != did]
        if on:
            pinned.append(did)
        self.cfg.set("pinned", pinned)

    def _fullscreen_focused(self):
        """No banners over fullscreen apps (games, videos) or while the
        notification center is open."""
        if self.calendar.is_open:
            return True
        w = self.tracker.active()
        return bool(w and w.fullscreen)

    # ---- actions (keybindings, wfde-ctl) ----------------------------------------------

    def action(self, name):
        from wfde.common.apps import spawn
        from wfde.services import power
        from wfde.services.audio import SINK, SOURCE, Audio, volume_icon
        from wfde.services.brightness import Brightness
        name = name.replace("_", "-")
        audio = Audio.get()
        if name == "start-menu":
            self.toggle_start()
        elif name == "search":
            self.open_search()
        elif name == "quick-settings":
            self.toggle_quick_settings()
        elif name == "notification-center":
            self.toggle_calendar()
        elif name == "settings":
            spawn(["wfde-settings"])
        elif name == "run":
            self.open_run()
        elif name == "power-menu":
            self.toggle_power_menu()
        elif name == "lock":
            power.lock()
        elif name == "lock-ready":
            self.idle.lock_ready()
        elif name == "lock-released":
            self.idle.lock_released()
        elif name == "logout":
            power.logout()
        elif name in ("volume-up", "volume-down"):
            audio.step_default(0.05 if name == "volume-up" else -0.05)
            n = audio.default(SINK)
            if n:
                v = min(1.0, max(0.0, n.volume + (0.05 if name == "volume-up" else -0.05)))
                self._osd(volume_icon(n) if v > 0 else "audio-volume-muted-symbolic", v)
        elif name == "volume-mute":
            audio.toggle_mute()
            n = audio.default(SINK)
            if n:
                self._osd("audio-volume-muted-symbolic" if not n.mute else volume_icon(n),
                          0 if not n.mute else n.volume)
        elif name == "mic-mute":
            audio.toggle_mute(SOURCE)
            n = audio.default(SOURCE)
            if n:
                self._osd("microphone-disabled-symbolic" if not n.mute else "audio-input-microphone-symbolic",
                          0 if not n.mute else n.volume)
        elif name in ("brightness-up", "brightness-down"):
            b = Brightness.get()
            if b.available:
                b.step(0.05 if name == "brightness-up" else -0.05)
                self._osd("display-brightness-symbolic", b.value)
        elif name == "media-play-pause":
            from wfde.services.media import Media
            Media.get().play_pause()
        elif name == "media-next":
            from wfde.services.media import Media
            Media.get().next()
        elif name == "media-previous":
            from wfde.services.media import Media
            Media.get().previous()
        elif name == "show-desktop":
            self.show_desktop()
        elif name in ("terminal", "file-manager", "task-manager"):
            from wfde.common.apps import launch_preferred, open_uri
            if name == "file-manager" and not launch_preferred("file_manager"):
                open_uri(Gio.File.new_for_path(GLib.get_home_dir()).get_uri())
            elif name != "file-manager":
                launch_preferred(name.replace("-", "_"))
        elif name == "close-flyouts":
            from wfde.shell.surface import FlyoutManager
            FlyoutManager.close_current()
        else:
            print(f"wfde: unknown action {name}")

    def _osd(self, icon, value):
        tb = self.focused_taskbar()
        self.osd.show_value(icon, value, tb.monitor if tb else None)

    def _register_dbus(self):
        conn = self.app.get_dbus_connection()
        if conn is None:
            return
        info = Gio.DBusNodeInfo.new_for_xml(DBUS_XML)

        def on_call(conn, sender, path, iface, method, params, inv):
            if method == "Action":
                self.action(params.unpack()[0])
            elif method == "ShowOSD":
                icon, value = params.unpack()
                self._osd(icon, value)
            inv.return_value(None)
        conn.register_object("/org/wfde/Shell", info.interfaces[0], on_call, None, None)

    # ---- bluetooth pairing prompts ---------------------------------------------------

    def _on_bt_agent(self, bt, kind, device, value, reply):
        if kind == "cancel":
            if getattr(self, "_bt_dialog", None):
                self._bt_dialog.close()
            return
        heading = {"confirm": "Pair device?", "authorize": "Allow Bluetooth connection?", "pin": "Enter PIN",
                   "passkey": "Enter passkey", "display": "Pairing code"}.get(kind, "Bluetooth")
        body = {"confirm": f"Make sure this code is shown on “{device}”:\n\n{value}",
                "authorize": f"“{device}” wants to connect to this computer.",
                "pin": f"Enter the PIN for “{device}”.", "passkey": f"Enter the passkey shown on “{device}”.",
                "display": f"Type this code on “{device}”:\n\n{value}"}.get(kind, "")
        d = Adw.AlertDialog(heading=heading, body=body)
        entry = None
        if kind in ("pin", "passkey"):
            entry = Gtk.Entry()
            d.set_extra_child(entry)
        if reply is not None:
            d.add_response("no", "Cancel")
            d.add_response("yes", "Pair" if kind != "authorize" else "Allow")
            d.set_response_appearance("yes", Adw.ResponseAppearance.SUGGESTED)
            d.connect("response", lambda dlg, r: reply(r == "yes", entry.get_text() if entry else ""))
        else:
            d.add_response("ok", "OK")
        win = Adw.Window(application=self.app, title="Bluetooth", default_width=1, default_height=1)
        win.set_decorated(False)
        win.add_css_class("transparent-host")
        win.present()
        d.connect("closed", lambda *_: win.destroy())
        d.present(win)
        self._bt_dialog = d


def strip_layer_shell_preload():
    libs = [x for x in os.environ.get("LD_PRELOAD", "").replace(":", " ").split()
            if "libgtk4-layer-shell" not in x]
    if libs:
        os.environ["LD_PRELOAD"] = " ".join(libs)
    else:
        os.environ.pop("LD_PRELOAD", None)


def main():
    # gtk4-layer-shell must be loaded before libwayland-client.
    if "libgtk4-layer-shell" not in os.environ.get("LD_PRELOAD", ""):
        for p in ("/usr/lib/libgtk4-layer-shell.so", "/usr/lib/libgtk4-layer-shell.so.0",
                  "/usr/lib64/libgtk4-layer-shell.so", "/usr/lib/x86_64-linux-gnu/libgtk4-layer-shell.so.0"):
            if os.path.exists(p):
                os.environ["LD_PRELOAD"] = (p + " " + os.environ.get("LD_PRELOAD", "")).strip()
                pkg_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
                os.environ["PYTHONPATH"] = os.pathsep.join(
                    filter(None, [pkg_root, os.environ.get("PYTHONPATH")]))
                os.execv(sys.executable, [sys.executable, "-m", "wfde.shell"] + sys.argv[1:])
    # The library is loaded now. Don't pass the preload on to launched apps:
    # it would load GTK 4 into GTK 3 apps (Firefox, Electron, LibreOffice, ...)
    # and crash them at startup.
    strip_layer_shell_preload()
    if not Wayfire.get().available:
        print("wfde-shell: compositor backend unavailable; window buttons will not work.", file=sys.stderr)

    if Gdk.Display.get_default() is None:
        print("wfde-shell: cannot connect to the Wayland compositor", file=sys.stderr)
        return 1

    app = Adw.Application(application_id="org.wfde.Shell", flags=Gio.ApplicationFlags.DEFAULT_FLAGS)
    holder = {}

    def activate(app):
        if "shell" in holder:
            return
        # Without a compositor there's nothing to show. Exit with an error
        # instead of idling, so systemd sees the failure and a later start
        # (the next login) really starts a new shell.
        if Gdk.Display.get_default() is None:
            print("wfde-shell: no Wayland display", file=sys.stderr)
            holder["status"] = 1
            return
        try:
            holder["shell"] = Shell(app)
        except Exception:
            import traceback
            traceback.print_exc()
            holder["status"] = 1
            return
        app.hold()
    app.connect("activate", activate)
    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGTERM, lambda: (app.quit(), False)[1])
    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGINT, lambda: (app.quit(), False)[1])
    status = app.run([sys.argv[0]])
    return holder.get("status", status)
