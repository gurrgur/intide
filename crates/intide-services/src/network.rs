//! NetworkManager state for the tray and the Wi-Fi flyout/settings, from
//! NetworkManager's D-Bus object manager (no libnm).

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::rc::{Rc, Weak};
use std::time::Duration;

use gio::prelude::*;
use glib::Variant;
use glib::variant::ObjectPath;
use intide_common::signal::Signal;

const NM: &str = "org.freedesktop.NetworkManager";
const NM_PATH: &str = "/org/freedesktop/NetworkManager";
const DEVICE: &str = "org.freedesktop.NetworkManager.Device";
const WIRELESS: &str = "org.freedesktop.NetworkManager.Device.Wireless";
const AP: &str = "org.freedesktop.NetworkManager.AccessPoint";
const ACTIVE: &str = "org.freedesktop.NetworkManager.Connection.Active";
const SETTINGS_CONN: &str = "org.freedesktop.NetworkManager.Settings.Connection";

// NM enums
const DEVICE_TYPE_ETHERNET: u32 = 1;
const DEVICE_TYPE_WIFI: u32 = 2;
const DEVICE_STATE_UNMANAGED: u32 = 10;
const STATE_CONNECTING: u32 = 40;
const CONNECTIVITY_PORTAL: u32 = 2;
const CONNECTIVITY_LIMITED: u32 = 3;
const AP_FLAGS_PRIVACY: u32 = 0x1;
const AP_SEC_KEY_MGMT_PSK: u32 = 0x100;
const AP_SEC_KEY_MGMT_802_1X: u32 = 0x200;
const AP_SEC_KEY_MGMT_SAE: u32 = 0x400;

type Props = HashMap<String, Variant>;

fn unbox(v: &Variant) -> Variant {
    v.as_variant().unwrap_or_else(|| v.clone())
}

fn props_from(v: &Variant) -> Props {
    v.iter()
        .filter_map(|e| Some((e.child_value(0).get::<String>()?, e.child_value(1))))
        .collect()
}

fn ifaces_from(v: &Variant) -> HashMap<String, Props> {
    v.iter()
        .filter_map(|e| Some((e.child_value(0).get::<String>()?, props_from(&e.child_value(1)))))
        .collect()
}

pub fn signal_icon(strength: Option<u8>) -> &'static str {
    match strength {
        None => "network-wireless-offline-symbolic",
        Some(s) if s > 75 => "network-wireless-signal-excellent-symbolic",
        Some(s) if s > 50 => "network-wireless-signal-good-symbolic",
        Some(s) if s > 25 => "network-wireless-signal-ok-symbolic",
        Some(s) if s > 5 => "network-wireless-signal-weak-symbolic",
        Some(_) => "network-wireless-signal-none-symbolic",
    }
}

/// One visible network (all access points sharing an SSID).
#[derive(Clone, Debug)]
pub struct AccessPoint {
    pub ssid: String,
    pub strength: u8,
    pub secure: bool,
    pub enterprise: bool,
    pub active: bool,
    /// Saved connection profile path, if any.
    pub known: Option<String>,
    pub frequency: u32,
    /// (device path, access point path, strength, rsn flags)
    aps: Vec<(String, String, u8, u32)>,
}

pub type Callback = Box<dyn FnOnce(bool, Option<String>)>;

pub struct Network {
    bus: Option<gio::DBusConnection>,
    objects: RefCell<BTreeMap<String, HashMap<String, Props>>>,
    /// Saved Wi-Fi profiles: connection path → SSID.
    known: RefCell<HashMap<String, String>>,
    subs: RefCell<Vec<gio::SignalSubscription>>,
    _watch: RefCell<Option<gio::WatcherId>>,
    emit_source: RefCell<Option<glib::SourceId>>,
    ap_source: RefCell<Option<glib::SourceId>>,
    weak: RefCell<Weak<Network>>,
    pub changed: Signal,
    pub access_points_changed: Signal,
}

crate::singleton!(Network);

impl Network {
    fn new() -> Rc<Network> {
        let bus = crate::dbus::system();
        let n = Rc::new(Network {
            bus: bus.clone(),
            objects: RefCell::new(BTreeMap::new()),
            known: RefCell::new(HashMap::new()),
            subs: RefCell::new(Vec::new()),
            _watch: RefCell::new(None),
            emit_source: RefCell::new(None),
            ap_source: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            changed: Signal::new(),
            access_points_changed: Signal::new(),
        });
        *n.weak.borrow_mut() = Rc::downgrade(&n);
        if let Some(bus) = bus {
            let (w1, w2) = (Rc::downgrade(&n), Rc::downgrade(&n));
            let id = gio::bus_watch_name_on_connection(&bus, NM, gio::BusNameWatcherFlags::NONE,
                move |bus, _, _| {
                    if let Some(n) = w1.upgrade() {
                        n.appeared(&bus);
                    }
                },
                move |_, _| {
                    if let Some(n) = w2.upgrade() {
                        n.objects.borrow_mut().clear();
                        n.known.borrow_mut().clear();
                        n.subs.borrow_mut().clear();
                        n.schedule_changed();
                        n.schedule_ap();
                    }
                });
            *n._watch.borrow_mut() = Some(id);
        }
        n
    }

    fn appeared(&self, bus: &gio::DBusConnection) {
        let subscribe = |iface: &str, member: Option<&str>, handler: fn(&Network, &str, &str, &Variant)| {
            let weak = self.weak.borrow().clone();
            bus.subscribe_to_signal(Some(NM), Some(iface), member, None, None, gio::DBusSignalFlags::NONE, move |s| {
                if let Some(n) = weak.upgrade() {
                    handler(&n, s.object_path, s.signal_name, &s.parameters);
                }
            })
        };
        *self.subs.borrow_mut() = vec![
            subscribe("org.freedesktop.DBus.ObjectManager", Some("InterfacesAdded"), Network::on_added),
            subscribe("org.freedesktop.DBus.ObjectManager", Some("InterfacesRemoved"), Network::on_removed),
            subscribe("org.freedesktop.DBus.Properties", Some("PropertiesChanged"), Network::on_props),
            subscribe(SETTINGS_CONN, Some("Updated"), |n, path, _, _| n.fetch_settings(path)),
        ];
        let weak = self.weak.borrow().clone();
        bus.call(Some(NM), "/org/freedesktop", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", None, None,
            gio::DBusCallFlags::NONE, -1, gio::Cancellable::NONE, move |r| {
                let (Some(n), Ok(reply)) = (weak.upgrade(), r) else { return };
                let mut objects = BTreeMap::new();
                for e in reply.child_value(0).iter() {
                    if let Some(path) = e.child_value(0).str().map(str::to_owned) {
                        objects.insert(path, ifaces_from(&e.child_value(1)));
                    }
                }
                let connections: Vec<String> =
                    objects.iter().filter(|(_, i)| i.contains_key(SETTINGS_CONN)).map(|(p, _)| p.clone()).collect();
                *n.objects.borrow_mut() = objects;
                for c in connections {
                    n.fetch_settings(&c);
                }
                n.schedule_changed();
                n.schedule_ap();
            });
    }

    /// Learn the SSID of a saved Wi-Fi connection.
    fn fetch_settings(&self, path: &str) {
        let Some(bus) = &self.bus else { return };
        let weak = self.weak.borrow().clone();
        let path_owned = path.to_owned();
        bus.call(Some(NM), path, SETTINGS_CONN, "GetSettings", None, None, gio::DBusCallFlags::NONE, -1,
            gio::Cancellable::NONE, move |r| {
                let Some(n) = weak.upgrade() else { return };
                let ssid = r.ok().and_then(|reply| {
                    let settings = ifaces_from(&reply.child_value(0));
                    let bytes: Vec<u8> = settings.get("802-11-wireless")?.get("ssid").and_then(|v| unbox(v).get())?;
                    Some(String::from_utf8_lossy(&bytes).into_owned())
                });
                match ssid {
                    Some(s) => n.known.borrow_mut().insert(path_owned, s),
                    None => n.known.borrow_mut().remove(&path_owned),
                };
                n.schedule_ap();
            });
    }

    fn on_added(&self, _: &str, _: &str, params: &Variant) {
        let Some(path) = params.child_value(0).str().map(str::to_owned) else { return };
        let ifaces = ifaces_from(&params.child_value(1));
        let is_conn = ifaces.contains_key(SETTINGS_CONN);
        let is_ap = ifaces.contains_key(AP);
        self.objects.borrow_mut().entry(path.clone()).or_default().extend(ifaces);
        if is_conn {
            self.fetch_settings(&path);
        }
        if is_ap {
            self.schedule_ap();
        }
        self.schedule_changed();
    }

    fn on_removed(&self, _: &str, _: &str, params: &Variant) {
        let Some(path) = params.child_value(0).str().map(str::to_owned) else { return };
        let removed: Vec<String> = params.child_value(1).get().unwrap_or_default();
        {
            let mut objects = self.objects.borrow_mut();
            if let Some(o) = objects.get_mut(&path) {
                for i in &removed {
                    o.remove(i);
                }
                if o.is_empty() {
                    objects.remove(&path);
                }
            }
        }
        if removed.iter().any(|i| i == SETTINGS_CONN) {
            self.known.borrow_mut().remove(&path);
        }
        self.schedule_ap();
        self.schedule_changed();
    }

    fn on_props(&self, path: &str, _: &str, params: &Variant) {
        let Some(iface) = params.child_value(0).str().map(str::to_owned) else { return };
        let changed = props_from(&params.child_value(1));
        let ap_related = iface == AP || (iface == WIRELESS && (changed.contains_key("AccessPoints") || changed.contains_key("ActiveAccessPoint")));
        let mut objects = self.objects.borrow_mut();
        let Some(props) = objects.get_mut(path).and_then(|o| o.get_mut(&iface)) else { return };
        props.extend(changed);
        drop(objects);
        if ap_related {
            self.schedule_ap();
        }
        if iface != AP || self.active_ap_path().as_deref() == Some(path) {
            self.schedule_changed();
        }
    }

    fn schedule_changed(&self) {
        if self.emit_source.borrow().is_some() {
            return;
        }
        let weak = self.weak.borrow().clone();
        let id = glib::idle_add_local_once(move || {
            if let Some(n) = weak.upgrade() {
                n.emit_source.borrow_mut().take();
                n.changed.notify();
            }
        });
        *self.emit_source.borrow_mut() = Some(id);
    }

    fn schedule_ap(&self) {
        if self.ap_source.borrow().is_some() {
            return;
        }
        let weak = self.weak.borrow().clone();
        let id = glib::timeout_add_local_once(Duration::from_millis(150), move || {
            if let Some(n) = weak.upgrade() {
                n.ap_source.borrow_mut().take();
                n.access_points_changed.notify();
            }
        });
        *self.ap_source.borrow_mut() = Some(id);
    }

    // ---- state -------------------------------------------------------

    fn prop<T: glib::variant::FromVariant>(&self, path: &str, iface: &str, key: &str) -> Option<T> {
        self.objects.borrow().get(path)?.get(iface)?.get(key).and_then(|v| unbox(v).get())
    }

    fn nm<T: glib::variant::FromVariant>(&self, key: &str) -> Option<T> {
        self.prop(NM_PATH, NM, key)
    }

    pub fn available(&self) -> bool {
        self.objects.borrow().contains_key(NM_PATH)
    }

    fn devices_of(&self, device_type: u32) -> Vec<String> {
        self.objects
            .borrow()
            .iter()
            .filter(|(_, i)| {
                i.get(DEVICE).is_some_and(|d| {
                    d.get("DeviceType").and_then(|v| unbox(v).get::<u32>()) == Some(device_type)
                        && d.get("State").and_then(|v| unbox(v).get::<u32>()) != Some(DEVICE_STATE_UNMANAGED)
                })
            })
            .map(|(p, _)| p.clone())
            .collect()
    }

    pub fn wifi_devices(&self) -> Vec<String> {
        self.devices_of(DEVICE_TYPE_WIFI)
    }

    pub fn wired_devices(&self) -> Vec<String> {
        self.devices_of(DEVICE_TYPE_ETHERNET)
    }

    /// Interface name of a device path, e.g. `wlan0`.
    pub fn device_interface(&self, path: &str) -> String {
        self.prop(path, DEVICE, "Interface").unwrap_or_default()
    }

    pub fn device_connected(&self, path: &str) -> bool {
        self.prop::<u32>(path, DEVICE, "State") == Some(100)
    }

    pub fn wifi_enabled(&self) -> bool {
        self.nm("WirelessEnabled").unwrap_or(false)
    }

    fn set_nm(&self, prop: &str, value: bool) {
        if let Some(bus) = &self.bus {
            crate::dbus::set_prop(bus, NM, NM_PATH, NM, prop, value.to_variant());
        }
    }

    pub fn set_wifi_enabled(&self, on: bool) {
        self.set_nm("WirelessEnabled", on);
    }

    /// Airplane mode = Wi-Fi (and WWAN) radios off.
    pub fn airplane(&self) -> bool {
        self.available() && !self.wifi_enabled() && !self.nm::<bool>("WwanEnabled").unwrap_or(false)
    }

    pub fn set_airplane(&self, on: bool) {
        self.set_nm("WirelessEnabled", !on);
        self.set_nm("WwanEnabled", !on);
    }

    fn active_ap_path(&self) -> Option<String> {
        self.wifi_devices().into_iter().find_map(|d| {
            let ap: ObjectPath = self.prop(&d, WIRELESS, "ActiveAccessPoint")?;
            Some(ap.to_string()).filter(|p| p != "/")
        })
    }

    fn ap_ssid(&self, path: &str) -> Option<String> {
        let bytes: Vec<u8> = self.prop(path, AP, "Ssid")?;
        (!bytes.is_empty()).then(|| String::from_utf8_lossy(&bytes).into_owned())
    }

    /// (icon name, title, subtitle) for the tray and quick settings.
    pub fn status(&self) -> (String, String, String) {
        let s = |a: &str, b: &str, c: &str| (a.to_owned(), b.to_owned(), c.to_owned());
        if !self.available() {
            return s("network-offline-symbolic", "Network", "Unavailable");
        }
        let primary = self.nm::<ObjectPath>("PrimaryConnection").map(|p| p.to_string()).filter(|p| p != "/");
        if let Some(primary) = primary.filter(|p| self.objects.borrow().contains_key(p)) {
            let ctype: String = self.prop(&primary, ACTIVE, "Type").unwrap_or_default();
            let name: String = self.prop(&primary, ACTIVE, "Id").unwrap_or_default();
            let connectivity: u32 = self.nm("Connectivity").unwrap_or(0);
            let limited = connectivity == CONNECTIVITY_LIMITED || connectivity == CONNECTIVITY_PORTAL;
            return match ctype.as_str() {
                "802-11-wireless" => {
                    let strength = self.active_ap_path().and_then(|ap| self.prop::<u8>(&ap, AP, "Strength"));
                    let icon = if limited { "network-wireless-no-route-symbolic" } else { signal_icon(strength) };
                    (icon.into(), name, if limited { "No internet" } else { "Connected, secured" }.into())
                }
                "802-3-ethernet" | "pppoe" => {
                    let icon = if limited { "network-wired-no-route-symbolic" } else { "network-wired-symbolic" };
                    (icon.into(), name, if limited { "No internet" } else { "Connected" }.into())
                }
                "vpn" | "wireguard" => ("network-vpn-symbolic".into(), name, "Connected".into()),
                _ => ("network-transmit-receive-symbolic".into(), name, "Connected".into()),
            };
        }
        if self.nm::<u32>("State") == Some(STATE_CONNECTING) {
            return s("network-wireless-acquiring-symbolic", "Connecting…", "");
        }
        if self.airplane() {
            return s("airplane-mode-symbolic", "Airplane mode", "On");
        }
        if !self.wifi_devices().is_empty() && self.wifi_enabled() {
            return s("network-wireless-offline-symbolic", "Wi-Fi", "Not connected");
        }
        s("network-offline-symbolic", "Network", "Not connected")
    }

    /// Visible networks, one entry per SSID, strongest first.
    pub fn access_points(&self) -> Vec<AccessPoint> {
        let known: HashMap<String, String> = self.known.borrow().iter().map(|(p, s)| (s.clone(), p.clone())).collect();
        let active_ssid = self.active_ap_path().and_then(|p| self.ap_ssid(&p));
        let mut out: BTreeMap<String, AccessPoint> = BTreeMap::new();
        for d in self.wifi_devices() {
            let aps: Vec<ObjectPath> = self.prop(&d, WIRELESS, "AccessPoints").unwrap_or_default();
            for ap in aps {
                let ap = ap.to_string();
                let Some(ssid) = self.ap_ssid(&ap) else { continue };
                let rsn: u32 = self.prop(&ap, AP, "RsnFlags").unwrap_or(0);
                let wpa: u32 = self.prop(&ap, AP, "WpaFlags").unwrap_or(0);
                let flags: u32 = self.prop(&ap, AP, "Flags").unwrap_or(0);
                let strength: u8 = self.prop(&ap, AP, "Strength").unwrap_or(0);
                let sec = rsn | wpa;
                let entry = out.entry(ssid.clone()).or_insert_with(|| AccessPoint {
                    ssid: ssid.clone(),
                    strength: 0,
                    secure: sec != 0 || flags & AP_FLAGS_PRIVACY != 0,
                    enterprise: sec & AP_SEC_KEY_MGMT_802_1X != 0,
                    active: Some(&ssid) == active_ssid.as_ref(),
                    known: known.get(&ssid).cloned(),
                    frequency: self.prop(&ap, AP, "Frequency").unwrap_or(0),
                    aps: Vec::new(),
                });
                entry.aps.push((d.clone(), ap, strength, rsn));
                entry.strength = entry.strength.max(strength);
            }
        }
        let mut list: Vec<AccessPoint> = out.into_values().collect();
        list.sort_by_key(|e| (!e.active, e.known.is_none(), std::cmp::Reverse(e.strength)));
        list
    }

    pub fn scan(&self) {
        let Some(bus) = &self.bus else { return };
        let options: HashMap<String, Variant> = HashMap::new();
        for d in self.wifi_devices() {
            crate::dbus::call_simple(bus, NM, &d, WIRELESS, "RequestScan", Some((options.clone(),).to_variant()));
        }
    }

    /// Connect to a network; `callback(ok, error message)`.
    pub fn connect_ap(&self, entry: &AccessPoint, password: Option<&str>, callback: Option<Callback>) {
        let Some(bus) = self.bus.clone() else { return };
        let Some((dev, ap, _, rsn)) = entry.aps.iter().max_by_key(|t| t.2).cloned() else { return };
        let (dev_path, ap_path) = (ObjectPath::try_from(dev).unwrap(), ObjectPath::try_from(ap).unwrap());
        let finish = move |r: Result<Variant, glib::Error>| {
            let (ok, err) = match r {
                Ok(_) => (true, None),
                Err(e) => (false, Some(e.message().to_owned())),
            };
            if let Some(cb) = callback {
                cb(ok, err);
            }
        };
        if let (Some(known), None) = (&entry.known, password) {
            let conn = ObjectPath::try_from(known.clone()).unwrap();
            bus.call(Some(NM), NM_PATH, NM, "ActivateConnection", Some(&(conn, dev_path, ap_path).to_variant()), None,
                gio::DBusCallFlags::NONE, -1, gio::Cancellable::NONE, finish);
            return;
        }
        let mut settings: HashMap<String, HashMap<String, Variant>> = HashMap::new();
        settings.insert("connection".into(), HashMap::from([
            ("id".to_owned(), entry.ssid.to_variant()),
            ("type".to_owned(), "802-11-wireless".to_variant()),
        ]));
        settings.insert("802-11-wireless".into(), HashMap::from([
            ("ssid".to_owned(), entry.ssid.as_bytes().to_vec().to_variant()),
        ]));
        if let (true, Some(password)) = (entry.secure, password) {
            let key_mgmt = if rsn & AP_SEC_KEY_MGMT_SAE != 0 && rsn & AP_SEC_KEY_MGMT_PSK == 0 { "sae" } else { "wpa-psk" };
            settings.insert("802-11-wireless-security".into(), HashMap::from([
                ("key-mgmt".to_owned(), key_mgmt.to_variant()),
                ("psk".to_owned(), password.to_variant()),
            ]));
        }
        if let Some(known) = &entry.known {
            // Wrong saved password: replace it.
            crate::dbus::call_simple(&bus, NM, known, SETTINGS_CONN, "Delete", None);
        }
        bus.call(Some(NM), NM_PATH, NM, "AddAndActivateConnection", Some(&(settings, dev_path, ap_path).to_variant()), None,
            gio::DBusCallFlags::NONE, -1, gio::Cancellable::NONE, finish);
    }

    pub fn disconnect_wifi(&self) {
        let Some(bus) = &self.bus else { return };
        for d in self.wifi_devices() {
            let active: Option<ObjectPath> = self.prop(&d, DEVICE, "ActiveConnection");
            if active.is_some_and(|a| a.as_str() != "/") {
                crate::dbus::call_simple(bus, NM, &d, DEVICE, "Disconnect", None);
            }
        }
    }

    pub fn forget(&self, entry: &AccessPoint) {
        if let (Some(bus), Some(known)) = (&self.bus, &entry.known) {
            crate::dbus::call_simple(bus, NM, known, SETTINGS_CONN, "Delete", None);
        }
    }
}
