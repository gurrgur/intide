//! System tray: StatusNotifierItem watcher + host, with an overflow popover.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::rc::{Rc, Weak};
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, gdk_pixbuf, gio, glib, graphene, gsk};
use intide_common::config::Config;
use intide_common::signal::Signal;

use crate::dbusmenu::DBusMenu;
use crate::surface::clear;

const WATCHER_XML: &str = r#"
<node><interface name="org.kde.StatusNotifierWatcher">
  <method name="RegisterStatusNotifierItem"><arg type="s" direction="in"/></method>
  <method name="RegisterStatusNotifierHost"><arg type="s" direction="in"/></method>
  <property name="RegisteredStatusNotifierItems" type="as" access="read"/>
  <property name="IsStatusNotifierHostRegistered" type="b" access="read"/>
  <property name="ProtocolVersion" type="i" access="read"/>
  <signal name="StatusNotifierItemRegistered"><arg type="s"/></signal>
  <signal name="StatusNotifierItemUnregistered"><arg type="s"/></signal>
  <signal name="StatusNotifierHostRegistered"/>
</interface></node>
"#;
const WATCHER: &str = "org.kde.StatusNotifierWatcher";
const WATCHER_PATH: &str = "/StatusNotifierWatcher";
const ITEM_IFACE: &str = "org.kde.StatusNotifierItem";

/// Our own StatusNotifierWatcher (or a host of an existing one).
pub struct Watcher {
    bus: gio::DBusConnection,
    pub items: RefCell<Vec<String>>,
    watches: RefCell<HashMap<String, gio::WatcherId>>,
    registration: RefCell<Option<gio::RegistrationId>>,
    owning: std::cell::Cell<bool>,
    host_subs: RefCell<Vec<gio::SignalSubscription>>,
    _owner: RefCell<Option<gio::OwnerId>>,
    weak: RefCell<Weak<Watcher>>,
    pub item_added: Signal<String>,
    pub item_removed: Signal<String>,
}

thread_local! {
    static WATCHER_INSTANCE: RefCell<Option<Rc<Watcher>>> = const { RefCell::new(None) };
    static MODEL: RefCell<Option<Rc<TrayModel>>> = const { RefCell::new(None) };
}

impl Watcher {
    pub fn get() -> Option<Rc<Watcher>> {
        if let Some(w) = WATCHER_INSTANCE.with(|c| c.borrow().clone()) {
            return Some(w);
        }
        let bus = gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE).ok()?;
        let w = Rc::new(Watcher {
            bus: bus.clone(),
            items: RefCell::new(Vec::new()),
            watches: RefCell::new(HashMap::new()),
            registration: RefCell::new(None),
            owning: std::cell::Cell::new(false),
            host_subs: RefCell::new(Vec::new()),
            _owner: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            item_added: Signal::new(),
            item_removed: Signal::new(),
        });
        *w.weak.borrow_mut() = Rc::downgrade(&w);
        WATCHER_INSTANCE.with(|c| *c.borrow_mut() = Some(w.clone()));
        let (w1, w2) = (Rc::downgrade(&w), Rc::downgrade(&w));
        let id = gio::bus_own_name_on_connection(&bus, WATCHER, gio::BusNameOwnerFlags::NONE,
            move |bus, _| {
                if let Some(w) = w1.upgrade() {
                    w.acquired(&bus);
                }
            },
            move |bus, _| {
                if let Some(w) = w2.upgrade() {
                    w.lost(&bus);
                }
            });
        *w._owner.borrow_mut() = Some(id);
        Some(w)
    }

    fn acquired(&self, bus: &gio::DBusConnection) {
        self.owning.set(true);
        let info = gio::DBusNodeInfo::for_xml(WATCHER_XML).expect("watcher interface");
        let iface = info.interfaces()[0].clone();
        let (w1, w2) = (self.weak.borrow().clone(), self.weak.borrow().clone());
        let reg = bus
            .register_object(WATCHER_PATH, &iface)
            .method_call(move |_, sender, _, _, method, params, inv| {
                let Some(w) = w1.upgrade() else { return inv.return_value(None) };
                match method {
                    "RegisterStatusNotifierItem" => {
                        let arg: String = params.child_value(0).get().unwrap_or_default();
                        let sender = sender.unwrap_or_default().to_owned();
                        // Items pass either a bus name or an object path.
                        let (item, owner) = if arg.starts_with('/') {
                            (format!("{sender}{arg}"), sender)
                        } else {
                            (format!("{arg}/StatusNotifierItem"), arg)
                        };
                        w.add(&item, Some(&owner), true);
                        inv.return_value(None);
                    }
                    "RegisterStatusNotifierHost" => inv.return_value(None),
                    _ => inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method),
                }
            })
            .property(move |_, _, _, _, prop| {
                let items = w2.upgrade().map(|w| w.items.borrow().clone()).unwrap_or_default();
                match prop {
                    "RegisteredStatusNotifierItems" => items.to_variant(),
                    "IsStatusNotifierHostRegistered" => true.to_variant(),
                    _ => 0i32.to_variant(),
                }
            })
            .build();
        match reg {
            Ok(id) => *self.registration.borrow_mut() = Some(id),
            Err(e) => eprintln!("intide: tray watcher: {}", e.message()),
        }
        let _ = bus.emit_signal(None, WATCHER_PATH, WATCHER, "StatusNotifierHostRegistered", None);
    }

    /// Someone else is the watcher: be a host for it instead.
    fn lost(&self, bus: &gio::DBusConnection) {
        if let Some(id) = self.registration.borrow_mut().take() {
            let _ = bus.unregister_object(id);
        }
        self.owning.set(false);
        let sub = |member: &str, added: bool| {
            let weak = self.weak.borrow().clone();
            bus.subscribe_to_signal(Some(WATCHER), Some(WATCHER), Some(member), Some(WATCHER_PATH), None, gio::DBusSignalFlags::NONE, move |s| {
                let (Some(w), Some(item)) = (weak.upgrade(), s.parameters.child_value(0).get::<String>()) else { return };
                if added { w.add(&item, None, false) } else { w.remove(&item, false) }
            })
        };
        *self.host_subs.borrow_mut() = vec![sub("StatusNotifierItemRegistered", true), sub("StatusNotifierItemUnregistered", false)];
        let host = format!("org.kde.StatusNotifierHost-intide-{}", glib::random_int());
        let result = bus
            .call_sync(Some(WATCHER), WATCHER_PATH, WATCHER, "RegisterStatusNotifierHost", Some(&(host,).to_variant()), None, gio::DBusCallFlags::NONE, 1000, gio::Cancellable::NONE)
            .and_then(|_| bus.call_sync(Some(WATCHER), WATCHER_PATH, "org.freedesktop.DBus.Properties", "Get",
                Some(&(WATCHER, "RegisteredStatusNotifierItems").to_variant()), None, gio::DBusCallFlags::NONE, 1000, gio::Cancellable::NONE));
        match result {
            Ok(reply) => {
                let items: Vec<String> = reply.child_value(0).as_variant().and_then(|v| v.get()).unwrap_or_default();
                for item in items {
                    self.add(&item, None, false);
                }
            }
            Err(e) => eprintln!("intide: tray host: {}", e.message()),
        }
    }

    fn add(&self, item: &str, owner: Option<&str>, announce: bool) {
        if self.items.borrow().iter().any(|i| i == item) {
            return;
        }
        self.items.borrow_mut().push(item.to_owned());
        let name = owner.map(str::to_owned).unwrap_or_else(|| item.split('/').next().unwrap_or(item).to_owned());
        if self.owning.get() {
            let weak = self.weak.borrow().clone();
            let item_owned = item.to_owned();
            let id = gio::bus_watch_name_on_connection(&self.bus, &name, gio::BusNameWatcherFlags::NONE, |_, _, _| {}, move |_, _| {
                if let Some(w) = weak.upgrade() {
                    w.remove(&item_owned, true);
                }
            });
            self.watches.borrow_mut().insert(item.to_owned(), id);
            if announce {
                let _ = self.bus.emit_signal(None, WATCHER_PATH, WATCHER, "StatusNotifierItemRegistered", Some(&(item,).to_variant()));
            }
        }
        self.item_added.emit(&item.to_owned());
    }

    fn remove(&self, item: &str, announce: bool) {
        let present = {
            let mut items = self.items.borrow_mut();
            let before = items.len();
            items.retain(|i| i != item);
            before != items.len()
        };
        if !present {
            return;
        }
        if let Some(id) = self.watches.borrow_mut().remove(item) {
            gio::bus_unwatch_name(id);
        }
        if announce && self.owning.get() {
            let _ = self.bus.emit_signal(None, WATCHER_PATH, WATCHER, "StatusNotifierItemUnregistered", Some(&(item,).to_variant()));
        }
        self.item_removed.emit(&item.to_owned());
    }
}

fn split(item: &str) -> (String, String) {
    match item.find('/') {
        Some(i) if i > 0 => (item[..i].to_owned(), item[i..].to_owned()),
        _ => (item.to_owned(), "/StatusNotifierItem".to_owned()),
    }
}

/// Inverts an icon (premultiplied RGBA) drawn only in near-black on a dark
/// taskbar, or only in near-white on a light one. Returns whether it did.
fn invert_if_illegible(pixels: &mut [u8], dark_taskbar: bool) -> bool {
    // Fainter pixels are soft edges and shadows; their color is imprecise.
    const MIN_ALPHA: u8 = 64;
    // How far from pure black or white, and from gray, a color may be.
    const MAX_DISTANCE: u32 = 0x60;
    const MAX_CHROMA: u32 = 0x20;
    let mut visible = false;
    for p in pixels.chunks_exact(4).filter(|p| p[3] >= MIN_ALPHA) {
        visible = true;
        let channel = |c: u8| (u32::from(c) * 255 / u32::from(p[3])).min(255);
        let (r, g, b) = (channel(p[0]), channel(p[1]), channel(p[2]));
        let (min, max) = (r.min(g).min(b), r.max(g).max(b));
        let distance = if dark_taskbar { max } else { 255 - min };
        if distance > MAX_DISTANCE || max - min > MAX_CHROMA {
            return false;
        }
    }
    if visible {
        for p in pixels.chunks_exact_mut(4) {
            let alpha = p[3];
            for c in &mut p[..3] {
                *c = alpha.saturating_sub(*c);
            }
        }
    }
    visible
}

/// Apps pick black or white tray icons by the app color scheme, which differs
/// from the taskbar's with "Dark taskbar and Start" in light mode. Returns a
/// legible version of such an icon, or the icon itself if it needs none.
fn legible(icon: gdk::Paintable, size: i32, dark_taskbar: bool) -> gdk::Paintable {
    // GTK already draws symbolic icons in the text color.
    if icon.downcast_ref::<gtk::IconPaintable>().is_some_and(|i| i.is_symbolic()) {
        return icon;
    }
    // Keep the aspect ratio, as GtkImage does.
    let ratio = Some(icon.intrinsic_aspect_ratio()).filter(|r| *r > 0.0).unwrap_or(1.0);
    let side = f64::from(size);
    let (w, h) = if ratio >= 1.0 { (side, side / ratio) } else { (side * ratio, side) };
    let snapshot = gtk::Snapshot::new();
    snapshot.translate(&graphene::Point::new(((side - w) / 2.0) as f32, ((side - h) / 2.0) as f32));
    icon.snapshot(&snapshot, w, h);
    let Some(node) = snapshot.to_node() else { return icon };
    let renderer = gsk::CairoRenderer::new();
    if renderer.realize(None::<&gdk::Surface>).is_err() {
        return icon;
    }
    let texture = renderer.render_texture(&node, Some(&graphene::Rect::new(0.0, 0.0, size as f32, size as f32)));
    renderer.unrealize();
    let format = gdk::MemoryFormat::R8g8b8a8Premultiplied;
    let mut downloader = gdk::TextureDownloader::new(&texture);
    downloader.set_format(format);
    let (bytes, stride) = downloader.download_bytes();
    let mut pixels = bytes.to_vec();
    if !invert_if_illegible(&mut pixels, dark_taskbar) {
        return icon;
    }
    gdk::MemoryTexture::new(size, size, format, &glib::Bytes::from_owned(pixels), stride).upcast()
}

/// Client-side state of one SNI item, shared by all taskbars.
pub struct TrayItem {
    pub item: String,
    pub name: String,
    pub path: String,
    bus: gio::DBusConnection,
    props: RefCell<HashMap<String, glib::Variant>>,
    pub menu: RefCell<Option<Rc<DBusMenu>>>,
    _sub: RefCell<Option<gio::SignalSubscription>>,
    refresh_source: RefCell<Option<glib::SourceId>>,
    weak: RefCell<Weak<TrayItem>>,
    pub changed: Signal,
}

impl TrayItem {
    fn new(bus: &gio::DBusConnection, item: &str) -> Rc<TrayItem> {
        let (name, path) = split(item);
        let ti = Rc::new(TrayItem {
            item: item.to_owned(),
            name: name.clone(),
            path: path.clone(),
            bus: bus.clone(),
            props: RefCell::new(HashMap::new()),
            menu: RefCell::new(None),
            _sub: RefCell::new(None),
            refresh_source: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            changed: Signal::new(),
        });
        *ti.weak.borrow_mut() = Rc::downgrade(&ti);
        let weak = Rc::downgrade(&ti);
        let sub = bus.subscribe_to_signal(Some(&name), Some(ITEM_IFACE), None, Some(&path), None, gio::DBusSignalFlags::NONE, move |_| {
            let Some(t) = weak.upgrade() else { return };
            if t.refresh_source.borrow().is_some() {
                return;
            }
            let weak = Rc::downgrade(&t);
            let id = glib::timeout_add_local_once(Duration::from_millis(50), move || {
                if let Some(t) = weak.upgrade() {
                    t.refresh_source.borrow_mut().take();
                    t.refresh();
                }
            });
            *t.refresh_source.borrow_mut() = Some(id);
        });
        *ti._sub.borrow_mut() = Some(sub);
        ti.refresh();
        ti
    }

    fn refresh(&self) {
        let weak = self.weak.borrow().clone();
        self.bus.call(Some(&self.name), &self.path, "org.freedesktop.DBus.Properties", "GetAll", Some(&(ITEM_IFACE,).to_variant()), None,
            gio::DBusCallFlags::NONE, 3000, gio::Cancellable::NONE, move |r| {
                let (Some(t), Ok(reply)) = (weak.upgrade(), r) else { return };
                let props: HashMap<String, glib::Variant> = reply
                    .child_value(0)
                    .iter()
                    .filter_map(|e| Some((e.child_value(0).get::<String>()?, e.child_value(1).as_variant()?)))
                    .collect();
                let menu_path = props.get("Menu").and_then(|v| v.str().map(str::to_owned));
                *t.props.borrow_mut() = props;
                if let Some(mp) = menu_path.filter(|p| p != "/") {
                    if t.menu.borrow().is_none() {
                        *t.menu.borrow_mut() = Some(DBusMenu::new(&t.bus, &t.name, &mp));
                    }
                }
                t.changed.notify();
            });
    }

    fn string(&self, key: &str) -> Option<String> {
        self.props.borrow().get(key).and_then(|v| v.str().map(str::to_owned)).filter(|s| !s.is_empty())
    }

    pub fn has_props(&self) -> bool {
        !self.props.borrow().is_empty()
    }

    pub fn status(&self) -> String {
        self.string("Status").unwrap_or_else(|| "Active".into())
    }

    pub fn id(&self) -> String {
        self.string("Id").unwrap_or_else(|| self.item.clone())
    }

    pub fn item_is_menu(&self) -> bool {
        self.props.borrow().get("ItemIsMenu").and_then(|v| v.get::<bool>()).unwrap_or(false)
    }

    pub fn title(&self) -> String {
        // ToolTip: (sa(iiay)ss)
        if let Some(tip) = self.props.borrow().get("ToolTip") {
            if tip.n_children() >= 4 {
                let title: String = tip.child_value(2).get().unwrap_or_default();
                let body: String = tip.child_value(3).get().unwrap_or_default();
                if !title.is_empty() {
                    return if body.is_empty() { title } else { format!("{title}\n{body}") };
                }
            }
        }
        self.string("Title").or_else(|| self.string("Id")).unwrap_or_default()
    }

    pub fn paintable(&self, size: i32, scale: i32) -> gdk::Paintable {
        let attention = self.status() == "NeedsAttention";
        let name = if attention { self.string("AttentionIconName") } else { None }.or_else(|| self.string("IconName"));
        let display = gdk::Display::default().expect("display");
        let theme = gtk::IconTheme::for_display(&display);
        if let Some(theme_path) = self.string("IconThemePath") {
            let path = std::path::PathBuf::from(&theme_path);
            if !theme.search_path().contains(&path) {
                theme.add_search_path(&path);
            }
        }
        if let Some(name) = name {
            if name.starts_with('/') {
                if let Ok(t) = gdk::Texture::from_filename(&name) {
                    return t.upcast();
                }
            } else if theme.has_icon(&name) {
                return theme.lookup_icon(&name, &[], size, scale, gtk::TextDirection::None, gtk::IconLookupFlags::empty()).upcast();
            }
        }
        let props = self.props.borrow();
        let pixmaps = if attention { props.get("AttentionIconPixmap") } else { None }.or_else(|| props.get("IconPixmap"));
        if let Some(pixmaps) = pixmaps.filter(|p| p.n_children() > 0) {
            let want = size * scale;
            let best = pixmaps
                .iter()
                .filter_map(|p| Some((p.child_value(0).get::<i32>()?, p.child_value(1).get::<i32>()?, p.child_value(2))))
                .min_by_key(|(w, _, _)| ((w - want).abs(), -w));
            if let Some((w, h, data)) = best {
                let bytes = data.data_as_bytes();
                if w > 0 && h > 0 && bytes.len() >= (w * h * 4) as usize {
                    // ARGB32 network byte order → RGBA
                    let mut rgba = vec![0u8; (w * h * 4) as usize];
                    for (dst, src) in rgba.chunks_exact_mut(4).zip(bytes.chunks_exact(4)) {
                        dst.copy_from_slice(&[src[1], src[2], src[3], src[0]]);
                    }
                    let pb = gdk_pixbuf::Pixbuf::from_bytes(&glib::Bytes::from_owned(rgba), gdk_pixbuf::Colorspace::Rgb, true, 8, w, h, w * 4);
                    #[allow(deprecated)]
                    return gdk::Texture::for_pixbuf(&pb).upcast();
                }
            }
        }
        theme.lookup_icon("application-x-executable-symbolic", &[], size, scale, gtk::TextDirection::None, gtk::IconLookupFlags::empty()).upcast()
    }

    fn call(&self, method: &str, args: glib::Variant, fallback_changed: bool) {
        let weak = self.weak.borrow().clone();
        self.bus.call(Some(&self.name), &self.path, ITEM_IFACE, method, Some(&args), None, gio::DBusCallFlags::NONE, 1000,
            gio::Cancellable::NONE, move |r| {
                if r.is_err() && fallback_changed {
                    if let Some(t) = weak.upgrade() {
                        t.changed.notify();
                    }
                }
            });
    }

    pub fn activate(&self) {
        self.call("Activate", (0i32, 0i32).to_variant(), true);
    }

    pub fn secondary_activate(&self) {
        self.call("SecondaryActivate", (0i32, 0i32).to_variant(), false);
    }

    pub fn context_menu(&self) {
        self.call("ContextMenu", (0i32, 0i32).to_variant(), false);
    }

    pub fn scroll(&self, delta: i32, orientation: &str) {
        self.call("Scroll", (delta, orientation).to_variant(), false);
    }
}

pub struct TrayModel {
    items: RefCell<BTreeMap<String, Rc<TrayItem>>>,
    order: RefCell<Vec<String>>,
    bus: Option<gio::DBusConnection>,
    pub changed: Signal,
}

impl TrayModel {
    pub fn get() -> Rc<TrayModel> {
        if let Some(m) = MODEL.with(|c| c.borrow().clone()) {
            return m;
        }
        let model = Rc::new(TrayModel {
            items: RefCell::new(BTreeMap::new()),
            order: RefCell::new(Vec::new()),
            bus: gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE).ok(),
            changed: Signal::new(),
        });
        MODEL.with(|c| *c.borrow_mut() = Some(model.clone()));
        // Icons are recolored to suit the taskbar.
        let weak = Rc::downgrade(&model);
        adw::StyleManager::default().connect_dark_notify(move |_| {
            if let Some(m) = weak.upgrade() {
                m.changed.notify();
            }
        });
        if let Some(w) = Watcher::get() {
            let weak = Rc::downgrade(&model);
            w.item_added.connect(move |i| {
                if let Some(m) = weak.upgrade() {
                    m.add(i);
                }
            });
            let weak = Rc::downgrade(&model);
            w.item_removed.connect(move |i| {
                if let Some(m) = weak.upgrade() {
                    m.remove(i);
                }
            });
            let items = w.items.borrow().clone();
            for i in items {
                model.add(&i);
            }
        }
        model
    }

    fn add(self: &Rc<Self>, item: &str) {
        let Some(bus) = &self.bus else { return };
        if self.items.borrow().contains_key(item) {
            return;
        }
        let ti = TrayItem::new(bus, item);
        let weak = Rc::downgrade(self);
        ti.changed.connect(move |_| {
            if let Some(m) = weak.upgrade() {
                m.changed.notify();
            }
        });
        self.items.borrow_mut().insert(item.to_owned(), ti);
        self.order.borrow_mut().push(item.to_owned());
        self.changed.notify();
    }

    fn remove(&self, item: &str) {
        if self.items.borrow_mut().remove(item).is_some() {
            self.order.borrow_mut().retain(|i| i != item);
            self.changed.notify();
        }
    }

    pub fn visible_items(&self) -> Vec<Rc<TrayItem>> {
        let items = self.items.borrow();
        self.order.borrow().iter().filter_map(|k| items.get(k)).filter(|i| i.has_props()).cloned().collect()
    }
}

fn unparent_popover_on_destroy(button: &gtk::Button, popover: Rc<RefCell<Option<gtk::PopoverMenu>>>) {
    button.connect_destroy(move |_| {
        if let Some(popover) = popover.borrow_mut().take() {
            popover.unparent();
        }
    });
}

fn tray_icon(item: &Rc<TrayItem>) -> gtk::Button {
    let button = gtk::Button::new();
    button.add_css_class("tray-icon");
    button.add_css_class("taskbar-button");
    let image = gtk::Image::builder().pixel_size(16).build();
    button.set_child(Some(&image));
    let popover: Rc<RefCell<Option<gtk::PopoverMenu>>> = Rc::new(RefCell::new(None));
    let show_menu = {
        let (item, button, popover) = (item.clone(), button.downgrade(), popover.clone());
        move || {
            let (Some(menu), Some(button)) = (item.menu.borrow().clone(), button.upgrade()) else { return };
            menu.about_to_show();
            let mut pop = popover.borrow_mut();
            let pop = pop.get_or_insert_with(|| {
                let p = gtk::PopoverMenu::from_model(Some(&menu.model));
                p.set_has_arrow(false);
                p.set_position(gtk::PositionType::Top);
                p.add_css_class("intide-menu");
                p.set_parent(&button);
                button.insert_action_group("dbusmenu", Some(&menu.actions));
                p
            });
            pop.popup();
        }
    };
    let click = gtk::GestureClick::builder().button(0).build();
    let it = item.clone();
    click.connect_released(move |g, _, _, _| match g.current_button() {
        1 if it.item_is_menu() && it.menu.borrow().is_some() => show_menu(),
        1 => it.activate(),
        2 => it.secondary_activate(),
        3 if it.menu.borrow().is_some() => show_menu(),
        3 => it.context_menu(),
        _ => {}
    });
    button.add_controller(click);
    let scroll = gtk::EventControllerScroll::new(gtk::EventControllerScrollFlags::BOTH_AXES | gtk::EventControllerScrollFlags::DISCRETE);
    let it = item.clone();
    scroll.connect_scroll(move |_, dx, dy| {
        if dy != 0.0 {
            it.scroll((dy * 120.0) as i32, "vertical");
        } else {
            it.scroll((dx * 120.0) as i32, "horizontal");
        }
        glib::Propagation::Stop
    });
    button.add_controller(scroll);
    let update = {
        let (item, image, button) = (item.clone(), image.downgrade(), button.downgrade());
        move || {
            let (Some(image), Some(button)) = (image.upgrade(), button.upgrade()) else { return };
            let scale = button.scale_factor().max(1);
            let dark = adw::StyleManager::default().is_dark();
            image.set_paintable(Some(&legible(item.paintable(16, scale), 16 * scale, dark)));
            button.set_tooltip_text(Some(&item.title()));
        }
    };
    update();
    let update = Rc::new(update);
    // The scale is only known once the button is on a monitor.
    let on_scale = update.clone();
    button.connect_scale_factor_notify(move |_| on_scale());
    let id = item.changed.connect(move |_| update());
    let it = item.clone();
    button.connect_destroy(move |_| it.changed.disconnect(id));
    unparent_popover_on_destroy(&button, popover);
    button
}

/// Inline tray icons plus the "^" overflow button (Windows 10 style).
pub struct Tray {
    pub widget: gtk::Box,
    chevron: gtk::MenuButton,
    overflow: gtk::FlowBox,
    inline: gtk::Box,
}

impl Tray {
    pub fn new() -> Rc<Tray> {
        let widget = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        widget.add_css_class("tray");
        let chevron = gtk::MenuButton::builder().icon_name("pan-up-symbolic").has_frame(false).tooltip_text("Show hidden icons").build();
        chevron.add_css_class("taskbar-button");
        chevron.add_css_class("tray-chevron");
        let overflow = gtk::FlowBox::builder().selection_mode(gtk::SelectionMode::None).max_children_per_line(5).min_children_per_line(1).homogeneous(true).build();
        let pop = gtk::Popover::builder().has_arrow(false).child(&overflow).build();
        pop.add_css_class("intide-menu");
        pop.add_css_class("tray-overflow");
        chevron.set_popover(Some(&pop));
        let inline = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        widget.append(&chevron);
        widget.append(&inline);
        let tray = Rc::new(Tray { widget, chevron, overflow, inline });
        let weak = Rc::downgrade(&tray);
        TrayModel::get().changed.connect(move |_| {
            if let Some(t) = weak.upgrade() {
                t.rebuild();
            }
        });
        let weak = Rc::downgrade(&tray);
        Config::get().connect_changed(move |k| {
            if k == "taskbar.tray_overflow" {
                if let Some(t) = weak.upgrade() {
                    t.rebuild();
                }
            }
        });
        tray.rebuild();
        tray
    }

    fn rebuild(&self) {
        clear(&self.inline);
        self.overflow.remove_all();
        let config = Config::get();
        let use_overflow = config.bool("taskbar.tray_overflow");
        let promoted = config.strings("taskbar.tray_promoted");
        let mut hidden = 0;
        for item in TrayModel::get().visible_items() {
            if use_overflow && !promoted.contains(&item.id()) && item.status() != "NeedsAttention" {
                self.overflow.append(&tray_icon(&item));
                hidden += 1;
            } else {
                self.inline.append(&tray_icon(&item));
            }
        }
        self.overflow.set_max_children_per_line(hidden.clamp(1, 4));
        self.chevron.set_visible(hidden > 0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn inverts_only_illegible_icons() {
        let clear = [0, 0, 0, 0];
        let (black, white) = ([0, 0, 0, 255], [255, 255, 255, 255]);
        let run = |icon: &[[u8; 4]], dark| {
            let mut pixels = icon.concat();
            invert_if_illegible(&mut pixels, dark).then_some(pixels)
        };
        // Soft edges keep their alpha, and stay premultiplied.
        assert_eq!(run(&[clear, black, [0, 0, 0, 100]], true), Some([clear, white, [100, 100, 100, 100]].concat()));
        assert_eq!(run(&[clear, white, [100, 100, 100, 100]], false), Some([clear, black, [0, 0, 0, 100]].concat()));
        // Dark gray symbols, such as Adwaita's #2e3436
        assert!(run(&[[0x2e, 0x34, 0x36, 255]], true).is_some());
        // Already legible
        assert_eq!(run(&[clear, white], true), None);
        assert_eq!(run(&[clear, black], false), None);
        // Colored, two-tone, mid-gray and empty icons
        for dark in [true, false] {
            assert_eq!(run(&[[0, 0, 90, 255]], dark), None);
            assert_eq!(run(&[[255, 255, 180, 255]], dark), None);
            assert_eq!(run(&[black, [220, 30, 30, 255]], dark), None);
            assert_eq!(run(&[white, [220, 30, 30, 255]], dark), None);
            assert_eq!(run(&[black, white], dark), None);
            assert_eq!(run(&[[128, 128, 128, 255]], dark), None);
            assert_eq!(run(&[clear], dark), None);
        }
    }

    #[test]
    fn popover_unparented_when_button_destroyed() {
        if gtk::init().is_err() {
            return;
        }
        let button = gtk::Button::new();
        let menu = gio::Menu::new();
        let popover = gtk::PopoverMenu::from_model(Some(&menu));
        popover.set_parent(&button);
        let observer = popover.clone();
        let holder = Rc::new(RefCell::new(Some(popover)));
        let retained = holder.clone();
        unparent_popover_on_destroy(&button, holder);
        drop(button);
        assert!(retained.borrow().is_none());
        assert!(observer.parent().is_none());
    }
}
