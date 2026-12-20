"""NetworkManager state for the tray and the Wi-Fi flyout/settings."""

import gi

from gi.repository import GLib, GObject

try:
    gi.require_version("NM", "1.0")
    from gi.repository import NM
except (ValueError, ImportError):
    NM = None

# Enum names start with a digit, so they're only reachable through getattr.
ApFlags = getattr(NM, "80211ApFlags", None)
ApSec = getattr(NM, "80211ApSecurityFlags", None)


class AccessPoint:
    __slots__ = ("ssid", "strength", "secure", "enterprise", "active", "known", "aps", "frequency")

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))


def _ssid_str(ap):
    b = ap.get_ssid()
    if b is None:
        return None
    try:
        return NM.utils_ssid_to_utf8(b.get_data())
    except Exception:
        return None


def signal_icon(strength, secure=False):
    if strength is None:
        return "network-wireless-offline-symbolic"
    if strength > 75:
        level = "excellent"
    elif strength > 50:
        level = "good"
    elif strength > 25:
        level = "ok"
    elif strength > 5:
        level = "weak"
    else:
        level = "none"
    return f"network-wireless-signal-{level}-symbolic"


class Network(GObject.Object):
    __gsignals__ = {
        "changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
        "access-points-changed": (GObject.SignalFlags.RUN_FIRST, None, ()),
    }

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.client = None
        self._emit_id = 0
        self._ap_id = 0
        self._dev_handlers = {}
        if NM is None:
            return
        NM.Client.new_async(None, self._on_client)

    def _on_client(self, src, res):
        try:
            self.client = NM.Client.new_finish(res)
        except GLib.Error as e:
            print(f"intide: NetworkManager unavailable: {e.message}")
            return
        c = self.client
        for sig in ("notify::state", "notify::wireless-enabled", "notify::networking-enabled",
                    "notify::primary-connection", "notify::active-connections",
                    "notify::wireless-hardware-enabled", "notify::connectivity"):
            c.connect(sig, lambda *_: self._changed())
        c.connect("device-added", lambda *_: self._watch_devices())
        c.connect("device-removed", lambda *_: self._watch_devices())
        c.connect("connection-added", lambda *_: self._ap_changed())
        c.connect("connection-removed", lambda *_: self._ap_changed())
        self._watch_devices()
        self._changed()

    def _watch_devices(self):
        for dev in self.client.get_devices():
            if dev in self._dev_handlers:
                continue
            hs = [dev.connect("notify::state", lambda *_: self._changed())]
            if isinstance(dev, NM.DeviceWifi):
                hs.append(dev.connect("notify::active-access-point", lambda *_: (self._changed(), self._ap_changed())))
                hs.append(dev.connect("access-point-added", lambda *_: self._ap_changed()))
                hs.append(dev.connect("access-point-removed", lambda *_: self._ap_changed()))
            self._dev_handlers[dev] = hs
        self._changed()
        self._ap_changed()

    def _changed(self):
        if not self._emit_id:
            self._emit_id = GLib.idle_add(self._emit_changed)

    def _emit_changed(self):
        self._emit_id = 0
        self.emit("changed")
        return False

    def _ap_changed(self):
        if not self._ap_id:
            self._ap_id = GLib.timeout_add(150, self._emit_ap)

    def _emit_ap(self):
        self._ap_id = 0
        self.emit("access-points-changed")
        return False

    # ---- state -------------------------------------------------------

    @property
    def available(self):
        return self.client is not None

    def wifi_devices(self):
        if not self.client:
            return []
        return [d for d in self.client.get_devices() if isinstance(d, NM.DeviceWifi)
                and d.get_state() != NM.DeviceState.UNMANAGED]

    def wired_devices(self):
        if not self.client:
            return []
        return [d for d in self.client.get_devices() if isinstance(d, NM.DeviceEthernet)
                and d.get_state() != NM.DeviceState.UNMANAGED]

    @property
    def wifi_enabled(self):
        return bool(self.client and self.client.wireless_get_enabled())

    def set_wifi_enabled(self, on):
        if self.client:
            self.client.dbus_set_property(NM.DBUS_PATH, NM.DBUS_INTERFACE, "WirelessEnabled",
                                          GLib.Variant("b", on), -1, None, None, None)

    @property
    def airplane(self):
        """Airplane mode = Wi-Fi (and WWAN) radios off."""
        return bool(self.client and not self.client.wireless_get_enabled()
                    and not self.client.wwan_get_enabled())

    def set_airplane(self, on):
        if not self.client:
            return
        for prop in ("WirelessEnabled", "WwanEnabled"):
            self.client.dbus_set_property(NM.DBUS_PATH, NM.DBUS_INTERFACE, prop,
                                          GLib.Variant("b", not on), -1, None, None, None)

    def status(self):
        """(icon_name, title, subtitle) for the tray and quick settings."""
        if not self.client:
            return "network-offline-symbolic", "Network", "Unavailable"
        primary = self.client.get_primary_connection()
        state = self.client.get_state()
        if primary is not None:
            ctype = primary.get_connection_type()
            name = primary.get_id()
            limited = self.client.get_connectivity() in (NM.ConnectivityState.LIMITED,
                                                         NM.ConnectivityState.PORTAL)
            if ctype == "802-11-wireless":
                ap = self.active_ap()
                icon = signal_icon(ap.get_strength() if ap else None)
                if limited:
                    icon = "network-wireless-no-route-symbolic"
                return icon, name, "No internet" if limited else "Connected, secured"
            if ctype in ("802-3-ethernet", "pppoe"):
                icon = "network-wired-no-route-symbolic" if limited else "network-wired-symbolic"
                return icon, name, "No internet" if limited else "Connected"
            if ctype == "vpn" or ctype == "wireguard":
                return "network-vpn-symbolic", name, "Connected"
            return "network-transmit-receive-symbolic", name, "Connected"
        if state in (NM.State.CONNECTING,):
            return "network-wireless-acquiring-symbolic", "Connecting…", ""
        if self.airplane:
            return "airplane-mode-symbolic", "Airplane mode", "On"
        if self.wifi_devices() and self.wifi_enabled:
            return "network-wireless-offline-symbolic", "Wi-Fi", "Not connected"
        return "network-offline-symbolic", "Network", "Not connected"

    def active_ap(self):
        for d in self.wifi_devices():
            ap = d.get_active_access_point()
            if ap:
                return ap
        return None

    def access_points(self):
        """Visible networks, one entry per SSID, strongest first."""
        known = {}
        if self.client:
            for c in self.client.get_connections():
                s = c.get_setting_wireless()
                if s and s.get_ssid():
                    ssid = NM.utils_ssid_to_utf8(s.get_ssid().get_data())
                    known[ssid] = c
        active = self.active_ap()
        active_ssid = _ssid_str(active) if active else None
        out = {}
        for d in self.wifi_devices():
            for ap in d.get_access_points():
                ssid = _ssid_str(ap)
                if not ssid:
                    continue
                flags = ap.get_rsn_flags() | ap.get_wpa_flags()
                secure = bool(flags) or bool(ap.get_flags() & ApFlags.PRIVACY)
                enterprise = bool(flags & ApSec.KEY_MGMT_802_1X)
                e = out.get(ssid)
                if e is None:
                    e = out[ssid] = AccessPoint(ssid=ssid, strength=0, secure=secure, enterprise=enterprise,
                                                active=(ssid == active_ssid), known=known.get(ssid), aps=[],
                                                frequency=ap.get_frequency())
                e.aps.append((d, ap))
                e.strength = max(e.strength, ap.get_strength())
        return sorted(out.values(), key=lambda e: (not e.active, e.known is None, -e.strength))

    def scan(self):
        for d in self.wifi_devices():
            d.request_scan_async(None, None, None)

    def connect_ap(self, entry, password=None, callback=None):
        """Connect to an AccessPoint entry; callback(ok, error_message)."""
        dev, ap = max(entry.aps, key=lambda t: t[1].get_strength())

        def done(client, res, kind):
            try:
                if kind == "activate":
                    client.activate_connection_finish(res)
                else:
                    client.add_and_activate_connection_finish(res)
                ok, err = True, None
            except GLib.Error as e:
                ok, err = False, e.message
            if callback:
                callback(ok, err)

        if entry.known is not None and password is None:
            self.client.activate_connection_async(entry.known, dev, ap.get_path(), None, done, "activate")
            return
        conn = NM.SimpleConnection.new()
        s_con = NM.SettingConnection.new()
        s_con.set_property(NM.SETTING_CONNECTION_ID, entry.ssid)
        s_con.set_property(NM.SETTING_CONNECTION_TYPE, "802-11-wireless")
        conn.add_setting(s_con)
        s_wifi = NM.SettingWireless.new()
        s_wifi.set_property(NM.SETTING_WIRELESS_SSID, GLib.Bytes.new(entry.ssid.encode()))
        conn.add_setting(s_wifi)
        if entry.secure and password is not None:
            s_sec = NM.SettingWirelessSecurity.new()
            rsn = ap.get_rsn_flags()
            if rsn & ApSec.KEY_MGMT_SAE and not rsn & ApSec.KEY_MGMT_PSK:
                s_sec.set_property(NM.SETTING_WIRELESS_SECURITY_KEY_MGMT, "sae")
            else:
                s_sec.set_property(NM.SETTING_WIRELESS_SECURITY_KEY_MGMT, "wpa-psk")
            s_sec.set_property(NM.SETTING_WIRELESS_SECURITY_PSK, password)
            conn.add_setting(s_sec)
        if entry.known is not None:
            # Wrong saved password: replace it.
            entry.known.delete_async(None, None, None)
        self.client.add_and_activate_connection_async(conn, dev, ap.get_path(), None, done, "add")

    def disconnect_wifi(self):
        for d in self.wifi_devices():
            if d.get_active_connection():
                d.disconnect_async(None, None, None)

    def forget(self, entry):
        if entry.known is not None:
            entry.known.delete_async(None, None, None)
