"""Network & internet: Wi-Fi and overview (Ethernet, airplane mode, VPN)."""

import shutil

from gi.repository import Adw, GLib, Gtk

from intide.common.apps import spawn
from intide.settings import widgets as W


def _advanced_button():
    b = Gtk.Button(label="Advanced network settings", valign=Gtk.Align.CENTER)
    b.connect("clicked", lambda *_: spawn(["nm-connection-editor"]))
    b.set_visible(shutil.which("nm-connection-editor") is not None)
    return b


def wifi():
    from intide.services.network import Network, signal_icon
    net = Network.get()
    p = W.page()
    g = W.group(p)
    sw = W.row(Adw.SwitchRow, "Wi-Fi")
    sw.add_prefix(Gtk.Image(icon_name="network-wireless-symbolic"))
    busy = [False]
    sw.connect("notify::active", lambda *_: busy[0] or net.set_wifi_enabled(sw.get_active()))
    g.add(sw)
    avail = W.group(p, "Available networks")
    refresh_btn = Gtk.Button(icon_name="view-refresh-symbolic", valign=Gtk.Align.CENTER, tooltip_text="Scan")
    refresh_btn.add_css_class("flat")
    refresh_btn.connect("clicked", lambda *_: net.scan())
    avail.set_header_suffix(refresh_btn)
    known_g = W.group(p, "Known networks")
    rows = []

    def connect_dialog(e):
        d = Adw.AlertDialog(heading=f"Connect to “{e.ssid}”", body="Enter the network security key")
        entry = Gtk.PasswordEntry(show_peek_icon=True, activates_default=True)
        d.set_extra_child(entry)
        d.add_response("cancel", "Cancel")
        d.add_response("connect", "Connect")
        d.set_response_appearance("connect", Adw.ResponseAppearance.SUGGESTED)
        d.set_default_response("connect")
        d.connect("response", lambda dlg, r: r == "connect" and net.connect_ap(
            e, entry.get_text(), lambda ok, err: W.toast(p, "Connected" if ok else f"Couldn't connect: {err}")))
        d.present(p)

    def refresh(*_):
        busy[0] = True
        sw.set_active(net.wifi_enabled)
        busy[0] = False
        for grp, r in rows:
            grp.remove(r)
        rows.clear()
        avail.set_visible(net.wifi_enabled)
        for e in net.access_points()[:40]:
            r = W.row(Adw.ActionRow, e.ssid, subtitle=("Connected, secured" if e.secure else "Connected")
                              if e.active else ("Secured" if e.secure else "Open"))
            r.add_prefix(Gtk.Image(icon_name=signal_icon(e.strength)))
            if e.active:
                b = Gtk.Button(label="Disconnect", valign=Gtk.Align.CENTER)
                b.connect("clicked", lambda *_: net.disconnect_wifi())
            else:
                b = Gtk.Button(label="Connect", valign=Gtk.Align.CENTER)
                if e.enterprise and e.known is None:
                    b.set_sensitive(shutil.which("nm-connection-editor") is not None)
                    b.connect("clicked", lambda *_: spawn(["nm-connection-editor", "--create",
                                                           "--type=802-11-wireless"]))
                elif e.secure and e.known is None:
                    b.connect("clicked", lambda *_, e=e: connect_dialog(e))
                else:
                    b.connect("clicked", lambda *_, e=e: net.connect_ap(
                        e, None, lambda ok, err: ok or connect_dialog(e) if e.secure else None))
            r.add_suffix(b)
            avail.add(r)
            rows.append((avail, r))
        if net.client:
            for c in sorted(net.client.get_connections(), key=lambda c: c.get_id().lower()):
                if c.get_connection_type() != "802-11-wireless":
                    continue
                r = W.row(Adw.ActionRow, c.get_id())
                f = Gtk.Button(label="Forget", valign=Gtk.Align.CENTER)
                f.connect("clicked", lambda *_, c=c: c.delete_async(None, None, None))
                r.add_suffix(f)
                known_g.add(r)
                rows.append((known_g, r))
    h1 = net.connect("changed", refresh)
    h2 = net.connect("access-points-changed", refresh)
    p.connect("destroy", lambda *_: (net.disconnect(h1), net.disconnect(h2)))
    net.scan()
    refresh()
    adv = W.group(p)
    adv.set_header_suffix(_advanced_button())
    return p


def overview():
    from intide.services.network import NM, Network
    net = Network.get()
    p = W.page()
    g = W.group(p, "Status")
    status = Adw.ActionRow()
    status_icon = Gtk.Image(pixel_size=32)
    status.add_prefix(status_icon)
    g.add(status)
    g.set_header_suffix(_advanced_button())
    air_g = W.group(p)
    air = W.row(Adw.SwitchRow, "Airplane mode", subtitle="Stop all wireless communication")
    air.add_prefix(Gtk.Image(icon_name="airplane-mode-symbolic"))
    busy = [False]

    def set_air(*_):
        if busy[0]:
            return
        net.set_airplane(air.get_active())
        from intide.services.bluetooth import Bluetooth
        if Bluetooth.get().available:
            Bluetooth.get().set_powered(not air.get_active())
    air.connect("notify::active", set_air)
    air_g.add(air)
    wifi_row = W.nav_row(air_g, "Wi-Fi", "", "network-wireless-symbolic",
                         lambda: p.get_root().open_page("wifi"))
    eth_g = W.group(p, "Ethernet")
    vpn_g = W.group(p, "VPN")
    rows = []

    def refresh(*_):
        icon, title, sub = net.status()
        status.set_title(title)
        status.set_subtitle(sub)
        status_icon.set_from_icon_name(icon)
        busy[0] = True
        air.set_active(net.airplane)
        busy[0] = False
        wifi_row.set_subtitle("On" if net.wifi_enabled else "Off")
        wifi_row.set_visible(bool(net.wifi_devices()))
        for grp, r in rows:
            grp.remove(r)
        rows.clear()
        eths = net.wired_devices()
        eth_g.set_visible(bool(eths))
        for d in eths:
            st = d.get_state()
            r = W.row(Adw.ActionRow, d.get_iface(), subtitle="Connected" if st == NM.DeviceState.ACTIVATED else
                              ("Cable unplugged" if st == NM.DeviceState.UNAVAILABLE else "Disconnected"))
            r.add_prefix(Gtk.Image(icon_name="network-wired-symbolic"))
            eth_g.add(r)
            rows.append((eth_g, r))
        vpns = [c for c in (net.client.get_connections() if net.client else [])
                if c.get_connection_type() in ("vpn", "wireguard")]
        vpn_g.set_visible(bool(vpns))
        active_ids = {a.get_id() for a in (net.client.get_active_connections() if net.client else [])}
        for c in vpns:
            r = W.row(Adw.SwitchRow, c.get_id(), active=c.get_id() in active_ids)

            def toggle(row, _, c=c):
                if row.get_active():
                    net.client.activate_connection_async(c, None, None, None, None, None)
                else:
                    for a in net.client.get_active_connections():
                        if a.get_id() == c.get_id():
                            net.client.deactivate_connection_async(a, None, None, None)
            r.connect("notify::active", toggle)
            vpn_g.add(r)
            rows.append((vpn_g, r))
    h = net.connect("changed", refresh)
    p.connect("destroy", lambda *_: net.disconnect(h))
    GLib.idle_add(lambda: (refresh(), False)[1])
    return p
