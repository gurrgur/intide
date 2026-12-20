//! BlueZ over D-Bus: adapter power/discovery, devices, pairing agent.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::rc::{Rc, Weak};

use gio::prelude::*;
use glib::Variant;
use intide_common::signal::Signal;

const BLUEZ: &str = "org.bluez";
const ADAPTER: &str = "org.bluez.Adapter1";
const DEVICE: &str = "org.bluez.Device1";
const BATTERY: &str = "org.bluez.Battery1";
const AGENT_PATH: &str = "/org/intide/bluetooth_agent";

const AGENT_XML: &str = r#"
<node><interface name="org.bluez.Agent1">
  <method name="Release"/>
  <method name="RequestPinCode"><arg type="o" direction="in"/><arg type="s" direction="out"/></method>
  <method name="DisplayPinCode"><arg type="o" direction="in"/><arg type="s" direction="in"/></method>
  <method name="RequestPasskey"><arg type="o" direction="in"/><arg type="u" direction="out"/></method>
  <method name="DisplayPasskey"><arg type="o" direction="in"/><arg type="u" direction="in"/><arg type="q" direction="in"/></method>
  <method name="RequestConfirmation"><arg type="o" direction="in"/><arg type="u" direction="in"/></method>
  <method name="RequestAuthorization"><arg type="o" direction="in"/></method>
  <method name="AuthorizeService"><arg type="o" direction="in"/><arg type="s" direction="in"/></method>
  <method name="Cancel"/>
</interface></node>
"#;

fn icon_for(kind: &str) -> &'static str {
    match kind {
        "audio-headset" => "audio-headset-symbolic",
        "audio-headphones" => "audio-headphones-symbolic",
        "audio-card" => "audio-speakers-symbolic",
        "input-mouse" => "input-mouse-symbolic",
        "input-keyboard" => "input-keyboard-symbolic",
        "input-gaming" => "input-gaming-symbolic",
        "input-tablet" => "input-tablet-symbolic",
        "phone" => "phone-symbolic",
        "computer" => "computer-symbolic",
        "video-display" => "video-display-symbolic",
        _ => "bluetooth-symbolic",
    }
}

type Props = HashMap<String, Variant>;

fn unbox(v: &Variant) -> Variant {
    v.as_variant().unwrap_or_else(|| v.clone())
}

#[derive(Clone, Debug)]
pub struct Device {
    pub path: String,
    props: Props,
}

impl Device {
    fn get<T: glib::variant::FromVariant>(&self, key: &str) -> Option<T> {
        self.props.get(key).and_then(|v| unbox(v).get())
    }

    pub fn name(&self) -> String {
        self.get::<String>("Alias")
            .or_else(|| self.get("Name"))
            .filter(|s| !s.is_empty())
            .or_else(|| self.get("Address"))
            .unwrap_or_else(|| "Device".into())
    }

    pub fn icon(&self) -> &'static str {
        icon_for(&self.get::<String>("Icon").unwrap_or_default())
    }

    pub fn paired(&self) -> bool {
        self.get("Paired").unwrap_or(false)
    }

    pub fn connected(&self) -> bool {
        self.get("Connected").unwrap_or(false)
    }

    pub fn battery(&self) -> Option<u8> {
        self.get("Percentage")
    }
}

/// A pairing agent request for the UI. `reply(accepted, value)` answers it.
pub struct AgentRequest {
    /// confirm | authorize | pin | passkey | display | cancel
    pub kind: &'static str,
    pub device: String,
    pub value: String,
    pub reply: Option<Rc<dyn Fn(bool, String)>>,
}

pub type Done = Box<dyn FnOnce(Option<String>)>;

pub struct Bluetooth {
    bus: Option<gio::DBusConnection>,
    objects: RefCell<BTreeMap<String, HashMap<String, Props>>>,
    subs: RefCell<Vec<gio::SignalSubscription>>,
    agent: RefCell<Option<gio::RegistrationId>>,
    emit_source: RefCell<Option<glib::SourceId>>,
    _watch: RefCell<Option<gio::WatcherId>>,
    pub busy: RefCell<HashSet<String>>,
    weak: RefCell<Weak<Bluetooth>>,
    pub changed: Signal,
    pub agent_request: Signal<AgentRequest>,
}

crate::singleton!(Bluetooth);

fn props_from(v: &Variant) -> Props {
    // a{sv}
    v.iter()
        .filter_map(|entry| {
            let k: String = entry.child_value(0).get()?;
            Some((k, entry.child_value(1)))
        })
        .collect()
}

fn ifaces_from(v: &Variant) -> HashMap<String, Props> {
    // a{sa{sv}}
    v.iter()
        .filter_map(|entry| {
            let k: String = entry.child_value(0).get()?;
            Some((k, props_from(&entry.child_value(1))))
        })
        .collect()
}

impl Bluetooth {
    fn new() -> Rc<Bluetooth> {
        let bus = crate::dbus::system();
        let bt = Rc::new(Bluetooth {
            bus: bus.clone(),
            objects: RefCell::new(BTreeMap::new()),
            subs: RefCell::new(Vec::new()),
            agent: RefCell::new(None),
            emit_source: RefCell::new(None),
            _watch: RefCell::new(None),
            busy: RefCell::new(HashSet::new()),
            weak: RefCell::new(Weak::new()),
            changed: Signal::new(),
            agent_request: Signal::new(),
        });
        *bt.weak.borrow_mut() = Rc::downgrade(&bt);
        if let Some(bus) = bus {
            let (w1, w2) = (Rc::downgrade(&bt), Rc::downgrade(&bt));
            let id = gio::bus_watch_name_on_connection(
                &bus,
                BLUEZ,
                gio::BusNameWatcherFlags::NONE,
                move |bus, _, _| {
                    if let Some(bt) = w1.upgrade() {
                        bt.appeared(&bus);
                    }
                },
                move |_, _| {
                    if let Some(bt) = w2.upgrade() {
                        bt.vanished();
                    }
                },
            );
            *bt._watch.borrow_mut() = Some(id);
        }
        bt
    }

    fn appeared(&self, bus: &gio::DBusConnection) {
        let subscribe = |iface: &str, member: &str, handler: fn(&Bluetooth, &str, &Variant)| {
            let weak = self.weak.borrow().clone();
            bus.subscribe_to_signal(Some(BLUEZ), Some(iface), Some(member), None, None, gio::DBusSignalFlags::NONE, move |s| {
                if let Some(bt) = weak.upgrade() {
                    handler(&bt, s.object_path, &s.parameters);
                }
            })
        };
        *self.subs.borrow_mut() = vec![
            subscribe("org.freedesktop.DBus.ObjectManager", "InterfacesAdded", Bluetooth::on_added),
            subscribe("org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", Bluetooth::on_removed),
            subscribe("org.freedesktop.DBus.Properties", "PropertiesChanged", Bluetooth::on_props),
        ];
        let weak = self.weak.borrow().clone();
        bus.call(Some(BLUEZ), "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", None, None,
            gio::DBusCallFlags::NONE, -1, gio::Cancellable::NONE, move |r| {
                let (Some(bt), Ok(reply)) = (weak.upgrade(), r) else { return };
                let objs = reply.child_value(0);
                let mut objects = BTreeMap::new();
                for entry in objs.iter() {
                    if let Some(path) = entry.child_value(0).str().map(str::to_owned) {
                        objects.insert(path, ifaces_from(&entry.child_value(1)));
                    }
                }
                *bt.objects.borrow_mut() = objects;
                bt.register_agent();
                bt.schedule_changed();
            });
    }

    fn vanished(&self) {
        self.objects.borrow_mut().clear();
        self.subs.borrow_mut().clear();
        self.schedule_changed();
    }

    fn on_added(&self, _: &str, params: &Variant) {
        let Some(path) = params.child_value(0).str().map(str::to_owned) else { return };
        let ifaces = ifaces_from(&params.child_value(1));
        self.objects.borrow_mut().entry(path).or_default().extend(ifaces);
        self.schedule_changed();
    }

    fn on_removed(&self, _: &str, params: &Variant) {
        let Some(path) = params.child_value(0).str().map(str::to_owned) else { return };
        let removed: Vec<String> = params.child_value(1).get().unwrap_or_default();
        let mut objects = self.objects.borrow_mut();
        if let Some(o) = objects.get_mut(&path) {
            for i in &removed {
                o.remove(i);
            }
            if o.is_empty() {
                objects.remove(&path);
            }
        }
        drop(objects);
        self.schedule_changed();
    }

    fn on_props(&self, path: &str, params: &Variant) {
        let Some(iface) = params.child_value(0).str().map(str::to_owned) else { return };
        let changed = props_from(&params.child_value(1));
        let mut objects = self.objects.borrow_mut();
        if let Some(props) = objects.get_mut(path).and_then(|o| o.get_mut(&iface)) {
            props.extend(changed);
            drop(objects);
            self.schedule_changed();
        }
    }

    fn schedule_changed(&self) {
        if self.emit_source.borrow().is_some() {
            return;
        }
        let weak = self.weak.borrow().clone();
        let id = glib::idle_add_local_once(move || {
            if let Some(bt) = weak.upgrade() {
                bt.emit_source.borrow_mut().take();
                bt.changed.notify();
            }
        });
        *self.emit_source.borrow_mut() = Some(id);
    }

    // ---- state ---------------------------------------------------------

    fn adapter(&self) -> Option<(String, Props)> {
        self.objects.borrow().iter().find_map(|(p, i)| i.get(ADAPTER).map(|a| (p.clone(), a.clone())))
    }

    fn adapter_bool(&self, key: &str) -> bool {
        self.adapter().and_then(|(_, a)| a.get(key).and_then(|v| unbox(v).get())).unwrap_or(false)
    }

    pub fn available(&self) -> bool {
        self.adapter().is_some()
    }

    pub fn powered(&self) -> bool {
        self.adapter_bool("Powered")
    }

    pub fn discovering(&self) -> bool {
        self.adapter_bool("Discovering")
    }

    pub fn devices(&self) -> Vec<Device> {
        let mut out: Vec<Device> = self
            .objects
            .borrow()
            .iter()
            .filter_map(|(p, i)| {
                let mut props = i.get(DEVICE)?.clone();
                if let Some(pct) = i.get(BATTERY).and_then(|b| b.get("Percentage")) {
                    props.insert("Percentage".into(), pct.clone());
                }
                Some(Device { path: p.clone(), props })
            })
            .collect();
        out.sort_by_key(|d| (!d.connected(), !d.paired(), d.name().to_lowercase()));
        out
    }

    // ---- control -------------------------------------------------------

    fn call(&self, path: &str, iface: &str, method: &str, args: Option<Variant>, done: Option<Done>) {
        let Some(bus) = &self.bus else { return };
        let method_name = method.to_owned();
        bus.call(Some(BLUEZ), path, iface, method, args.as_ref(), None, gio::DBusCallFlags::NONE, 60000, gio::Cancellable::NONE, move |r| {
            let err = r.err().map(|e| {
                eprintln!("intide: bluetooth {method_name}: {}", e.message());
                gio::DBusError::remote_error(&e).map(|s| s.to_string()).unwrap_or_else(|| e.message().to_owned())
            });
            if let Some(done) = done {
                done(err);
            }
        });
    }

    pub fn set_powered(&self, on: bool) {
        if let (Some((path, _)), Some(bus)) = (self.adapter(), &self.bus) {
            crate::dbus::set_prop(bus, BLUEZ, &path, ADAPTER, "Powered", on.to_variant());
        }
    }

    pub fn start_discovery(&self) {
        if let Some((path, _)) = self.adapter() {
            if !self.discovering() {
                self.call(&path, ADAPTER, "StartDiscovery", None, None);
            }
        }
    }

    pub fn stop_discovery(&self) {
        if let Some((path, _)) = self.adapter() {
            if self.discovering() {
                self.call(&path, ADAPTER, "StopDiscovery", None, None);
            }
        }
    }

    fn busy_done(&self, dev: &Device, done: Option<Done>) -> Done {
        self.busy.borrow_mut().insert(dev.path.clone());
        self.schedule_changed();
        let weak = self.weak.borrow().clone();
        let path = dev.path.clone();
        Box::new(move |err| {
            if let Some(bt) = weak.upgrade() {
                bt.busy.borrow_mut().remove(&path);
                bt.schedule_changed();
            }
            if let Some(done) = done {
                done(err);
            }
        })
    }

    pub fn connect_device(&self, dev: &Device, done: Option<Done>) {
        let finish = self.busy_done(dev, done);
        if dev.paired() {
            self.call(&dev.path, DEVICE, "Connect", None, Some(finish));
            return;
        }
        let weak = self.weak.borrow().clone();
        let path = dev.path.clone();
        self.call(&dev.path, DEVICE, "Pair", None, Some(Box::new(move |err| {
            if err.is_some() {
                finish(err);
                return;
            }
            let Some(bt) = weak.upgrade() else { return finish(None) };
            bt.call(&path, "org.freedesktop.DBus.Properties", "Set", Some((DEVICE, "Trusted", true.to_variant()).to_variant()), None);
            bt.call(&path, DEVICE, "Connect", None, Some(finish));
        })));
    }

    pub fn disconnect_device(&self, dev: &Device, done: Option<Done>) {
        let finish = self.busy_done(dev, done);
        self.call(&dev.path, DEVICE, "Disconnect", None, Some(finish));
    }

    pub fn remove_device(&self, dev: &Device) {
        if let Some((path, _)) = self.adapter() {
            let object = glib::variant::ObjectPath::try_from(dev.path.clone()).ok();
            if let Some(object) = object {
                self.call(&path, ADAPTER, "RemoveDevice", Some((object,).to_variant()), None);
            }
        }
    }

    // ---- pairing agent ---------------------------------------------------

    fn register_agent(&self) {
        if self.agent.borrow().is_some() {
            return;
        }
        let Some(bus) = &self.bus else { return };
        let info = match gio::DBusNodeInfo::for_xml(AGENT_XML) {
            Ok(i) => i,
            Err(e) => return eprintln!("intide: bluetooth agent: {}", e.message()),
        };
        let Some(iface) = info.interfaces().first().cloned() else { return };
        let weak = self.weak.borrow().clone();
        let registration = bus
            .register_object(AGENT_PATH, &iface)
            .method_call(move |_, _, _, _, method, params, inv| {
                match weak.upgrade() {
                    Some(bt) => bt.agent_call(method, &params, inv),
                    None => inv.return_dbus_error("org.bluez.Error.Rejected", "Agent gone"),
                }
            })
            .build();
        match registration {
            Ok(id) => *self.agent.borrow_mut() = Some(id),
            Err(e) => return eprintln!("intide: bluetooth agent: {}", e.message()),
        }
        let weak = self.weak.borrow().clone();
        let agent = glib::variant::ObjectPath::try_from(AGENT_PATH).unwrap();
        self.call("/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", Some((agent.clone(), "KeyboardDisplay").to_variant()),
            Some(Box::new(move |err| {
                if err.is_none() {
                    if let Some(bt) = weak.upgrade() {
                        bt.call("/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", Some((agent,).to_variant()), None);
                    }
                }
            })));
    }

    fn device_name(&self, path: &str) -> String {
        let props = self.objects.borrow().get(path).and_then(|o| o.get(DEVICE)).cloned().unwrap_or_default();
        Device { path: path.to_owned(), props }.name()
    }

    fn agent_call(&self, method: &str, params: &Variant, inv: gio::DBusMethodInvocation) {
        let reject = |inv: gio::DBusMethodInvocation| inv.return_dbus_error("org.bluez.Error.Rejected", "Rejected by user");
        if method == "Release" || method == "Cancel" {
            inv.return_value(None);
            if method == "Cancel" {
                self.agent_request.emit(&AgentRequest { kind: "cancel", device: String::new(), value: String::new(), reply: None });
            }
            return;
        }
        let name = params.try_child_value(0).and_then(|v| v.str().map(|p| self.device_name(p))).unwrap_or_default();
        let inv = Rc::new(RefCell::new(Some(inv)));
        let take = {
            let inv = inv.clone();
            move || inv.borrow_mut().take()
        };
        let emit = |kind: &'static str, value: String, reply: Option<Rc<dyn Fn(bool, String)>>| {
            self.agent_request.emit(&AgentRequest { kind, device: name.clone(), value, reply });
        };
        match method {
            "RequestConfirmation" => {
                let code = format!("{:06}", params.child_value(1).get::<u32>().unwrap_or(0));
                let take = take.clone();
                emit("confirm", code, Some(Rc::new(move |ok, _| {
                    if let Some(inv) = take() {
                        if ok { inv.return_value(None) } else { reject(inv) }
                    }
                })));
            }
            "RequestAuthorization" | "AuthorizeService" => {
                let take = take.clone();
                emit("authorize", String::new(), Some(Rc::new(move |ok, _| {
                    if let Some(inv) = take() {
                        if ok { inv.return_value(None) } else { reject(inv) }
                    }
                })));
            }
            "RequestPinCode" => {
                let take = take.clone();
                emit("pin", String::new(), Some(Rc::new(move |ok, value| {
                    if let Some(inv) = take() {
                        if ok { inv.return_value(Some(&(value,).to_variant())) } else { reject(inv) }
                    }
                })));
            }
            "RequestPasskey" => {
                let take = take.clone();
                emit("passkey", String::new(), Some(Rc::new(move |ok, value| {
                    if let Some(inv) = take() {
                        if ok { inv.return_value(Some(&(value.trim().parse::<u32>().unwrap_or(0),).to_variant())) } else { reject(inv) }
                    }
                })));
            }
            "DisplayPinCode" | "DisplayPasskey" => {
                let code = if method == "DisplayPinCode" {
                    params.child_value(1).get::<String>().unwrap_or_default()
                } else {
                    format!("{:06}", params.child_value(1).get::<u32>().unwrap_or(0))
                };
                emit("display", code, None);
                if let Some(inv) = take() {
                    inv.return_value(None);
                }
            }
            _ => {
                if let Some(inv) = take() {
                    reject(inv);
                }
            }
        }
    }
}
