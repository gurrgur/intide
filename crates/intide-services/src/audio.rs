//! Audio devices and volume through WirePlumber (the same API GNOME-like
//! shells use): default sink/source, per-device and per-app volume.
//!
//! WirePlumber has no maintained Rust bindings; this uses its C API for the
//! few calls needed and drives its GObjects (signals, action signals) through
//! glib.

use std::cell::{Cell, RefCell};
use std::collections::BTreeMap;
use std::ffi::{CStr, CString, c_char, c_void};
use std::rc::{Rc, Weak};
use std::time::Duration;

use glib::prelude::*;
use glib::translate::*;
use glib::Variant;
use intide_common::signal::Signal;

pub const SINK: &str = "Audio/Sink";
pub const SOURCE: &str = "Audio/Source";
pub const STREAM_OUT: &str = "Stream/Output/Audio";

mod ffi {
    use super::*;
    pub type GAsyncReadyCallback =
        Option<unsafe extern "C" fn(*mut glib::gobject_ffi::GObject, *mut gio::ffi::GAsyncResult, *mut c_void)>;

    #[link(name = "wireplumber-0.5")]
    unsafe extern "C" {
        pub fn wp_init(flags: u32);
        pub fn wp_core_new(context: *mut glib::ffi::GMainContext, conf: *mut c_void, properties: *mut c_void) -> *mut glib::gobject_ffi::GObject;
        pub fn wp_core_connect(core: *mut glib::gobject_ffi::GObject) -> glib::ffi::gboolean;
        pub fn wp_core_load_component(
            core: *mut glib::gobject_ffi::GObject,
            component: *const c_char,
            type_: *const c_char,
            args: *mut c_void,
            provides: *const c_char,
            cancellable: *mut gio::ffi::GCancellable,
            callback: GAsyncReadyCallback,
            data: *mut c_void,
        );
        pub fn wp_core_load_component_finish(core: *mut glib::gobject_ffi::GObject, res: *mut gio::ffi::GAsyncResult, error: *mut *mut glib::ffi::GError) -> glib::ffi::gboolean;
        pub fn wp_plugin_find(core: *mut glib::gobject_ffi::GObject, name: *const c_char) -> *mut glib::gobject_ffi::GObject;
        pub fn wp_object_activate(object: *mut glib::gobject_ffi::GObject, features: u32, cancellable: *mut gio::ffi::GCancellable, callback: GAsyncReadyCallback, data: *mut c_void);
        pub fn wp_object_activate_finish(object: *mut glib::gobject_ffi::GObject, res: *mut gio::ffi::GAsyncResult, error: *mut *mut glib::ffi::GError) -> glib::ffi::gboolean;
        pub fn wp_object_manager_new() -> *mut glib::gobject_ffi::GObject;
        pub fn wp_object_manager_add_interest_full(om: *mut glib::gobject_ffi::GObject, interest: *mut c_void);
        pub fn wp_object_interest_new_type(gtype: glib::ffi::GType) -> *mut c_void;
        pub fn wp_node_get_type() -> glib::ffi::GType;
        pub fn wp_object_manager_request_object_features(om: *mut glib::gobject_ffi::GObject, gtype: glib::ffi::GType, features: u32);
        pub fn wp_core_install_object_manager(core: *mut glib::gobject_ffi::GObject, om: *mut glib::gobject_ffi::GObject);
        pub fn wp_pipewire_object_get_property(object: *mut glib::gobject_ffi::GObject, key: *const c_char) -> *const c_char;
        pub fn wp_proxy_get_bound_id(proxy: *mut glib::gobject_ffi::GObject) -> u32;
    }
}

const WP_INIT_ALL: u32 = 0xf;
const WP_PLUGIN_FEATURE_ENABLED: u32 = 1;
const WP_OBJECT_FEATURES_ALL: u32 = 0xffff_ffff;
const MODULES: &[&str] = &["libwireplumber-module-default-nodes-api", "libwireplumber-module-mixer-api"];

#[derive(Clone, Debug, PartialEq)]
pub struct Node {
    pub id: u32,
    pub name: String,
    pub description: String,
    pub media_class: String,
    pub app_name: String,
    pub icon: String,
    pub volume: f64,
    pub mute: bool,
}

pub struct Audio {
    core: Option<glib::Object>,
    mixer: RefCell<Option<glib::Object>>,
    defaults: RefCell<Option<glib::Object>>,
    om: RefCell<Option<glib::Object>>,
    objects: RefCell<Vec<glib::Object>>,
    nodes: RefCell<BTreeMap<u32, Node>>,
    ready: Cell<bool>,
    pending: Cell<usize>,
    emit_source: RefCell<Option<glib::SourceId>>,
    weak: RefCell<Weak<Audio>>,
    pub changed: Signal,
}

crate::singleton!(Audio);

struct Pending {
    audio: Weak<Audio>,
    module: String,
}

unsafe extern "C" fn on_loaded(source: *mut glib::gobject_ffi::GObject, res: *mut gio::ffi::GAsyncResult, data: *mut c_void) {
    let pending = unsafe { Box::from_raw(data as *mut Pending) };
    let mut error = std::ptr::null_mut();
    unsafe { ffi::wp_core_load_component_finish(source, res, &mut error) };
    if !error.is_null() {
        let e: glib::Error = unsafe { from_glib_full(error) };
        if !e.message().contains("already") {
            eprintln!("intide: audio: {}: {}", pending.module, e.message());
        }
    }
    let Some(audio) = pending.audio.upgrade() else { return };
    let name = CString::new(pending.module.trim_start_matches("libwireplumber-module-")).unwrap();
    let plugin = unsafe { ffi::wp_plugin_find(source, name.as_ptr()) };
    if plugin.is_null() {
        audio.activated();
        return;
    }
    let data = Box::into_raw(Box::new(pending.audio.clone())) as *mut c_void;
    unsafe {
        ffi::wp_object_activate(plugin, WP_PLUGIN_FEATURE_ENABLED, std::ptr::null_mut(), Some(on_activated), data);
        glib::gobject_ffi::g_object_unref(plugin);
    }
}

unsafe extern "C" fn on_activated(source: *mut glib::gobject_ffi::GObject, res: *mut gio::ffi::GAsyncResult, data: *mut c_void) {
    let audio = unsafe { Box::from_raw(data as *mut Weak<Audio>) };
    let mut error = std::ptr::null_mut();
    unsafe { ffi::wp_object_activate_finish(source, res, &mut error) };
    if !error.is_null() {
        let e: glib::Error = unsafe { from_glib_full(error) };
        eprintln!("intide: audio: {}", e.message());
    }
    if let Some(audio) = audio.upgrade() {
        audio.activated();
    }
}

fn pw_prop(obj: &glib::Object, key: &str) -> Option<String> {
    let key = CString::new(key).ok()?;
    let p = unsafe { ffi::wp_pipewire_object_get_property(obj.as_ptr(), key.as_ptr()) };
    if p.is_null() {
        return None;
    }
    Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()).filter(|s| !s.is_empty())
}

impl Audio {
    fn new() -> Rc<Audio> {
        let core = unsafe {
            ffi::wp_init(WP_INIT_ALL);
            let ptr = ffi::wp_core_new(std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut());
            (!ptr.is_null()).then(|| from_glib_full::<_, glib::Object>(ptr))
        };
        let audio = Rc::new(Audio {
            core,
            mixer: RefCell::new(None),
            defaults: RefCell::new(None),
            om: RefCell::new(None),
            objects: RefCell::new(Vec::new()),
            nodes: RefCell::new(BTreeMap::new()),
            ready: Cell::new(false),
            pending: Cell::new(0),
            emit_source: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            changed: Signal::new(),
        });
        *audio.weak.borrow_mut() = Rc::downgrade(&audio);
        if let Some(core) = &audio.core {
            let weak = Rc::downgrade(&audio);
            core.connect_local("connected", true, move |_| {
                if let Some(a) = weak.upgrade() {
                    a.connected();
                }
                None
            });
            let weak = Rc::downgrade(&audio);
            core.connect_local("disconnected", false, move |_| {
                if let Some(a) = weak.upgrade() {
                    a.disconnected();
                }
                None
            });
            unsafe { ffi::wp_core_connect(core.as_ptr()) };
        }
        audio
    }

    fn connected(&self) {
        let Some(core) = &self.core else { return };
        self.pending.set(MODULES.len());
        for module in MODULES {
            let c = CString::new(*module).unwrap();
            let data = Box::into_raw(Box::new(Pending { audio: self.weak.borrow().clone(), module: module.to_string() })) as *mut c_void;
            unsafe {
                ffi::wp_core_load_component(core.as_ptr(), c.as_ptr(), c"module".as_ptr(), std::ptr::null_mut(),
                    std::ptr::null(), std::ptr::null_mut(), Some(on_loaded), data);
            }
        }
    }

    fn disconnected(&self) {
        self.ready.set(false);
        self.nodes.borrow_mut().clear();
        self.objects.borrow_mut().clear();
        self.om.borrow_mut().take();
        self.schedule_emit();
        let core = self.core.clone();
        glib::timeout_add_seconds_local_once(2, move || {
            if let Some(core) = core {
                unsafe { ffi::wp_core_connect(core.as_ptr()) };
            }
        });
    }

    fn find_plugin(&self, name: &str) -> Option<glib::Object> {
        let core = self.core.as_ref()?;
        let c = CString::new(name).ok()?;
        let ptr = unsafe { ffi::wp_plugin_find(core.as_ptr(), c.as_ptr()) };
        (!ptr.is_null()).then(|| unsafe { from_glib_full(ptr) })
    }

    fn activated(&self) {
        let left = self.pending.get().saturating_sub(1);
        self.pending.set(left);
        if left > 0 {
            return;
        }
        let Some(core) = &self.core else { return };
        let mixer = self.find_plugin("mixer-api");
        let defaults = self.find_plugin("default-nodes-api");
        if let Some(m) = &mixer {
            // Cubic volume scale, like pavucontrol/GNOME (an enum property; value 1).
            if let Some(pspec) = m.find_property("scale") {
                let mut value = glib::Value::from_type(pspec.value_type());
                unsafe { glib::gobject_ffi::g_value_set_enum(value.to_glib_none_mut().0, 1) };
                m.set_property_from_value("scale", &value);
            }
            let weak = self.weak.borrow().clone();
            m.connect_local("changed", false, move |_| {
                if let Some(a) = weak.upgrade() {
                    a.refresh();
                }
                None
            });
        }
        if let Some(d) = &defaults {
            let weak = self.weak.borrow().clone();
            d.connect_local("changed", false, move |_| {
                if let Some(a) = weak.upgrade() {
                    a.refresh();
                }
                None
            });
        }
        *self.mixer.borrow_mut() = mixer;
        *self.defaults.borrow_mut() = defaults;
        let om: glib::Object = unsafe { from_glib_full(ffi::wp_object_manager_new()) };
        unsafe {
            let node_type = ffi::wp_node_get_type();
            ffi::wp_object_manager_add_interest_full(om.as_ptr(), ffi::wp_object_interest_new_type(node_type));
            ffi::wp_object_manager_request_object_features(om.as_ptr(), node_type, WP_OBJECT_FEATURES_ALL);
        }
        let weak = self.weak.borrow().clone();
        om.connect_local("object-added", false, move |args| {
            if let (Some(a), Ok(obj)) = (weak.upgrade(), args[1].get::<glib::Object>()) {
                a.objects.borrow_mut().push(obj);
                a.refresh();
            }
            None
        });
        let weak = self.weak.borrow().clone();
        om.connect_local("object-removed", false, move |args| {
            if let (Some(a), Ok(obj)) = (weak.upgrade(), args[1].get::<glib::Object>()) {
                a.objects.borrow_mut().retain(|o| o != &obj);
                a.refresh();
            }
            None
        });
        let weak = self.weak.borrow().clone();
        om.connect_local("installed", false, move |_| {
            if let Some(a) = weak.upgrade() {
                a.ready.set(true);
                a.refresh();
            }
            None
        });
        unsafe { ffi::wp_core_install_object_manager(core.as_ptr(), om.as_ptr()) };
        *self.om.borrow_mut() = Some(om);
    }

    fn read_volume(&self, id: u32) -> (f64, bool) {
        let Some(mixer) = self.mixer.borrow().clone() else { return (1.0, false) };
        let v: Option<Variant> = mixer.emit_by_name("get-volume", &[&id]);
        let Some(v) = v else { return (1.0, false) };
        let d = glib::VariantDict::new(Some(&v));
        let volume = d.lookup::<f64>("volume").ok().flatten().unwrap_or(1.0);
        let mute = d.lookup::<bool>("mute").ok().flatten().unwrap_or(false);
        (volume, mute)
    }

    fn refresh(&self) {
        if self.om.borrow().is_none() || !self.ready.get() {
            return;
        }
        let objects = self.objects.borrow().clone();
        let mut nodes = BTreeMap::new();
        for n in &objects {
            let class = pw_prop(n, "media.class").unwrap_or_default();
            if class != SINK && class != SOURCE && class != STREAM_OUT {
                continue;
            }
            let id = unsafe { ffi::wp_proxy_get_bound_id(n.as_ptr()) };
            let (volume, mute) = self.read_volume(id);
            nodes.insert(id, Node {
                id,
                name: pw_prop(n, "node.name").unwrap_or_default(),
                description: pw_prop(n, "node.description")
                    .or_else(|| pw_prop(n, "node.nick"))
                    .or_else(|| pw_prop(n, "node.name"))
                    .unwrap_or_else(|| "Unknown".into()),
                media_class: class,
                app_name: pw_prop(n, "application.name").or_else(|| pw_prop(n, "media.name")).unwrap_or_default(),
                icon: pw_prop(n, "application.icon-name").or_else(|| pw_prop(n, "application.process.binary")).unwrap_or_default(),
                volume,
                mute,
            });
        }
        *self.nodes.borrow_mut() = nodes;
        self.schedule_emit();
    }

    fn schedule_emit(&self) {
        if self.emit_source.borrow().is_some() {
            return;
        }
        let weak = self.weak.borrow().clone();
        let id = glib::idle_add_local_once(move || {
            if let Some(a) = weak.upgrade() {
                a.emit_source.borrow_mut().take();
                a.changed.notify();
            }
        });
        *self.emit_source.borrow_mut() = Some(id);
    }

    pub fn ready(&self) -> bool {
        self.ready.get()
    }

    pub fn nodes(&self) -> Vec<Node> {
        self.nodes.borrow().values().cloned().collect()
    }

    pub fn default_id(&self, media_class: &str) -> Option<u32> {
        let defaults = self.defaults.borrow().clone()?;
        let id: u32 = defaults.emit_by_name("get-default-node", &[&media_class]);
        (id != 0 && id != u32::MAX).then_some(id)
    }

    pub fn default(&self, media_class: &str) -> Option<Node> {
        let id = self.default_id(media_class)?;
        self.nodes.borrow().get(&id).cloned()
    }

    pub fn devices(&self, media_class: &str) -> Vec<Node> {
        let mut out: Vec<Node> = self.nodes.borrow().values().filter(|n| n.media_class == media_class).cloned().collect();
        out.sort_by_key(|n| n.description.to_lowercase());
        out
    }

    pub fn streams(&self) -> Vec<Node> {
        self.nodes.borrow().values().filter(|n| n.media_class == STREAM_OUT).cloned().collect()
    }

    pub fn set_volume(&self, id: u32, volume: f64, mute: Option<bool>) {
        let Some(mixer) = self.mixer.borrow().clone() else { return };
        let d = glib::VariantDict::new(None);
        d.insert("volume", volume.clamp(0.0, 1.5));
        if let Some(m) = mute {
            d.insert("mute", m);
        }
        let _: bool = mixer.emit_by_name("set-volume", &[&id, &d.end()]);
    }

    pub fn set_mute(&self, id: u32, mute: bool) {
        let Some(mixer) = self.mixer.borrow().clone() else { return };
        let d = glib::VariantDict::new(None);
        d.insert("mute", mute);
        let _: bool = mixer.emit_by_name("set-volume", &[&id, &d.end()]);
    }

    pub fn set_default(&self, node: &Node) {
        if let Some(defaults) = self.defaults.borrow().clone() {
            let _: bool = defaults.emit_by_name("set-default-configured-node-name", &[&node.media_class, &node.name]);
        }
    }

    pub fn step_default(&self, delta: f64, media_class: &str) {
        if let Some(n) = self.default(media_class) {
            self.set_volume(n.id, (n.volume + delta).clamp(0.0, 1.0), Some(false));
        }
    }

    pub fn toggle_mute(&self, media_class: &str) {
        if let Some(n) = self.default(media_class) {
            self.set_mute(n.id, !n.mute);
        }
    }
}

pub fn volume_icon(node: Option<&Node>) -> &'static str {
    match node {
        None => "audio-volume-muted-symbolic",
        Some(n) if n.mute || n.volume <= 0.001 => "audio-volume-muted-symbolic",
        Some(n) if n.volume < 0.34 => "audio-volume-low-symbolic",
        Some(n) if n.volume < 0.67 => "audio-volume-medium-symbolic",
        Some(_) => "audio-volume-high-symbolic",
    }
}

#[allow(dead_code)]
const _UNUSED: Duration = Duration::ZERO;
