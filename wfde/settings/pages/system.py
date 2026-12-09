"""System: sound, notifications, power, multitasking, about, night light."""

import os
import platform
import re
import socket

from gi.repository import Adw, Gio, GLib, Gtk

from wfde import VERSION
from wfde.common.config import Config
from wfde.settings import widgets as W
from wfde.settings.widgets import ConfigKey, IniKey
from wfde.common.ini import is_labwc

# ---- night light (shown on the Display page) ----------------------------------------


def night_light_group(page):
    from wfde.services.nightlight import NightLight
    nl = NightLight.get()
    g = W.group(page, "Night light", "Warmer colors to help you sleep" +
                ("" if nl.available else " (needs gammastep)"))
    W.switch_row(g, "Night light", ConfigKey("night_light.enabled"))
    W.scale_row(g, "Strength", ConfigKey("night_light.temperature"), 2500, 6000, 100,
                subtitle="Lower is warmer", fmt=lambda v: f"{int(v)} K")
    sched = W.combo_row(g, "Schedule", ConfigKey("night_light.schedule"),
                        [("manual", "Always on while enabled"), ("hours", "Set hours"),
                         ("sunset", "Sunset to sunrise")])
    fr = W.entry_row(g, "Turn on (HH:MM)", ConfigKey("night_light.from"))
    to = W.entry_row(g, "Turn off (HH:MM)", ConfigKey("night_light.to"))
    lat = W.entry_row(g, "Latitude", _FloatKey("night_light.latitude"))
    lon = W.entry_row(g, "Longitude", _FloatKey("night_light.longitude"))

    def vis(*_):
        mode = Config.get()["night_light.schedule"]
        for r in (fr, to):
            r.set_visible(mode == "hours")
        for r in (lat, lon):
            r.set_visible(mode == "sunset")
    sched.connect("notify::selected", vis)
    vis()
    return g


class _FloatKey(ConfigKey):
    def get(self):
        return str(super().get())

    def set(self, value):
        try:
            super().set(float(value))
        except ValueError:
            pass


# ---- sound -------------------------------------------------------------------------

def sound():
    from wfde.services.audio import SINK, SOURCE, Audio
    audio = Audio.get()
    p = W.page()
    out_g = W.group(p, "Output")
    in_g = W.group(p, "Input")
    mix_g = W.group(p, "Volume mixer", "Apps playing sound right now")
    state = {"rows": []}

    def device_rows(g, mclass, title, icon):
        combo = W.row(Adw.ComboRow, title)
        combo.add_prefix(Gtk.Image(icon_name=icon))
        g.add(combo)
        vol = W.row(Adw.ActionRow, "Volume")
        sc = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
        sc.set_size_request(280, -1)
        sc.set_valign(Gtk.Align.CENTER)
        sc.set_draw_value(True)
        sc.set_value_pos(Gtk.PositionType.LEFT)
        mute = Gtk.ToggleButton(icon_name="audio-volume-muted-symbolic", valign=Gtk.Align.CENTER,
                                tooltip_text="Mute")
        mute.add_css_class("flat")
        vol.add_suffix(mute)
        vol.add_suffix(sc)
        g.add(vol)
        busy = [False]
        devs = []

        def refresh():
            busy[0] = True
            devs[:] = audio.devices(mclass)
            combo.set_model(Gtk.StringList.new([d.description for d in devs]))
            did = audio.default_id(mclass)
            for i, d in enumerate(devs):
                if d.id == did:
                    combo.set_selected(i)
            n = audio.default(mclass)
            vol.set_sensitive(n is not None)
            if n:
                sc.set_value(round(n.volume * 100))
                mute.set_active(n.mute)
            busy[0] = False

        combo.connect("notify::selected", lambda *_: busy[0] or (
            0 <= combo.get_selected() < len(devs) and audio.set_default(devs[combo.get_selected()])))
        sc.connect("value-changed", lambda *_: busy[0] or audio.set_volume(audio.default_id(mclass),
                                                                           sc.get_value() / 100))
        mute.connect("toggled", lambda *_: busy[0] or audio.set_mute(audio.default_id(mclass), mute.get_active()))
        return refresh

    r_out = device_rows(out_g, SINK, "Choose where to play sound", "audio-speakers-symbolic")
    r_in = device_rows(in_g, SOURCE, "Choose a device for speaking or recording", "audio-input-microphone-symbolic")
    mix_rows = []

    def refresh_mixer():
        for r in mix_rows:
            mix_g.remove(r)
        mix_rows.clear()
        streams = audio.streams()
        mix_g.set_visible(bool(streams))
        for s in streams:
            r = W.row(Adw.ActionRow, s.app_name or "App")
            from wfde.common.apps import Apps, icon_for
            r.add_prefix(Gtk.Image(gicon=icon_for(Apps.get().for_app_id(s.icon or s.app_name or ""),
                                                  s.icon or "audio-x-generic"), pixel_size=24))
            sc = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
            sc.set_size_request(280, -1)
            sc.set_valign(Gtk.Align.CENTER)
            sc.set_value(round(s.volume * 100))
            sc.connect("value-changed", lambda w, s=s: audio.set_volume(s.id, w.get_value() / 100))
            r.add_suffix(sc)
            mix_g.add(r)
            mix_rows.append(r)

    last = [None]

    def on_change(*_):
        key = (tuple(sorted(audio.nodes)), audio.default_id(SINK), audio.default_id(SOURCE))
        r_out()
        r_in()
        if key != last[0]:
            last[0] = key
            refresh_mixer()
    h = audio.connect("changed", on_change)
    p.connect("destroy", lambda *_: audio.disconnect(h))
    on_change()
    if not audio.ready:
        out_g.set_description("Connecting to PipeWire…")
    return p


# ---- notifications --------------------------------------------------------------------

def notifications():
    p = W.page()
    g = W.group(p)
    W.switch_row(g, "Notifications", ConfigKey("notifications.enabled"),
                 subtitle="Get notifications from apps and other senders")
    W.switch_row(g, "Do not disturb", ConfigKey("notifications.dnd"),
                 subtitle="Notifications go straight to the notification center")
    W.combo_row(g, "Show banners for", ConfigKey("notifications.banner_seconds"),
                [(4, "4 seconds"), (6, "6 seconds"), (10, "10 seconds"), (20, "20 seconds")])
    g2 = W.group(p, "Muted apps", "Banners from these apps are not shown")
    cfg = Config.get()
    rows = []

    def refresh():
        for r in rows:
            g2.remove(r)
        rows.clear()
        for app in cfg["notifications.muted_apps"]:
            r = W.row(Adw.ActionRow, app)
            b = Gtk.Button(icon_name="list-remove-symbolic", valign=Gtk.Align.CENTER)
            b.add_css_class("flat")
            b.connect("clicked", lambda *_, a=app: cfg.set("notifications.muted_apps",
                                                           [x for x in cfg["notifications.muted_apps"] if x != a]))
            r.add_suffix(b)
            g2.add(r)
            rows.append(r)
        add = W.row(Adw.EntryRow, "Mute an app (name as shown on its notifications)", show_apply_button=True)
        add.connect("apply", lambda r: r.get_text() and cfg.set(
            "notifications.muted_apps", cfg["notifications.muted_apps"] + [r.get_text()]))
        g2.add(add)
        rows.append(add)
    cfg.connect("changed", lambda c, k: k == "notifications.muted_apps" and refresh())
    refresh()
    return p


# ---- power ------------------------------------------------------------------------------

class _DpmsKey(W.Binding):
    """Screen off is Wayfire's idle plugin; keep shell.json in sync for display."""

    def get(self):
        v = IniKey("idle/dpms_timeout", int, -1).get()
        return 0 if v is None or v < 0 else v

    def set(self, value):
        IniKey("idle/dpms_timeout", int).set(value if value > 0 else -1)
        IniKey("idle/screensaver_timeout", int).set(-1)
        Config.get().set("power.screen_off_after", value)


def power():
    from wfde.services.power import Power
    pw = Power.get()
    p = W.page()
    if pw.has_battery:
        g = W.group(p, "Battery")
        row = W.row(Adw.ActionRow, f"{round(pw.percentage)}%", subtitle=pw.time_text or
                            ("Fully charged" if pw.state == 4 else ("Charging" if pw.charging else "On battery")))
        row.add_prefix(Gtk.Image(icon_name=pw.icon, pixel_size=32))
        lvl = Gtk.LevelBar(min_value=0, max_value=100, value=pw.percentage, valign=Gtk.Align.CENTER)
        lvl.set_size_request(200, -1)
        row.add_suffix(lvl)
        g.add(row)
    if pw.profile is not None:
        g = W.group(p, "Power mode", "Optimize your device based on power use and performance")

        class ProfileKey(W.Binding):
            def get(self):
                return pw.profile

            def set(self, v):
                pw.set_profile(v)
        labels = {"power-saver": "Best power efficiency", "balanced": "Balanced",
                  "performance": "Best performance"}
        W.combo_row(g, "Power mode", ProfileKey(), [(x, labels.get(x, x)) for x in pw.available_profiles])

    g = W.group(p, "Screen and sleep")
    W.combo_row(g, "Turn off my screen after",
                ConfigKey("power.screen_off_after") if is_labwc() else _DpmsKey(), W.TIMEOUTS)
    W.combo_row(g, "Lock after", ConfigKey("power.lock_after"), W.TIMEOUTS)
    W.combo_row(g, "Put my device to sleep after" + (" (plugged in)" if pw.has_battery else ""),
                ConfigKey("power.suspend_after"), W.TIMEOUTS)
    if pw.has_battery:
        W.combo_row(g, "Put my device to sleep after (on battery)", ConfigKey("power.suspend_after_battery"),
                    W.TIMEOUTS)
    W.switch_row(g, "Lock the screen when the device goes to sleep", ConfigKey("power.lock_on_suspend"))
    g2 = W.group(p, "Lid and power button",
                 "These are handled by systemd-logind (HandleLidSwitch / HandlePowerKey in /etc/systemd/logind.conf).")
    return p


# ---- multitasking -------------------------------------------------------------------------

def _overview_controls(p):
    g = W.group(p, "Task view", "Show windows side by side with Super+Tab or a touchpad swipe")
    if is_labwc():
        W.switch_row(g, "Enable Task view", IniKey("overview/enabled", bool, True))
    W.switch_row(g, "Include minimized windows", IniKey("overview/include_minimized", bool, True))
    W.switch_row(g, "Middle-click a window to close it", IniKey("overview/middle_click_close", bool, True))
    W.spin_row(g, "Fingers for touchpad swipes", IniKey("overview/fingers", int, 3), 2, 5, 1)
    W.switch_row(g, "Swipe down to open Task view", IniKey("overview/invert", bool, False),
                 subtitle="By default, swipe up to open and down to close")
    W.switch_row(g, "Swipe horizontally to switch desktops", IniKey("overview/workspace_swipe", bool, True))

    return g


def multitasking():
    p = W.page()
    if is_labwc():
        switcher = W.group(p, "Alt+Tab", "Labwc's native window switcher and previews.")
        W.combo_row(switcher, "Show windows as", IniKey("labwc/switcher_style", str, "classic"),
                    [("thumbnail", "Compact preview grid"), ("classic", "Icon and title list")])
        W.combo_row(switcher, "Windows from", IniKey("labwc/switcher_workspace", str, "current"),
                    [("current", "This desktop"), ("all", "All desktops")],
                    subtitle="Minimized windows are included")
        W.combo_row(switcher, "Displays", IniKey("labwc/switcher_output", str, "all"),
                    [("all", "All displays"), ("focused", "Only the display I'm using")],
                    subtitle="The display of the window in focus. Alt+` switches between windows "
                             "of the app in focus with the same choices.")
        W.group(p, "Labwc window management",
                "Wayfire snapping/plugin controls are unavailable. "
                "Native Super+arrow snapping and Super+Ctrl+arrow desktop bindings remain active. "
                "Configure native behavior in the labwc rc.xml profile.")
        controls = W.group(p, "Task view")
        unavailable = W.group(p, "Task view unavailable",
                              "The running compositor has not advertised WFDE overview support.")
        p._overview_controls = controls
        p._overview_unavailable = unavailable
        from wfde.common.overview import observe
        def update(page, supported, enabled):
            page.remove(page._overview_controls)
            page._overview_controls = _overview_controls(page) if supported else W.group(page, "Task view")
            page._overview_controls.set_visible(supported)
            page._overview_unavailable.set_visible(not supported)
            page._overview_controls.set_description(
                "Super+W / Super+Tab or touchpad swipe" if enabled else
                "Enable Task view to use overview shortcuts and gestures.")
        observe(p, update)
        return p
    g = W.group(p, "Snap windows")
    W.switch_row(g, "Snap windows", IniKey("snapping/enable_snap", bool, True),
                 subtitle="Drag a window to a screen edge or corner to snap it")
    g = W.group(p, "Desktops")

    class Grid(W.Binding):
        def get(self):
            return IniKey("core/vwidth", int, 3).get()

        def set(self, v):
            from wfde.common.ini import set_options
            set_options({"core/vwidth": int(v), "core/vheight": 1})
    W.spin_row(g, "Number of desktops", Grid(), 1, 9, 1)
    W.switch_row(g, "On the taskbar, show only windows of the current desktop",
                 ConfigKey("taskbar.current_workspace_only"))
    g = W.group(p, "Alt+Tab")
    W.combo_row(g, "Show windows as", IniKey("alttab/style", str, "thumbnails"),
                [("thumbnails", "Live thumbnails"), ("icons", "App icons")])
    W.switch_row(g, "Alt+Tab shows windows of all desktops", IniKey("alttab/all_workspaces", bool, False))
    W.switch_row(g, "Alt+Tab includes minimized windows", IniKey("alttab/include_minimized", bool, True))
    W.spin_row(g, "Delay before showing Alt+Tab (ms)", IniKey("alttab/delay", int, 100), 0, 1000, 10,
               subtitle="Quick Alt+Tab switches windows without showing the panel")

    _overview_controls(p)

    return p


# ---- about ------------------------------------------------------------------------------------

def _os_release():
    d = {}
    for path in ("/etc/os-release", "/usr/lib/os-release"):
        try:
            with open(path) as f:
                for line in f:
                    k, _, v = line.strip().partition("=")
                    d[k] = v.strip('"')
            break
        except OSError:
            continue
    return d


def _cpu():
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.startswith("model name"):
                    return re.sub(r"\s+", " ", line.split(":", 1)[1].strip()) + f" ({os.cpu_count()} threads)"
    except OSError:
        pass
    return platform.processor() or "Unknown"


def _ram():
    try:
        with open("/proc/meminfo") as f:
            kb = int(f.readline().split()[1])
        return f"{kb / 1024 / 1024:.1f} GB"
    except (OSError, ValueError, IndexError):
        return "Unknown"


def _gpus():
    names = []
    try:
        import subprocess
        out = subprocess.run(["lspci"], capture_output=True, text=True, timeout=3).stdout
        for line in out.splitlines():
            if re.search(r"VGA compatible|3D controller|Display controller", line):
                names.append(re.sub(r"^.*?: ", "", line).replace(" (rev ", " (").strip())
    except (OSError, Exception):
        pass
    return names


def _wayfire_version():
    if is_labwc():
        return "labwc"
    try:
        import subprocess
        out = subprocess.run(["wayfire", "--version"], capture_output=True, text=True, timeout=3).stdout
        return "Wayfire " + out.split()[0].split("-")[0] if out.strip() else "Wayfire"
    except OSError:
        return "?"


def about():
    p = W.page()
    g = W.group(p, "Device specifications")
    host = socket.gethostname()
    name_row = W.row(Adw.EntryRow, "Device name", show_apply_button=True, text=host)

    def rename(r):
        new = r.get_text().strip()
        if not new or new == host:
            return
        bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        static = re.sub(r"[^A-Za-z0-9-]", "-", new)[:63]
        for method, val in (("SetPrettyHostname", new), ("SetStaticHostname", static)):
            bus.call("org.freedesktop.hostname1", "/org/freedesktop/hostname1", "org.freedesktop.hostname1",
                     method, GLib.Variant("(sb)", (val, True)), None,
                     Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, -1, None, None)
        W.toast(p, "Device renamed. Some apps notice after you sign in again.")
    name_row.connect("apply", rename)
    g.add(name_row)
    W.info_row(g, "Processor", _cpu())
    W.info_row(g, "Installed RAM", _ram())
    for i, gpu in enumerate(_gpus()):
        W.info_row(g, "Graphics" if i == 0 else f"Graphics {i + 1}", gpu)
    W.info_row(g, "System type", f"{platform.machine()}")
    osr = _os_release()
    g2 = W.group(p, "Software specifications")
    W.info_row(g2, "Operating system", osr.get("PRETTY_NAME", "Linux"))
    W.info_row(g2, "Kernel", platform.release())
    W.info_row(g2, "Desktop", f"wfde {VERSION}")
    W.info_row(g2, "Compositor", _wayfire_version())
    W.info_row(g2, "Session", os.environ.get("XDG_SESSION_TYPE", "wayland"))
    copy = Gtk.Button(label="Copy", valign=Gtk.Align.CENTER)

    def do_copy(*_):
        txt = "\n".join([f"Device name: {host}", f"Processor: {_cpu()}", f"RAM: {_ram()}",
                         *[f"Graphics: {x}" for x in _gpus()], f"OS: {osr.get('PRETTY_NAME', 'Linux')}",
                         f"Kernel: {platform.release()}", f"Desktop: wfde {VERSION}"])
        p.get_clipboard().set(txt)
        W.toast(p, "Copied")
    copy.connect("clicked", do_copy)
    g.set_header_suffix(copy)
    return p
