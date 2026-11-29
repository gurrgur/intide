"""Quick settings flyout (Windows 11 style): toggles, sliders, sub-pages."""

from gi.repository import Gdk, Gio, GLib, Gtk, Pango

from wfde.common import theme
from wfde.common.apps import Apps, icon_for, spawn
from wfde.common.config import Config
from wfde.services.audio import SINK, SOURCE, Audio, volume_icon
from wfde.services.bluetooth import Bluetooth
from wfde.services.brightness import Brightness
from wfde.services.media import Media
from wfde.services.network import Network, signal_icon
from wfde.services.nightlight import NightLight
from wfde.services.power import Power
from wfde.shell.notifications import NotificationServer
from wfde.shell.surface import Flyout, clear

PROFILE_LABELS = {"power-saver": "Power saver", "balanced": "Balanced", "performance": "Performance"}
PROFILE_ICONS = {"power-saver": "power-profile-power-saver-symbolic", "balanced": "power-profile-balanced-symbolic",
                 "performance": "power-profile-performance-symbolic"}


def open_settings(page=None):
    args = ["wfde-settings"] + ([page] if page else [])
    spawn(args, "wfde-settings")


class Tile(Gtk.Box):
    """Toggle tile; with @on_more a chevron half opens a sub-page."""

    def __init__(self, icon, label, on_toggle, on_more=None):
        super().__init__()
        self.add_css_class("qs-tile")
        self.add_css_class("linked")
        self.toggle = Gtk.Button(hexpand=True)
        self.toggle.add_css_class("qs-toggle")
        inner = Gtk.Box(halign=Gtk.Align.CENTER, valign=Gtk.Align.CENTER)
        self.image = Gtk.Image(icon_name=icon, pixel_size=16)
        inner.append(self.image)
        self.toggle.set_child(inner)
        self.toggle.connect("clicked", lambda *_: on_toggle())
        self.append(self.toggle)
        if on_more:
            self.more = Gtk.Button(icon_name="pan-end-symbolic")
            self.more.add_css_class("qs-more")
            self.more.connect("clicked", lambda *_: on_more())
            self.append(self.more)
            self.add_css_class("split")
        self.caption = Gtk.Label(label=label, ellipsize=Pango.EllipsizeMode.END, max_width_chars=12)
        self.caption.add_css_class("qs-caption")
        self.label_text = label

    def set_state(self, on, icon=None, label=None, sensitive=True):
        (self.add_css_class if on else self.remove_css_class)("on")
        if icon:
            self.image.set_from_icon_name(icon)
        if label is not None:
            self.caption.set_text(label)
        self.set_sensitive(sensitive)


def tile_cell(tile):
    box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
    box.add_css_class("qs-cell")
    box.append(tile)
    box.append(tile.caption)
    return box


class SliderRow(Gtk.Box):
    def __init__(self, icon, on_change, on_icon=None, on_more=None):
        super().__init__(spacing=8)
        self.add_css_class("qs-slider")
        self.icon = Gtk.Button(icon_name=icon)
        self.icon.add_css_class("flat")
        if on_icon:
            self.icon.connect("clicked", lambda *_: on_icon())
        else:
            self.icon.set_can_target(False)
        self.scale = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
        self.scale.set_hexpand(True)
        self.scale.set_draw_value(False)
        self._block = False
        self.scale.connect("value-changed", lambda s: self._block or on_change(s.get_value() / 100))
        self.append(self.icon)
        self.append(self.scale)
        if on_more:
            more = Gtk.Button(icon_name="pan-end-symbolic")
            more.add_css_class("flat")
            more.connect("clicked", lambda *_: on_more())
            self.append(more)

    def set_value(self, v, icon=None):
        if self.scale.has_css_class("dragging"):
            return
        self._block = True
        self.scale.set_value(round(v * 100))
        self._block = False
        if icon:
            self.icon.set_icon_name(icon)


class SubPage(Gtk.Box):
    def __init__(self, qs, title, switch_cb=None, footer=None):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.add_css_class("qs-subpage")
        head = Gtk.Box(spacing=8)
        back = Gtk.Button(icon_name="go-previous-symbolic")
        back.add_css_class("flat")
        back.connect("clicked", lambda *_: qs.show_main())
        head.append(back)
        t = Gtk.Label(label=title, xalign=0, hexpand=True)
        t.add_css_class("heading")
        head.append(t)
        self.switch = None
        if switch_cb:
            self.switch = Gtk.Switch(valign=Gtk.Align.CENTER)
            self.switch.connect("state-set", lambda s, on: (switch_cb(on), False)[1])
            head.append(self.switch)
        self.append(head)
        self.scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, propagate_natural_height=True,
                                         max_content_height=360, min_content_height=120)
        self.list = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        self.scroll.set_child(self.list)
        self.append(self.scroll)
        if footer:
            f = Gtk.Button(label=footer[0], halign=Gtk.Align.START)
            f.add_css_class("flat")
            f.add_css_class("link")
            f.connect("clicked", lambda *_: (qs.close(), footer[1]()))
            self.append(f)

    def set_switch(self, on):
        if self.switch is not None and self.switch.get_active() != on:
            self.switch.set_active(on)


class QuickSettings(Flyout):
    def __init__(self, app, caffeine):
        super().__init__("wfde-quick-settings", side="right", css_class="quick-settings")
        self.set_application(app)
        self.caffeine = caffeine
        self.audio = Audio.get()
        self.net = Network.get()
        self.bt = Bluetooth.get()
        self.power = Power.get()
        self.bright = Brightness.get()
        self.night = NightLight.get()
        self.notif = NotificationServer.get()
        self.media = Media.get()
        self.cfg = Config.get()
        self.expanded_ssid = None

        self.stack = Gtk.Stack(transition_type=Gtk.StackTransitionType.SLIDE_LEFT_RIGHT,
                               transition_duration=180, vhomogeneous=False, interpolate_size=True)
        self.set_body(self.stack)
        self.stack.add_named(self._build_main(), "main")
        self.wifi_page = SubPage(self, "Wi-Fi", self.net.set_wifi_enabled,
                                 ("More Wi-Fi settings", lambda: open_settings("wifi")))
        self.stack.add_named(self.wifi_page, "wifi")
        self.bt_page = SubPage(self, "Bluetooth", self.bt.set_powered,
                               ("More Bluetooth settings", lambda: open_settings("bluetooth")))
        self.stack.add_named(self.bt_page, "bluetooth")
        self.audio_page = SubPage(self, "Sound output", None,
                                  ("More volume settings", lambda: open_settings("sound")))
        self.stack.add_named(self.audio_page, "audio")

        for svc, cb in ((self.audio, self.update_audio), (self.net, self.update_network),
                        (self.bt, self.update_bluetooth), (self.power, self.update_power),
                        (self.bright, self.update_brightness), (self.night, self.update_toggles),
                        (self.notif, self.update_toggles), (self.media, self.update_media),
                        (self.caffeine, self.update_caffeine)):
            svc.connect("changed", lambda *_, cb=cb: self.is_open and cb())
        self.net.connect("access-points-changed", lambda *_: self.is_open and self._fill_wifi())
        self._iface = Gio.Settings.new(theme.IFACE)   # keep a reference, or the signal is lost
        self._iface.connect("changed::color-scheme", lambda *_: self.update_toggles())

    # ---- layout ------------------------------------------------------------

    def _build_main(self):
        main = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        self.media_card = self._build_media()
        main.append(self.media_card)
        body = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=16)
        body.add_css_class("qs-body")
        grid = Gtk.Grid(column_spacing=12, row_spacing=14, column_homogeneous=True)
        self.t_wifi = Tile("network-wireless-symbolic", "Wi-Fi",
                           lambda: self.net.set_wifi_enabled(not self.net.wifi_enabled), lambda: self.show_page("wifi"))
        self.t_bt = Tile("bluetooth-active-symbolic", "Bluetooth",
                         lambda: self.bt.set_powered(not self.bt.powered), lambda: self.show_page("bluetooth"))
        self.t_air = Tile("airplane-mode-symbolic", "Airplane mode",
                          lambda: self._set_airplane(not self.net.airplane))
        self.t_profile = Tile("power-profile-balanced-symbolic", "Balanced", self._cycle_profile)
        self.t_night = Tile("night-light-symbolic", "Night light",
                            lambda: self.night.set_enabled(not self.night.enabled))
        self.t_dark = Tile("wfde-dark-mode-symbolic", "Dark mode", lambda: theme.set_dark(not theme.is_dark()))
        self.t_dnd = Tile("notifications-disabled-symbolic", "Do not disturb",
                          lambda: self.notif.set_dnd(not self.notif.dnd))
        self.t_caffeine = Tile("display-brightness-symbolic", "Caffeine",
                               lambda: self.caffeine.set_enabled(not self.caffeine.enabled))
        self.t_caffeine.toggle.set_tooltip_text(
            "Prevent automatic screen-off, lock and sleep; manual lock, sleep and lid actions still work")
        self.tiles = [self.t_wifi, self.t_bt, self.t_air, self.t_profile, self.t_night, self.t_dark,
                      self.t_dnd, self.t_caffeine]
        # Keep the shell boxes: an unparented GTK widget only lives as long as
        # its Python wrapper, and reflowing re-parents them.
        self.tile_cells = [(t, tile_cell(t)) for t in self.tiles]
        self.tile_grid = grid
        self._laid_out = []
        body.append(grid)
        self._reflow_tiles()
        self.caffeine_error = Gtk.Label(xalign=0, wrap=True, max_width_chars=32)
        self.caffeine_error.add_css_class("error")
        body.append(self.caffeine_error)
        self.update_caffeine()

        self.s_bright = SliderRow("display-brightness-symbolic", self.bright.set)
        body.append(self.s_bright)
        self.s_volume = SliderRow("audio-volume-high-symbolic", self._set_volume,
                                  on_icon=lambda: self.audio.toggle_mute(), on_more=lambda: self.show_page("audio"))
        body.append(self.s_volume)
        main.append(body)

        footer = Gtk.Box(spacing=4)
        footer.add_css_class("qs-footer")
        self.battery = Gtk.Box(spacing=6, hexpand=True)
        self.bat_icon = Gtk.Image(icon_name="battery-full-symbolic")
        self.bat_label = Gtk.Label(xalign=0)
        self.battery.append(self.bat_icon)
        self.battery.append(self.bat_label)
        bat_btn = Gtk.Button(child=self.battery, halign=Gtk.Align.START)
        bat_btn.add_css_class("flat")
        bat_btn.connect("clicked", lambda *_: (self.close(), open_settings("power")))
        footer.append(bat_btn)
        footer.append(Gtk.Box(hexpand=True))
        gear = Gtk.Button(icon_name="emblem-system-symbolic", tooltip_text="All settings")
        gear.add_css_class("flat")
        gear.connect("clicked", lambda *_: (self.close(), open_settings()))
        footer.append(gear)
        main.append(footer)
        return main

    def _build_media(self):
        card = Gtk.Box(spacing=12)
        card.add_css_class("qs-media")
        self.m_art = Gtk.Image(pixel_size=56)
        self.m_art.add_css_class("art")
        card.append(self.m_art)
        info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, hexpand=True, valign=Gtk.Align.CENTER)
        self.m_title = Gtk.Label(xalign=0, ellipsize=Pango.EllipsizeMode.END, max_width_chars=24)
        self.m_title.add_css_class("title")
        self.m_artist = Gtk.Label(xalign=0, ellipsize=Pango.EllipsizeMode.END, max_width_chars=24)
        self.m_artist.add_css_class("dim-label")
        info.append(self.m_title)
        info.append(self.m_artist)
        card.append(info)
        controls = Gtk.Box(spacing=2, valign=Gtk.Align.CENTER)
        for icon, cb in (("media-skip-backward-symbolic", self.media.previous),
                         (None, self.media.play_pause), ("media-skip-forward-symbolic", self.media.next)):
            b = Gtk.Button(icon_name=icon or "media-playback-start-symbolic")
            b.add_css_class("flat")
            b.add_css_class("circular")
            b.connect("clicked", lambda *_, cb=cb: cb())
            controls.append(b)
            if icon is None:
                self.m_play = b
        card.append(controls)
        return card

    # ---- open / pages ----------------------------------------------------------

    def on_open(self):
        self.stack.set_transition_type(Gtk.StackTransitionType.NONE)
        self.stack.set_visible_child_name("main")
        self.stack.set_transition_type(Gtk.StackTransitionType.SLIDE_LEFT_RIGHT)
        self.update_all()

    def on_close(self):
        self.bt.stop_discovery()

    def show_main(self):
        self.stack.set_transition_type(Gtk.StackTransitionType.SLIDE_RIGHT)
        self.stack.set_visible_child_name("main")
        self.bt.stop_discovery()

    def show_page(self, name):
        self.stack.set_transition_type(Gtk.StackTransitionType.SLIDE_LEFT)
        if name == "wifi":
            self.net.scan()
            self._fill_wifi()
        elif name == "bluetooth":
            self.bt.start_discovery()
            self._fill_bluetooth()
        elif name == "audio":
            self._fill_audio()
        self.stack.set_visible_child_name(name)

    def _reflow_tiles(self):
        """Lay out only the tiles that are available: a tile hidden for missing
        hardware or software must not leave an empty cell behind."""
        visible = [cell for _, cell in self.tile_cells if cell.get_visible()]
        if visible == self._laid_out:
            return
        self._laid_out = visible
        for _, cell in self.tile_cells:
            if cell.get_parent() is self.tile_grid:
                self.tile_grid.remove(cell)
        for i, cell in enumerate(visible):
            self.tile_grid.attach(cell, i % 3, i // 3, 1, 1)

    def update_all(self):
        self.update_network()
        self.update_bluetooth()
        self.update_toggles()
        self.update_caffeine()
        self.update_power()
        self.update_brightness()
        self.update_audio()
        self.update_media()

    # ---- state ---------------------------------------------------------------

    def update_network(self):
        icon, title, sub = self.net.status()
        has_wifi = bool(self.net.wifi_devices())
        on = self.net.wifi_enabled
        label = title if (on and self.net.active_ap()) else "Wi-Fi"
        self.t_wifi.set_visible(has_wifi)
        self.t_wifi.get_parent().set_visible(has_wifi)
        self.t_wifi.set_state(on, icon if on else "network-wireless-disabled-symbolic", label)
        self.t_air.set_state(self.net.airplane)
        self._reflow_tiles()
        self.wifi_page.set_switch(on)
        if self.stack.get_visible_child_name() == "wifi":
            self._fill_wifi()

    def update_bluetooth(self):
        avail = self.bt.available
        self.t_bt.get_parent().set_visible(avail)
        on = self.bt.powered
        connected = [d for d in self.bt.devices() if d.connected]
        label = connected[0].name if len(connected) == 1 else ("Bluetooth" if not connected else
                                                               f"{len(connected)} devices")
        self.t_bt.set_state(on, "bluetooth-active-symbolic" if on else "bluetooth-disabled-symbolic", label)
        self._reflow_tiles()
        self.bt_page.set_switch(on)
        if self.stack.get_visible_child_name() == "bluetooth":
            self._fill_bluetooth()

    def update_toggles(self):
        self.t_dark.set_state(theme.is_dark())
        self.t_night.get_parent().set_visible(self.night.available)
        self.t_night.set_state(self.night.enabled)
        self.t_dnd.set_state(self.notif.dnd)
        self._reflow_tiles()

    def update_caffeine(self):
        self.t_caffeine.set_state(self.caffeine.enabled)
        label = "Caffeine — On" if self.caffeine.enabled else "Caffeine — Off"
        self.t_caffeine.toggle.update_property([Gtk.AccessibleProperty.LABEL], [label])
        self.caffeine_error.set_text(self.caffeine.error or "")
        self.caffeine_error.set_visible(bool(self.caffeine.error))

    def update_power(self):
        p = self.power
        prof = p.profile
        self.t_profile.get_parent().set_visible(prof is not None)
        if prof:
            self.t_profile.set_state(prof != "balanced", PROFILE_ICONS.get(prof), PROFILE_LABELS.get(prof, prof))
        self._reflow_tiles()
        self.battery.get_parent().set_visible(p.has_battery)
        if p.has_battery:
            self.bat_icon.set_from_icon_name(p.icon)
            txt = f"{round(p.percentage)}%"
            if p.charging and p.state != 4:
                txt += " · charging"
            self.bat_label.set_text(txt)
            self.bat_label.set_tooltip_text(p.time_text or None)

    def update_brightness(self):
        self.s_bright.set_visible(self.bright.available)
        self.s_bright.set_value(self.bright.value)

    def update_audio(self):
        n = self.audio.default(SINK)
        self.s_volume.set_sensitive(n is not None)
        if n:
            self.s_volume.set_value(0 if n.mute else n.volume, volume_icon(n))
            self.s_volume.set_tooltip_text(n.description)
        if self.stack.get_visible_child_name() == "audio":
            self._fill_audio()

    def update_media(self):
        info = self.media.info()
        self.media_card.set_visible(bool(info and (info["title"] or info["artist"])))
        if not info:
            return
        self.m_title.set_text(info["title"] or info["app"])
        self.m_artist.set_text(info["artist"])
        self.m_play.set_icon_name("media-playback-pause-symbolic" if info["playing"] else
                                  "media-playback-start-symbolic")
        art = info["art"]
        if art.startswith("file://"):
            try:
                self.m_art.set_from_paintable(Gdk.Texture.new_from_file(Gio.File.new_for_uri(art)))
            except GLib.Error:
                self.m_art.set_from_icon_name("audio-x-generic-symbolic")
        else:
            app = Apps.get().for_app_id(info["app"])
            self.m_art.set_from_gicon(icon_for(app, info["app"]))

    # ---- actions -----------------------------------------------------------

    def _set_volume(self, v):
        n = self.audio.default(SINK)
        if n:
            self.audio.set_volume(n.id, v, mute=False)

    def _cycle_profile(self):
        avail = self.power.available_profiles
        cur = self.power.profile
        if not avail or cur not in avail:
            return
        self.power.set_profile(avail[(avail.index(cur) + 1) % len(avail)])

    def _set_airplane(self, on):
        self.net.set_airplane(on)
        if self.bt.available:
            self.bt.set_powered(not on)

    # ---- sub-pages -------------------------------------------------------------

    def _row(self, icon, title, subtitle=None, active=False, trailing=None, on_click=None):
        btn = Gtk.Button()
        btn.add_css_class("flat")
        btn.add_css_class("qs-row")
        if active:
            btn.add_css_class("active")
        box = Gtk.Box(spacing=12)
        box.append(Gtk.Image(icon_name=icon, pixel_size=16))
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, hexpand=True)
        t = Gtk.Label(label=title, xalign=0, ellipsize=Pango.EllipsizeMode.END)
        text.append(t)
        if subtitle:
            s = Gtk.Label(label=subtitle, xalign=0)
            s.add_css_class("caption")
            s.add_css_class("dim-label")
            text.append(s)
        box.append(text)
        if trailing:
            box.append(trailing)
        btn.set_child(box)
        if on_click:
            btn.connect("clicked", lambda *_: on_click())
        return btn

    def _fill_wifi(self):
        lst = self.wifi_page.list
        clear(lst)
        if not self.net.wifi_enabled:
            lbl = Gtk.Label(label="Wi-Fi is turned off")
            lbl.add_css_class("dim-label")
            lst.append(lbl)
            return
        for e in self.net.access_points()[:25]:
            sub = "Connected, secured" if e.active and e.secure else ("Connected" if e.active else
                                                                      ("Secured" if e.secure else "Open"))
            lock = Gtk.Image(icon_name="channel-secure-symbolic" if e.secure else "channel-insecure-symbolic",
                             pixel_size=12)
            lock.add_css_class("dim-label")
            row = self._row(signal_icon(e.strength), e.ssid, sub if e.active or e.ssid == self.expanded_ssid else None,
                            e.active, lock, on_click=lambda e=e: self._toggle_expand(e))
            lst.append(row)
            if e.ssid == self.expanded_ssid:
                lst.append(self._wifi_details(e))

    def _toggle_expand(self, e):
        self.expanded_ssid = None if self.expanded_ssid == e.ssid else e.ssid
        self._fill_wifi()

    def _wifi_details(self, e):
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        box.add_css_class("qs-expand")
        status = Gtk.Label(xalign=0, wrap=True)
        status.add_css_class("caption")
        btns = Gtk.Box(spacing=8, halign=Gtk.Align.END)
        if e.active:
            b = Gtk.Button(label="Disconnect")
            b.connect("clicked", lambda *_: (self.net.disconnect_wifi(), self._toggle_expand(e)))
            btns.append(b)
            box.append(btns)
            return box
        if e.enterprise and e.known is None:
            status.set_text("This network needs enterprise sign-in. Set it up in Settings.")
            box.append(status)
            return box
        entry = None
        if e.secure and e.known is None:
            entry = Gtk.PasswordEntry(show_peek_icon=True, placeholder_text="Enter the network security key")
            box.append(entry)
        box.append(status)
        connect = Gtk.Button(label="Connect")
        connect.add_css_class("suggested-action")

        def go(*_):
            status.set_text("Connecting…")
            connect.set_sensitive(False)
            pw = entry.get_text() if entry else None

            def done(ok, err):
                if ok:
                    self.expanded_ssid = None
                    self._fill_wifi()
                else:
                    status.set_text("Can't connect to this network." + (f"\n{err}" if err else ""))
                    connect.set_sensitive(True)
            self.net.connect_ap(e, pw, done)
        connect.connect("clicked", go)
        if entry:
            entry.connect("activate", go)
            GLib.idle_add(entry.grab_focus)
        btns.append(connect)
        box.append(btns)
        return box

    def _fill_bluetooth(self):
        lst = self.bt_page.list
        clear(lst)
        if not self.bt.powered:
            lbl = Gtk.Label(label="Bluetooth is turned off")
            lbl.add_css_class("dim-label")
            lst.append(lbl)
            return
        devs = self.bt.devices()
        paired = [d for d in devs if d.paired]
        if not paired:
            lbl = Gtk.Label(label="No paired devices. Pair one in Settings.", wrap=True)
            lbl.add_css_class("dim-label")
            lst.append(lbl)
        for d in paired:
            busy = d.path in self.bt.busy
            sub = "Connecting…" if busy else ("Connected" if d.connected else "Paired")
            if d.connected and d.battery is not None:
                sub += f" · {d.battery}% battery"
            lst.append(self._row(d.icon, d.name, sub, d.connected, on_click=lambda d=d: (
                self.bt.disconnect_device(d) if d.connected else self.bt.connect_device(d))))

    def _fill_audio(self):
        lst = self.audio_page.list
        clear(lst)
        default = self.audio.default_id(SINK)
        for n in self.audio.devices(SINK):
            check = Gtk.Image(icon_name="object-select-symbolic") if n.id == default else None
            lst.append(self._row("audio-speakers-symbolic", n.description, None, n.id == default, check,
                                 on_click=lambda n=n: self.audio.set_default(n)))
        streams = self.audio.streams()
        if streams:
            h = Gtk.Label(label="Volume mixer", xalign=0)
            h.add_css_class("heading")
            h.add_css_class("qs-section")
            lst.append(h)
            for s in streams:
                row = Gtk.Box(spacing=8)
                row.add_css_class("qs-mixer")
                app = Apps.get().for_app_id(s.icon or s.app_name or "")
                row.append(Gtk.Image(gicon=icon_for(app, s.icon or "audio-x-generic"), pixel_size=20,
                                     tooltip_text=s.app_name))
                sc = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
                sc.set_hexpand(True)
                sc.set_draw_value(False)
                sc.set_value(round(s.volume * 100))
                sc.connect("value-changed", lambda w, s=s: self.audio.set_volume(s.id, w.get_value() / 100))
                row.append(sc)
                lst.append(row)
