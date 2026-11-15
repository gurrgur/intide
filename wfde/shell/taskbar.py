"""The taskbar: one per monitor."""

import os

from gi.repository import Gdk, Gio, GLib, Gtk

from wfde.common.config import Config
from wfde.common.ipc import Wayfire
from wfde.services.audio import SINK, Audio, volume_icon
from wfde.services.network import Network
from wfde.services.power import Power
from wfde.shell.clock import Clock
from wfde.shell.surface import TASKBAR_HEIGHT, Edge, FlyoutManager, KB, Layer, layer_window
from wfde.shell.tasks import TaskButton, TaskList
from wfde.shell.tray import Tray


def _os_release():
    out = {}
    for path in ("/etc/os-release", "/usr/lib/os-release"):
        try:
            with open(path) as f:
                for line in f:
                    k, _, v = line.strip().partition("=")
                    out[k] = v.strip('"')
            return out
        except OSError:
            continue
    return out


def start_logo(choice, dark_shell):
    """("icon", name) or ("paintable", texture) for the Start button.

    "distro": the distribution's logo (os-release LOGO=, e.g. archlinux-logo),
    preferring a symbolic version (tinted with the accent color), then a
    themed icon, then a file in /usr/share/pixmaps. "wfde" (the default), or
    a distribution without a logo, gets the full-color wfde mark for the
    taskbar background (independent of the application color scheme)."""
    if choice == "distro":
        osr = _os_release()
        names = [n for n in (osr.get("LOGO"), f"start-here-{osr.get('ID', '')}", "distributor-logo") if n]
        theme = Gtk.IconTheme.get_for_display(Gdk.Display.get_default())
        for n in names:
            if theme.has_icon(f"{n}-symbolic"):
                return "icon", f"{n}-symbolic"
        for n in names:
            if theme.has_icon(n):
                return "icon", n
        for n in names:
            for ext in ("svg", "png"):
                path = f"/usr/share/pixmaps/{n}.{ext}"
                if os.path.isfile(path):
                    try:
                        return "paintable", Gdk.Texture.new_from_filename(path)
                    except GLib.Error:
                        pass
    return "icon", "wfde-logo-dark" if dark_shell else "wfde-logo-light"


class StatusButton(Gtk.Button):
    """Network / volume / battery icons, opens quick settings (Windows 11)."""

    def __init__(self, on_click):
        super().__init__()
        self.add_css_class("taskbar-button")
        self.add_css_class("status-button")
        # Same 30px icon pitch as the tray icons beside it (see .tray-icon in shell.css).
        box = Gtk.Box(spacing=14)
        self.net_icon = Gtk.Image(pixel_size=16)
        self.vol_icon = Gtk.Image(pixel_size=16)
        self.bat_icon = Gtk.Image(pixel_size=16)
        for i in (self.net_icon, self.vol_icon, self.bat_icon):
            box.append(i)
        self.set_child(box)
        self.connect("clicked", lambda *_: on_click(self))
        self.net = Network.get()
        self.audio = Audio.get()
        self.power = Power.get()
        self.net.connect("changed", lambda *_: self.update())
        self.audio.connect("changed", lambda *_: self.update())
        self.power.connect("changed", lambda *_: self.update())
        scroll = Gtk.EventControllerScroll(flags=Gtk.EventControllerScrollFlags.VERTICAL)
        scroll.connect("scroll", self._on_scroll)
        self.vol_icon.add_controller(scroll)
        self.set_has_tooltip(True)
        self.connect("query-tooltip", self._tooltip)
        self.update()

    def _on_scroll(self, ctl, dx, dy):
        self.audio.step_default(-dy * 0.02)
        return True

    def update(self):
        icon, title, sub = self.net.status()
        self.net_icon.set_from_icon_name(icon)
        self.net_icon.set_visible(self.net.available)
        self.vol_icon.set_from_icon_name(volume_icon(self.audio.default(SINK)))
        self.vol_icon.set_visible(self.audio.ready)
        self.bat_icon.set_visible(self.power.has_battery)
        if self.power.has_battery:
            self.bat_icon.set_from_icon_name(self.power.icon)

    def _tooltip(self, w, x, y, kb, tip):
        icon, title, sub = self.net.status()
        lines = [f"{title}\n{sub}".strip()]
        n = self.audio.default(SINK)
        if n:
            lines.append(f"{n.description}: {'muted' if n.mute else f'{round(n.volume * 100)}%'}")
        if self.power.has_battery:
            t = f"Battery: {round(self.power.percentage)}%"
            if self.power.time_text:
                t += f" ({self.power.time_text})"
            lines.append(t)
        tip.set_text("\n".join(lines))
        return True


class Taskbar(Gtk.Window):
    def __init__(self, shell, monitor):
        super().__init__(application=shell.app)
        self.shell = shell
        self.monitor = monitor
        self.connector = monitor.get_connector()
        self.cfg = Config.get()
        layer_window(self, layer=Layer.Layer.TOP, anchors=(Edge.BOTTOM, Edge.LEFT, Edge.RIGHT),
                     monitor=monitor, namespace="wfde-taskbar", keyboard=KB.NONE, exclusive="auto")
        self.set_default_size(-1, TASKBAR_HEIGHT)
        self.add_css_class("taskbar-window")

        bar = Gtk.CenterBox()
        bar.add_css_class("taskbar")
        bar.set_size_request(-1, TASKBAR_HEIGHT)
        self.bar = bar

        # left / center: start, task view, task list
        self.start_group = Gtk.Box(spacing=0)
        self.start_btn = Gtk.Button()
        self.start_btn.add_css_class("taskbar-button")
        self.start_btn.add_css_class("start-button")
        self.start_icon = Gtk.Image(pixel_size=22)
        self.start_btn.set_child(self.start_icon)
        self.start_btn.set_tooltip_text("Apps")
        self._update_start_icon()
        self.start_btn.connect("clicked", lambda *_: shell.toggle_start(self))
        rc = Gtk.GestureClick(button=3)
        rc.connect("released", lambda *_: shell.toggle_power_menu(self))
        self.start_btn.add_controller(rc)
        self.start_group.append(self.start_btn)

        self.taskview = Gtk.Button()
        self.taskview.add_css_class("taskbar-button")
        self.taskview.set_child(Gtk.Image(icon_name="wfde-taskview-symbolic", pixel_size=20))
        self.taskview.set_tooltip_text("Overview")
        self.taskview.connect("clicked", self._toggle_overview)
        self.start_group.append(self.taskview)

        self.tasklist = TaskList(self)
        self.left = Gtk.Box(spacing=0)
        self.left.append(self.start_group)
        self.left.append(self.tasklist)

        # right: tray, status, clock, show desktop
        right = Gtk.Box(spacing=0)
        right.add_css_class("taskbar-right")
        self.tray = Tray(self)
        right.append(self.tray)
        self.status = StatusButton(lambda b: shell.toggle_quick_settings(self))
        right.append(self.status)
        self.clock = Clock(lambda b: shell.toggle_calendar(self))
        right.append(self.clock)
        self.show_desktop = Gtk.Button()
        self.show_desktop.add_css_class("show-desktop")
        self.show_desktop.set_tooltip_text("Show desktop")
        self.show_desktop.connect("clicked", lambda *_: Wayfire.get().try_call(
            "wfde/show-desktop", {"output-id": self._output_id()} if self._output_id() is not None else {}))
        right.append(self.show_desktop)
        bar.set_end_widget(right)
        self.set_child(bar)

        # The flyout surface excludes the taskbar; observe presses before buttons consume them.
        click = Gtk.GestureClick(button=0, propagation_phase=Gtk.PropagationPhase.CAPTURE)
        click.connect("pressed", self._on_bar_press)
        bar.add_controller(click)

        # Right click on empty taskbar space: taskbar settings menu.
        rc2 = Gtk.GestureClick(button=3)
        rc2.connect("pressed", self._on_bar_right_click)
        bar.add_controller(rc2)

        self.cfg.connect("changed", self._on_config)
        self._apply_config()
        from wfde.common.ini import is_labwc
        if is_labwc():
            from wfde.common.overview import observe
            observe(self, lambda bar, *_: bar._apply_config(), initialize=True)
        self.present()

    def _toggle_overview(self, *_):
        ipc = Wayfire.get()
        if not ipc.supports("taskview"):
            return
        from wfde.shell.previews import PreviewManager
        FlyoutManager.close_current()
        if PreviewManager._instance:
            PreviewManager._instance.cancel()
        # The helper has a different Wayland connection: order release of GTK
        # keyboard/pointer grabs before sending the compositor action.
        self.get_display().sync()
        from wfde.common.ipc import Labwc
        if isinstance(ipc, Labwc):
            data = {"output-name": self.connector} if self.connector else {}
            ipc.try_call("wfde/overview-toggle", data)
        else:
            ipc.try_call("wfde/trigger", {"name": "taskview"})

    def _output_id(self):
        o = self.shell.tracker.output_info(self.connector)
        return o.get("id") if o else None

    def _on_config(self, cfg, key):
        if key.startswith("taskbar"):
            self._apply_config()
        if key in ("appearance.start_logo", "appearance.dark_shell"):
            self._update_start_icon()

    def _update_start_icon(self):
        kind, value = start_logo(self.cfg["appearance.start_logo"], self.cfg["appearance.dark_shell"])
        # The wfde mark is wide and flat, so it gets more room than a square distribution logo.
        self.start_icon.set_pixel_size(24 if value in ("wfde-logo-dark", "wfde-logo-light") else 22)
        if kind == "icon":
            self.start_icon.set_from_icon_name(value)
        else:
            self.start_icon.set_from_paintable(value)

    def _apply_config(self):
        t = self.cfg["taskbar"]
        ipc = Wayfire.get()
        self.taskview.set_visible(t["task_view"] and ipc.supports("taskview"))
        self.show_desktop.set_visible(t["show_desktop"] and ipc.supports("show-desktop"))
        # Windows 10: everything on the left. Windows 11: icons centered.
        if self.left.get_parent() is not None:
            if self.bar.get_start_widget() is self.left:
                self.bar.set_start_widget(None)
            else:
                self.bar.set_center_widget(None)
        if t["alignment"] == "center":
            self.bar.set_center_widget(self.left)
        else:
            self.bar.set_start_widget(self.left)

    def _on_bar_press(self, gesture, n, x, y):
        from wfde.shell.previews import PreviewManager
        button = gesture.get_current_button()
        running_click = False
        triggers = {self.start_btn: self.shell.start,
                    self.status: self.shell.quick, self.clock: self.shell.calendar} if button == 1 else {}
        if button == 3:
            triggers[self.start_btn] = self.shell.power_menu
        target = None
        w = self.bar.pick(x, y, Gtk.PickFlags.DEFAULT)
        while w is not None and w is not self.bar:
            if isinstance(w, Gtk.Popover):
                return
            if w in triggers:
                target = triggers[w]
            if isinstance(w, TaskButton):
                running_click = (button == 1 and bool(w.group.windows)
                                 and not gesture.get_current_event_state() & Gdk.ModifierType.SHIFT_MASK)
            w = w.get_parent()
        if PreviewManager._instance and not running_click:
            PreviewManager._instance.cancel()
        # Own-trigger toggles run on release; closing here would reopen them.
        if FlyoutManager.current is not target:
            FlyoutManager.close_current()

    def _on_bar_right_click(self, gesture, n, x, y):
        picked = self.bar.pick(x, y, Gtk.PickFlags.DEFAULT)
        # Only on empty space, not on buttons.
        w = picked
        while w is not None and w is not self.bar:
            if isinstance(w, (Gtk.Button, Gtk.MenuButton)) or w.has_css_class("task"):
                return
            w = w.get_parent()
        self.shell.taskbar_menu(self, x, y)
