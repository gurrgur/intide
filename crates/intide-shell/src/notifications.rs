//! org.freedesktop.Notifications server, toast banners and history.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gio_unix::prelude::*;
use gtk::prelude::*;
use gtk::{gdk, gdk_pixbuf, gio, glib, pango};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer, LayerShell};
use intide_common::apps::{self, Apps};
use intide_common::config::Config;
use intide_common::signal::Signal;

use crate::surface::{LayerOptions, clear, layer_window};

const XML: &str = r#"
<node><interface name="org.freedesktop.Notifications">
  <method name="GetCapabilities"><arg type="as" direction="out"/></method>
  <method name="Notify">
    <arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/>
    <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="as" direction="in"/>
    <arg type="a{sv}" direction="in"/><arg type="i" direction="in"/><arg type="u" direction="out"/>
  </method>
  <method name="CloseNotification"><arg type="u" direction="in"/></method>
  <method name="GetServerInformation">
    <arg type="s" direction="out"/><arg type="s" direction="out"/><arg type="s" direction="out"/><arg type="s" direction="out"/>
  </method>
  <signal name="NotificationClosed"><arg type="u"/><arg type="u"/></signal>
  <signal name="ActionInvoked"><arg type="u"/><arg type="s"/></signal>
  <signal name="ActivationToken"><arg type="u"/><arg type="s"/></signal>
</interface></node>
"#;

const PATH: &str = "/org/freedesktop/Notifications";
const IFACE: &str = "org.freedesktop.Notifications";

pub const EXPIRED: u32 = 1;
pub const DISMISSED: u32 = 2;
pub const CLOSED_BY_CALL: u32 = 3;

pub struct Notification {
    pub id: u32,
    pub app_name: String,
    pub app_icon: String,
    pub summary: String,
    pub body: String,
    pub actions: Vec<(String, String)>,
    hints: HashMap<String, glib::Variant>,
    pub timeout: i32,
    pub time: glib::DateTime,
    pub urgency: u8,
    pub transient: bool,
    pub resident: bool,
    pub app: Option<gio_unix::DesktopAppInfo>,
}

impl Notification {
    fn hint<T: glib::variant::FromVariant>(&self, key: &str) -> Option<T> {
        self.hints.get(key).and_then(|v| v.get())
    }

    pub fn app_display(&self) -> String {
        match &self.app {
            Some(a) => a.display_name().to_string(),
            None if !self.app_name.is_empty() => self.app_name.clone(),
            None => "Notification".into(),
        }
    }

    pub fn app_gicon(&self) -> gio::Icon {
        if let Some(a) = &self.app {
            return apps::icon_for(Some(a), None);
        }
        if !self.app_icon.is_empty() && !self.app_icon.starts_with('/') && !self.app_icon.starts_with("file://") {
            return gio::ThemedIcon::new(&self.app_icon).upcast();
        }
        gio::ThemedIcon::new("preferences-system-notifications-symbolic").upcast()
    }

    /// Paintable for the notification image (hint or app_icon path), or None.
    pub fn image(&self) -> Option<gdk::Paintable> {
        for key in ["image-data", "image_data", "icon_data"] {
            let Some(v) = self.hints.get(key) else { continue };
            // (iiibiiay)
            if v.n_children() == 7 {
                let w: i32 = v.child_value(0).get()?;
                let h: i32 = v.child_value(1).get()?;
                let stride: i32 = v.child_value(2).get()?;
                let alpha: bool = v.child_value(3).get()?;
                let bps: i32 = v.child_value(4).get()?;
                let data = v.child_value(6).data_as_bytes();
                if (stride as usize) * (h as usize) <= data.len() && w > 0 && h > 0 {
                    let pb = gdk_pixbuf::Pixbuf::from_bytes(&data, gdk_pixbuf::Colorspace::Rgb, alpha, bps, w, h, stride);
                    #[allow(deprecated)]
                    return Some(gdk::Texture::for_pixbuf(&pb).upcast());
                }
            }
        }
        for path in [self.hint::<String>("image-path"), self.hint::<String>("image_path"), Some(self.app_icon.clone())].into_iter().flatten() {
            if path.is_empty() {
                continue;
            }
            let path = if path.starts_with("file://") {
                gio::File::for_uri(&path).path().map(|p| p.to_string_lossy().into_owned()).unwrap_or_default()
            } else {
                path
            };
            if path.starts_with('/') {
                if let Ok(t) = gdk::Texture::from_filename(&path) {
                    return Some(t.upcast());
                }
            }
        }
        if !self.app_icon.is_empty() && !self.app_icon.starts_with('/') {
            if let (Some(app), Some(display)) = (&self.app, gdk::Display::default()) {
                // A themed icon different from the app icon is worth showing (e.g. a contact).
                let theme = gtk::IconTheme::for_display(&display);
                let app_icon = app.icon().and_then(|i| i.to_string()).map(|s| s.to_string());
                if theme.has_icon(&self.app_icon) && app_icon.as_deref() != Some(self.app_icon.as_str()) {
                    return Some(theme.lookup_icon(&self.app_icon, &[], 48, 1, gtk::TextDirection::None, gtk::IconLookupFlags::empty()).upcast());
                }
            }
        }
        None
    }
}

/// Notification bodies allow a small markup subset; make it Pango-safe.
pub fn body_markup(text: &str) -> String {
    // Keep <b>, <i>, <u> and <a href>; drop other tags.
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(start) = rest.find('<') {
        out.push_str(&rest[..start]);
        let Some(end) = rest[start..].find('>') else {
            out.push_str(&rest[start..]);
            rest = "";
            break;
        };
        let tag = &rest[start..start + end + 1];
        let inner = tag[1..tag.len() - 1].trim_start_matches('/');
        let name: String = inner.chars().take_while(|c| c.is_ascii_alphabetic()).collect();
        if matches!(name.as_str(), "b" | "i" | "u") || (name == "a" && (tag.starts_with("</") || inner.contains("href"))) {
            if name == "a" && !tag.starts_with("</") {
                let href = inner.split("href=\"").nth(1).and_then(|h| h.split('"').next()).unwrap_or_default();
                out.push_str(&format!("<a href=\"{href}\">"));
            } else {
                out.push_str(tag);
            }
        }
        rest = &rest[start + end + 1..];
    }
    out.push_str(rest);
    // GtkLabel handles <a> itself; Pango's parser alone rejects it.
    let mut check = String::with_capacity(out.len());
    let mut rest = out.as_str();
    while let Some(start) = rest.find("<a ").or_else(|| rest.find("</a>")) {
        check.push_str(&rest[..start]);
        let end = rest[start..].find('>').map(|e| start + e + 1).unwrap_or(rest.len());
        rest = &rest[end..];
    }
    check.push_str(rest);
    if pango::parse_markup(&check, '\0').is_ok() { out } else { glib::markup_escape_text(text).to_string() }
}

pub struct NotificationServer {
    bus: Option<gio::DBusConnection>,
    pub history: RefCell<Vec<Rc<Notification>>>,
    next_id: Cell<u32>,
    registration: RefCell<Option<gio::RegistrationId>>,
    _owner: RefCell<Option<gio::OwnerId>>,
    weak: RefCell<Weak<NotificationServer>>,
    pub added: Signal<Rc<Notification>>,
    pub replaced: Signal<Rc<Notification>>,
    pub removed: Signal<u32>,
    pub changed: Signal,
}

thread_local! {
    static SERVER: RefCell<Option<Rc<NotificationServer>>> = const { RefCell::new(None) };
}

impl NotificationServer {
    pub fn get() -> Rc<NotificationServer> {
        if let Some(s) = SERVER.with(|c| c.borrow().clone()) {
            return s;
        }
        let bus = gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE).ok();
        let s = Rc::new(NotificationServer {
            bus: bus.clone(),
            history: RefCell::new(Vec::new()),
            next_id: Cell::new(1),
            registration: RefCell::new(None),
            _owner: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            added: Signal::new(),
            replaced: Signal::new(),
            removed: Signal::new(),
            changed: Signal::new(),
        });
        *s.weak.borrow_mut() = Rc::downgrade(&s);
        SERVER.with(|c| *c.borrow_mut() = Some(s.clone()));
        if let Some(bus) = bus {
            let weak = Rc::downgrade(&s);
            let id = gio::bus_own_name_on_connection(&bus, IFACE, gio::BusNameOwnerFlags::REPLACE,
                move |bus, _| {
                    if let Some(s) = weak.upgrade() {
                        s.acquired(&bus);
                    }
                },
                |_, _| eprintln!("intide: lost notifications name"));
            *s._owner.borrow_mut() = Some(id);
        }
        s
    }

    fn acquired(&self, bus: &gio::DBusConnection) {
        if self.registration.borrow().is_some() {
            return;
        }
        let info = gio::DBusNodeInfo::for_xml(XML).expect("notification interface");
        let iface = info.interfaces()[0].clone();
        let weak = self.weak.borrow().clone();
        let reg = bus
            .register_object(PATH, &iface)
            .method_call(move |_, _, _, _, method, params, inv| match weak.upgrade() {
                Some(s) => s.call(method, &params, inv),
                None => inv.return_dbus_error("org.freedesktop.DBus.Error.Failed", "shutting down"),
            })
            .build();
        match reg {
            Ok(id) => *self.registration.borrow_mut() = Some(id),
            Err(e) => eprintln!("intide: notifications: {}", e.message()),
        }
    }

    pub fn dnd(&self) -> bool {
        Config::get().bool("notifications.dnd")
    }

    pub fn set_dnd(&self, on: bool) {
        Config::get().set("notifications.dnd", on);
        self.changed.notify();
    }

    fn call(&self, method: &str, params: &glib::Variant, inv: gio::DBusMethodInvocation) {
        match method {
            "GetCapabilities" => {
                let caps = vec!["actions", "body", "body-markup", "body-hyperlinks", "icon-static", "persistence", "action-icons"];
                inv.return_value(Some(&(caps,).to_variant()));
            }
            "GetServerInformation" => inv.return_value(Some(&("intide", "intide", "0.1", "1.2").to_variant())),
            "CloseNotification" => {
                let id: u32 = params.child_value(0).get().unwrap_or(0);
                self.close(id, CLOSED_BY_CALL);
                inv.return_value(None);
            }
            "Notify" => {
                let s = |i: usize| params.child_value(i).get::<String>().unwrap_or_default();
                let replaces: u32 = params.child_value(1).get().unwrap_or(0);
                let actions: Vec<String> = params.child_value(5).get().unwrap_or_default();
                let hints: HashMap<String, glib::Variant> = params
                    .child_value(6)
                    .iter()
                    .filter_map(|e| Some((e.child_value(0).get::<String>()?, e.child_value(1).as_variant()?)))
                    .collect();
                let timeout: i32 = params.child_value(7).get().unwrap_or(-1);
                let replace = replaces != 0 && self.find(replaces).is_some();
                let id = if replace { replaces } else {
                    let id = self.next_id.get();
                    self.next_id.set(id + 1);
                    id
                };
                let urgency = hints.get("urgency").and_then(|v| v.get::<u8>()).unwrap_or(1);
                let desktop_entry: Option<String> = hints.get("desktop-entry").and_then(|v| v.get());
                let app_name = s(0);
                let apps = Apps::get();
                let app = match &desktop_entry {
                    Some(d) if !d.is_empty() => apps.lookup(d),
                    _ => apps.for_app_id(&app_name),
                };
                let truthy = |k: &str| hints.get(k).is_some_and(|v| v.get::<bool>().unwrap_or(false) || v.get::<u8>().is_some_and(|b| b != 0) || v.get::<i32>().is_some_and(|b| b != 0));
                let n = Rc::new(Notification {
                    id,
                    app_name,
                    app_icon: s(2),
                    summary: s(3),
                    body: s(4),
                    actions: actions.chunks(2).filter(|c| c.len() == 2).map(|c| (c[0].clone(), c[1].clone())).collect(),
                    transient: truthy("transient"),
                    resident: truthy("resident"),
                    hints,
                    timeout,
                    time: glib::DateTime::now_local().unwrap_or_else(|_| glib::DateTime::now_utc().unwrap()),
                    urgency,
                    app,
                });
                inv.return_value(Some(&(id,).to_variant()));
                self.add(n, replace);
            }
            _ => inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method),
        }
    }

    pub fn find(&self, id: u32) -> Option<Rc<Notification>> {
        self.history.borrow().iter().find(|n| n.id == id).cloned()
    }

    fn add(&self, n: Rc<Notification>, replace: bool) {
        if replace {
            if let Some(slot) = self.history.borrow_mut().iter_mut().find(|x| x.id == n.id) {
                *slot = n.clone();
            }
            self.replaced.emit(&n);
        } else {
            let mut h = self.history.borrow_mut();
            h.push(n.clone());
            let excess = h.len().saturating_sub(100);
            h.drain(..excess);
            drop(h);
            self.added.emit(&n);
        }
        self.changed.notify();
    }

    pub fn close(&self, id: u32, reason: u32) {
        let removed = {
            let mut h = self.history.borrow_mut();
            let before = h.len();
            h.retain(|n| n.id != id);
            before != h.len()
        };
        if !removed {
            return;
        }
        if let Some(bus) = &self.bus {
            let _ = bus.emit_signal(None, PATH, IFACE, "NotificationClosed", Some(&(id, reason).to_variant()));
        }
        self.removed.emit(&id);
        self.changed.notify();
    }

    /// Banner timed out: transient ones vanish, others stay in the center.
    pub fn expire_banner(&self, n: &Notification) {
        if n.transient {
            self.close(n.id, EXPIRED);
        }
    }

    pub fn invoke(&self, n: &Notification, key: &str) {
        if let Some(bus) = &self.bus {
            let token = gdk::Display::default()
                .map(|d| d.app_launch_context())
                .and_then(|ctx| ctx.startup_notify_id(None::<&gio::AppInfo>, &[]));
            if let Some(token) = token.filter(|t| !t.is_empty()) {
                let _ = bus.emit_signal(None, PATH, IFACE, "ActivationToken", Some(&(n.id, token.as_str()).to_variant()));
            }
            let _ = bus.emit_signal(None, PATH, IFACE, "ActionInvoked", Some(&(n.id, key).to_variant()));
        }
        if !n.resident {
            self.close(n.id, DISMISSED);
        }
    }

    pub fn clear_all(&self) {
        let ids: Vec<u32> = self.history.borrow().iter().map(|n| n.id).collect();
        for id in ids {
            self.close(id, DISMISSED);
        }
    }
}

/// Shared look for banners and the notification center.
pub fn notification_card(n: &Rc<Notification>, on_dismiss: Option<Rc<dyn Fn()>>, compact: bool) -> gtk::Box {
    let server = NotificationServer::get();
    let card = gtk::Box::new(gtk::Orientation::Vertical, 6);
    card.add_css_class("notification");
    if n.urgency == 2 {
        card.add_css_class("critical");
    }
    let header = gtk::Box::new(gtk::Orientation::Horizontal, 8);
    header.add_css_class("header");
    let icon = gtk::Image::from_gicon(&n.app_gicon());
    icon.set_pixel_size(16);
    header.append(&icon);
    let app = gtk::Label::builder().label(n.app_display()).xalign(0.0).hexpand(true).ellipsize(pango::EllipsizeMode::End).build();
    app.add_css_class("app-name");
    header.append(&app);
    let when = gtk::Label::new(Some(&n.time.format("%H:%M").map(|s| s.to_string()).unwrap_or_default()));
    when.add_css_class("time");
    header.append(&when);
    let close = gtk::Button::from_icon_name("window-close-symbolic");
    close.add_css_class("flat");
    close.add_css_class("close");
    let id = n.id;
    close.connect_clicked(move |_| match &on_dismiss {
        Some(f) => f(),
        None => NotificationServer::get().close(id, DISMISSED),
    });
    header.append(&close);
    card.append(&header);

    let body = gtk::Box::new(gtk::Orientation::Horizontal, 12);
    if let Some(img) = n.image() {
        let pic = gtk::Image::from_paintable(Some(&img));
        pic.set_pixel_size(48);
        pic.set_valign(gtk::Align::Start);
        pic.add_css_class("image");
        body.append(&pic);
    }
    let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).spacing(2).hexpand(true).build();
    if !n.summary.is_empty() {
        let s = gtk::Label::builder().label(&n.summary).xalign(0.0).wrap(true).wrap_mode(pango::WrapMode::WordChar)
            .max_width_chars(36).lines(2).ellipsize(pango::EllipsizeMode::End).build();
        s.add_css_class("summary");
        text.append(&s);
    }
    if !n.body.is_empty() {
        let b = gtk::Label::builder().xalign(0.0).wrap(true).wrap_mode(pango::WrapMode::WordChar).max_width_chars(36)
            .lines(if compact { 3 } else { 6 }).ellipsize(pango::EllipsizeMode::End).use_markup(true).build();
        b.set_markup(&body_markup(&n.body));
        b.add_css_class("body");
        text.append(&b);
    }
    body.append(&text);
    card.append(&body);

    let buttons: Vec<&(String, String)> = n.actions.iter().filter(|(k, _)| k != "default").collect();
    if !buttons.is_empty() {
        let row = gtk::Box::builder().spacing(6).homogeneous(true).build();
        row.add_css_class("actions");
        for (key, label) in buttons.into_iter().take(3) {
            let btn = gtk::Button::with_label(label);
            let (n, key, server) = (n.clone(), key.clone(), server.clone());
            btn.connect_clicked(move |_| server.invoke(&n, &key));
            row.append(&btn);
        }
        card.append(&row);
    }
    let click = gtk::GestureClick::builder().button(1).build();
    let n = n.clone();
    click.connect_released(move |_, _, _, _| {
        let server = NotificationServer::get();
        if n.actions.iter().any(|(k, _)| k == "default") {
            server.invoke(&n, "default");
        } else {
            if let Some(app) = &n.app {
                apps::launch(app, &[], None);
            }
            server.close(n.id, DISMISSED);
        }
    });
    body.add_controller(click);
    card
}

/// Toasts in the bottom-right corner, above the taskbar.
pub struct Banners {
    window: gtk::Window,
    list: gtk::Box,
    cards: RefCell<Vec<(u32, gtk::Box)>>,
    pub suppress: RefCell<Box<dyn Fn() -> bool>>,
    weak: RefCell<Weak<Banners>>,
}

const MAX_BANNERS: usize = 3;

impl Banners {
    pub fn new(app: &adw::Application) -> Option<Rc<Banners>> {
        // Never let an unsolicited banner fall back to a focusable xdg_toplevel.
        if !gtk4_layer_shell::is_supported() {
            return None;
        }
        let window = gtk::Window::builder().focusable(false).build();
        layer_window(&window, LayerOptions {
            layer: Layer::Overlay,
            anchors: &[Edge::Bottom, Edge::Right],
            namespace: "intide-notifications",
            keyboard: KeyboardMode::None,
            margins: &[(Edge::Bottom, 12), (Edge::Right, 12)],
            ..Default::default()
        });
        if !window.is_layer_window() {
            return None;
        }
        window.set_application(Some(app));
        let list = gtk::Box::builder().orientation(gtk::Orientation::Vertical).spacing(8).valign(gtk::Align::End).build();
        window.set_child(Some(&list));
        let banners = Rc::new(Banners { window, list, cards: RefCell::new(Vec::new()), suppress: RefCell::new(Box::new(|| false)), weak: RefCell::new(Weak::new()) });
        *banners.weak.borrow_mut() = Rc::downgrade(&banners);
        let server = NotificationServer::get();
        let weak = Rc::downgrade(&banners);
        server.added.connect(move |n| {
            if let Some(b) = weak.upgrade() {
                b.show_banner(n, false);
            }
        });
        let weak = Rc::downgrade(&banners);
        server.replaced.connect(move |n| {
            if let Some(b) = weak.upgrade() {
                b.show_banner(n, true);
            }
        });
        let weak = Rc::downgrade(&banners);
        server.removed.connect(move |id| {
            if let Some(b) = weak.upgrade() {
                b.drop_card(*id);
            }
        });
        Some(banners)
    }

    fn show_banner(&self, n: &Rc<Notification>, replace: bool) {
        let config = Config::get();
        if config.strings("notifications.muted_apps").contains(&n.app_display()) || !config.bool("notifications.enabled") {
            return;
        }
        if (NotificationServer::get().dnd() || (self.suppress.borrow())()) && n.urgency < 2 {
            return;
        }
        if replace {
            self.drop_card(n.id);
        }
        let card = self.make(n);
        self.list.prepend(&card);
        self.cards.borrow_mut().push((n.id, card.clone()));
        while self.cards.borrow().len() > MAX_BANNERS {
            let oldest = self.cards.borrow()[0].0;
            self.drop_card(oldest);
        }
        self.window.set_visible(true);
        glib::timeout_add_local_once(Duration::from_millis(20), move || card.add_css_class("shown"));
    }

    fn make(&self, n: &Rc<Notification>) -> gtk::Box {
        let rev = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        rev.add_css_class("banner");
        let id = n.id;
        let card = notification_card(n, Some(Rc::new(move || NotificationServer::get().close(id, DISMISSED))), true);
        rev.append(&card);
        if (n.urgency < 2 && !n.resident) || n.transient {
            let secs = if n.timeout > 0 { n.timeout as f64 / 1000.0 } else { Config::get().float("notifications.banner_seconds") };
            let source: Rc<RefCell<Option<glib::SourceId>>> = Rc::new(RefCell::new(None));
            let start = {
                let weak = self.weak.borrow().clone();
                let n = n.clone();
                let source = source.clone();
                Rc::new(move |ms: u64| {
                    let (weak, n, src) = (weak.clone(), n.clone(), source.clone());
                    let id = glib::timeout_add_local_once(Duration::from_millis(ms), move || {
                        src.borrow_mut().take();
                        if let Some(b) = weak.upgrade() {
                            b.drop_card(n.id);
                        }
                        NotificationServer::get().expire_banner(&n);
                    });
                    *source.borrow_mut() = Some(id);
                })
            };
            start((secs * 1000.0) as u64);
            // Hovering pauses the timeout, like on Windows.
            let hover = gtk::EventControllerMotion::new();
            let s = source.clone();
            hover.connect_enter(move |_, _, _| {
                if let Some(id) = s.borrow_mut().take() {
                    id.remove();
                }
            });
            hover.connect_leave(move |_| {
                if source.borrow().is_none() {
                    start(2500);
                }
            });
            rev.add_controller(hover);
        }
        rev
    }

    fn drop_card(&self, id: u32) {
        let card = {
            let mut cards = self.cards.borrow_mut();
            cards.iter().position(|(i, _)| *i == id).map(|p| cards.remove(p).1)
        };
        if let Some(card) = card {
            self.list.remove(&card);
        }
        if self.cards.borrow().is_empty() {
            self.window.set_visible(false);
        }
    }
}

/// Notification history for the clock flyout.
pub struct NotificationList {
    pub widget: gtk::Box,
    scroll: gtk::ScrolledWindow,
    list: gtk::Box,
    empty: gtk::Label,
    clear_button: gtk::Button,
    dnd: gtk::ToggleButton,
}

impl NotificationList {
    pub fn new() -> Rc<NotificationList> {
        let server = NotificationServer::get();
        let widget = gtk::Box::new(gtk::Orientation::Vertical, 8);
        let header = gtk::Box::new(gtk::Orientation::Horizontal, 8);
        header.add_css_class("section-header");
        let title = gtk::Label::builder().label("Notifications").xalign(0.0).hexpand(true).build();
        title.add_css_class("heading");
        header.append(&title);
        let dnd = gtk::ToggleButton::builder().icon_name("notifications-disabled-symbolic").tooltip_text("Do not disturb").build();
        dnd.add_css_class("flat");
        dnd.connect_toggled(|b| {
            let server = NotificationServer::get();
            if server.dnd() != b.is_active() {
                server.set_dnd(b.is_active());
            }
        });
        header.append(&dnd);
        let clear_button = gtk::Button::with_label("Clear all");
        clear_button.add_css_class("flat");
        clear_button.connect_clicked(|_| NotificationServer::get().clear_all());
        header.append(&clear_button);
        widget.append(&header);
        let list = gtk::Box::new(gtk::Orientation::Vertical, 8);
        let scroll = gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).propagate_natural_height(true).max_content_height(440).child(&list).build();
        widget.append(&scroll);
        let empty = gtk::Label::new(Some("No new notifications"));
        empty.add_css_class("dim-label");
        empty.add_css_class("empty");
        widget.append(&empty);
        let nl = Rc::new(NotificationList { widget, scroll, list, empty, clear_button, dnd });
        let weak = Rc::downgrade(&nl);
        server.changed.connect(move |_| {
            if let Some(l) = weak.upgrade() {
                l.rebuild();
            }
        });
        nl.rebuild();
        nl
    }

    fn rebuild(&self) {
        let server = NotificationServer::get();
        clear(&self.list);
        let history: Vec<Rc<Notification>> = server.history.borrow().iter().rev().cloned().collect();
        // Grouped by app, groups in order of their newest notification.
        let mut order: Vec<String> = Vec::new();
        for n in &history {
            if !order.contains(&n.app_display()) {
                order.push(n.app_display());
            }
        }
        for app in &order {
            for n in history.iter().filter(|n| &n.app_display() == app) {
                self.list.append(&notification_card(n, None, false));
            }
        }
        let has = !history.is_empty();
        self.scroll.set_visible(has);
        self.empty.set_visible(!has);
        self.clear_button.set_sensitive(has);
        self.dnd.set_active(server.dnd());
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn markup() {
        assert_eq!(super::body_markup("a <b>b</b> <img src=x/> <a href=\"http://x\">l</a>"), "a <b>b</b>  <a href=\"http://x\">l</a>");
        assert_eq!(super::body_markup("1 < 2 & 3"), "1 &lt; 2 &amp; 3");
    }
}
