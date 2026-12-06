//! Layer-shell helpers and the flyout base.
//!
//! Flyouts (Start menu, quick settings, calendar, ...) are layer surfaces on
//! the top layer. Each covers the output above the taskbar and is transparent
//! outside its panel, so clicking anywhere outside closes it, while taskbar
//! buttons keep working (and can toggle the flyout).

use std::cell::{Cell, RefCell};
use std::rc::{Rc, Weak};
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, glib};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer, LayerShell};
use wfde_common::signal::Signal;

pub const TASKBAR_HEIGHT: i32 = 40;

pub struct LayerOptions<'a> {
    pub layer: Layer,
    pub anchors: &'a [Edge],
    pub monitor: Option<&'a gdk::Monitor>,
    pub namespace: &'a str,
    pub keyboard: KeyboardMode,
    /// `None`: leave alone; `Some(-1)`: automatic; otherwise a fixed zone.
    pub exclusive: Option<i32>,
    pub margins: &'a [(Edge, i32)],
}

impl Default for LayerOptions<'_> {
    fn default() -> Self {
        LayerOptions {
            layer: Layer::Top,
            anchors: &[],
            monitor: None,
            namespace: "wfde",
            keyboard: KeyboardMode::None,
            exclusive: None,
            margins: &[],
        }
    }
}

pub fn layer_window(win: &gtk::Window, o: LayerOptions<'_>) {
    win.init_layer_shell();
    win.set_layer(o.layer);
    win.set_namespace(Some(o.namespace));
    for e in [Edge::Top, Edge::Bottom, Edge::Left, Edge::Right] {
        win.set_anchor(e, o.anchors.contains(&e));
    }
    if let Some(m) = o.monitor {
        win.set_monitor(Some(m));
    }
    win.set_keyboard_mode(o.keyboard);
    match o.exclusive {
        Some(-1) => win.auto_exclusive_zone_enable(),
        Some(z) => win.set_exclusive_zone(z),
        None => {}
    }
    for (e, m) in o.margins {
        win.set_margin(*e, *m);
    }
    win.add_css_class("wfde-surface");
}

thread_local! {
    static CURRENT: RefCell<Weak<Flyout>> = const { RefCell::new(Weak::new()) };
    static PREVIEW_CANCEL: RefCell<Option<Rc<dyn Fn()>>> = const { RefCell::new(None) };
    static PREVIEW_FORGET: RefCell<Option<Rc<dyn Fn(&gdk::Monitor)>>> = const { RefCell::new(None) };
}

/// Only one flyout is open at a time.
pub struct FlyoutManager;

impl FlyoutManager {
    /// Hooks so opening a flyout dismisses window previews (set by the previews module).
    pub fn set_preview_hooks(cancel: Rc<dyn Fn()>, forget: Rc<dyn Fn(&gdk::Monitor)>) {
        PREVIEW_CANCEL.with(|c| *c.borrow_mut() = Some(cancel));
        PREVIEW_FORGET.with(|c| *c.borrow_mut() = Some(forget));
    }

    fn open(flyout: &Rc<Flyout>) {
        if let Some(cancel) = PREVIEW_CANCEL.with(|c| c.borrow().clone()) {
            cancel();
        }
        let current = CURRENT.with(|c| c.borrow().upgrade());
        if let Some(cur) = current {
            if !Rc::ptr_eq(&cur, flyout) {
                cur.close();
            }
        }
        CURRENT.with(|c| *c.borrow_mut() = Rc::downgrade(flyout));
    }

    fn closed(flyout: &Flyout) {
        CURRENT.with(|c| {
            let is_current = c.borrow().upgrade().is_some_and(|cur| std::ptr::eq(&*cur, flyout));
            if is_current {
                *c.borrow_mut() = Weak::new();
            }
        });
    }

    pub fn current() -> Option<Rc<Flyout>> {
        CURRENT.with(|c| c.borrow().upgrade())
    }

    pub fn close_current() {
        if let Some(cur) = Self::current() {
            cur.close();
        }
    }

    pub fn forget_monitor(monitor: &gdk::Monitor) {
        if let Some(forget) = PREVIEW_FORGET.with(|c| c.borrow().clone()) {
            forget(monitor);
        }
        if let Some(cur) = Self::current() {
            if cur.monitor().as_ref() == Some(monitor) {
                cur.close();
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Side {
    Left,
    Right,
    Center,
    /// Left edge at a given x.
    X,
}

/// A popup panel above the taskbar. The surface covers the whole output
/// except the taskbar (exclusive zone 0), is transparent, and closes when
/// its empty part is clicked.
pub struct Flyout {
    pub window: gtk::Window,
    pub content: gtk::Box,
    side: Cell<Side>,
    monitor: RefCell<Option<gdk::Monitor>>,
    is_open: Cell<bool>,
    layered: Cell<bool>,
    namespace: String,
    keyboard: KeyboardMode,
    open_source: RefCell<Option<glib::SourceId>>,
    close_source: RefCell<Option<glib::SourceId>>,
    pub opened: Signal,
    pub closed: Signal,
    /// Called before presenting (refresh contents).
    pub on_open: RefCell<Option<Box<dyn Fn()>>>,
    pub on_close: RefCell<Option<Box<dyn Fn()>>>,
}

impl Flyout {
    pub fn new(namespace: &str, side: Side, keyboard: KeyboardMode, css_class: Option<&str>) -> Rc<Flyout> {
        let app = gio::Application::default().and_downcast::<gtk::Application>();
        let window = gtk::Window::builder().decorated(false).build();
        if let Some(app) = &app {
            window.set_application(Some(app));
        }
        window.add_css_class("flyout-surface");
        let content = gtk::Box::builder().orientation(gtk::Orientation::Vertical).valign(gtk::Align::End).build();
        content.add_css_class("flyout");
        if let Some(c) = css_class {
            content.add_css_class(c);
        }
        window.set_child(Some(&content));
        let flyout = Rc::new(Flyout {
            window,
            content,
            side: Cell::new(side),
            monitor: RefCell::new(None),
            is_open: Cell::new(false),
            layered: Cell::new(false),
            namespace: namespace.to_owned(),
            keyboard,
            open_source: RefCell::new(None),
            close_source: RefCell::new(None),
            opened: Signal::new(),
            closed: Signal::new(),
            on_open: RefCell::new(None),
            on_close: RefCell::new(None),
        });
        let weak = Rc::downgrade(&flyout);
        flyout.window.connect_unmap(move |_| {
            if let Some(f) = weak.upgrade() {
                f.cancel_animations();
            }
        });
        if let Some(app) = app {
            let weak = Rc::downgrade(&flyout);
            app.connect_shutdown(move |_| {
                if let Some(f) = weak.upgrade() {
                    f.finish_close();
                }
            });
        }
        let key = gtk::EventControllerKey::new();
        let weak = Rc::downgrade(&flyout);
        key.connect_key_pressed(move |_, keyval, _, _| {
            if keyval == gdk::Key::Escape {
                if let Some(f) = weak.upgrade() {
                    f.close();
                }
                return glib::Propagation::Stop;
            }
            glib::Propagation::Proceed
        });
        flyout.window.add_controller(key);
        let click = gtk::GestureClick::builder().button(0).build();
        let weak = Rc::downgrade(&flyout);
        click.connect_pressed(move |gesture, _, x, y| {
            let Some(f) = weak.upgrade() else { return };
            if let Some(b) = f.content.compute_bounds(&f.window) {
                let (x, y) = (x as f32, y as f32);
                if b.x() <= x && x <= b.x() + b.width() && b.y() <= y && y <= b.y() + b.height() {
                    return;
                }
            }
            gesture.set_state(gtk::EventSequenceState::Claimed);
            f.close();
        });
        flyout.window.add_controller(click);
        flyout
    }

    pub fn set_body(&self, widget: &impl IsA<gtk::Widget>) {
        self.content.append(widget);
    }

    pub fn monitor(&self) -> Option<gdk::Monitor> {
        self.monitor.borrow().clone()
    }

    pub fn is_open(&self) -> bool {
        self.is_open.get()
    }

    fn ensure_layer(&self) {
        if self.layered.replace(true) {
            return;
        }
        layer_window(&self.window, LayerOptions {
            layer: Layer::Top,
            namespace: &self.namespace,
            keyboard: self.keyboard,
            anchors: &[Edge::Top, Edge::Bottom, Edge::Left, Edge::Right],
            exclusive: Some(0),
            ..Default::default()
        });
    }

    /// Put the panel above the taskbar on `monitor`.
    pub fn place(&self, monitor: &gdk::Monitor, side: Option<Side>, x: Option<f64>) {
        self.ensure_layer();
        let side = side.unwrap_or(self.side.get());
        self.window.set_monitor(Some(monitor));
        self.content.set_halign(match side {
            Side::Left | Side::X => gtk::Align::Start,
            Side::Right => gtk::Align::End,
            Side::Center => gtk::Align::Center,
        });
        let margin = match (side, x) {
            (Side::X, Some(x)) => x.max(0.0) as i32,
            _ => 0,
        };
        self.content.set_margin_start(margin);
    }

    fn animations(&self) -> bool {
        gtk::Settings::default().is_some_and(|s| s.is_gtk_enable_animations())
    }

    pub fn popup(self: &Rc<Self>, monitor: &gdk::Monitor, side: Option<Side>, x: Option<f64>) {
        if self.is_open.get() && self.monitor.borrow().as_ref() == Some(monitor) {
            self.close();
            return;
        }
        FlyoutManager::open(self);
        self.cancel_animations();
        *self.monitor.borrow_mut() = Some(monitor.clone());
        self.place(monitor, side, x);
        self.window.set_keyboard_mode(self.keyboard);
        if let Some(surface) = self.window.surface() {
            surface.set_input_region(None);
        }
        self.content.set_sensitive(true);
        self.is_open.set(true);
        if let Some(f) = self.on_open.borrow().as_ref() {
            f();
        }
        if self.animations() {
            self.content.add_css_class("opening");
            let weak = Rc::downgrade(self);
            let id = glib::timeout_add_local_once(Duration::from_millis(300), move || {
                if let Some(f) = weak.upgrade() {
                    f.open_source.borrow_mut().take();
                    f.content.remove_css_class("opening");
                }
            });
            *self.open_source.borrow_mut() = Some(id);
        }
        self.window.present();
        self.opened.notify();
    }

    fn cancel_animations(&self) {
        for source in [&self.open_source, &self.close_source] {
            if let Some(id) = source.borrow_mut().take() {
                id.remove();
            }
        }
        self.content.remove_css_class("opening");
        self.content.remove_css_class("closing");
    }

    fn finish_close(&self) {
        self.cancel_animations();
        self.window.set_visible(false);
    }

    fn dismiss_popovers(widget: &gtk::Widget) {
        let mut child = widget.first_child();
        while let Some(c) = child {
            if let Some(p) = c.downcast_ref::<gtk::Popover>() {
                p.popdown();
            }
            Self::dismiss_popovers(&c);
            child = c.next_sibling();
        }
    }

    pub fn toggle(self: &Rc<Self>, monitor: Option<&gdk::Monitor>, side: Option<Side>, x: Option<f64>) {
        let same = monitor.is_none() || self.monitor.borrow().as_ref() == monitor;
        if self.is_open.get() && same {
            self.close();
            return;
        }
        let target = monitor.cloned().or_else(|| self.monitor());
        if let Some(m) = target {
            self.popup(&m, side, x);
        }
    }

    pub fn close(&self) {
        if !self.is_open.replace(false) {
            return;
        }
        self.cancel_animations();
        // Keep only the visual tail: release keyboard, pointer input and child grabs now.
        self.window.set_keyboard_mode(KeyboardMode::None);
        if let Some(surface) = self.window.surface() {
            surface.set_input_region(Some(&gtk::cairo::Region::create()));
        }
        Self::dismiss_popovers(self.content.upcast_ref());
        gtk::prelude::GtkWindowExt::set_focus(&self.window, None::<&gtk::Widget>);
        self.content.set_sensitive(false);
        if self.window.is_mapped() && self.animations() {
            self.content.add_css_class("closing");
            let window = self.window.downgrade();
            let content = self.content.downgrade();
            let id = glib::timeout_add_local_once(Duration::from_millis(120), move || {
                if let Some(c) = content.upgrade() {
                    c.remove_css_class("closing");
                }
                if let Some(w) = window.upgrade() {
                    w.set_visible(false);
                }
            });
            *self.close_source.borrow_mut() = Some(id);
        } else {
            self.window.set_visible(false);
        }
        FlyoutManager::closed(self);
        if let Some(f) = self.on_close.borrow().as_ref() {
            f();
        }
        self.closed.notify();
    }
}

/// Remove every child of a box.
pub fn clear(container: &impl IsA<gtk::Widget>) {
    let container = container.as_ref();
    while let Some(child) = container.first_child() {
        if let Some(b) = container.downcast_ref::<gtk::Box>() {
            b.remove(&child);
        } else if let Some(l) = container.downcast_ref::<gtk::ListBox>() {
            l.remove(&child);
        } else if let Some(f) = container.downcast_ref::<gtk::FlowBox>() {
            f.remove(&child);
        } else if let Some(g) = container.downcast_ref::<gtk::Grid>() {
            g.remove(&child);
        } else {
            child.unparent();
        }
    }
}

pub fn icon_button(icon: &str, tooltip: Option<&str>, css: &str, callback: Option<Box<dyn Fn()>>) -> gtk::Button {
    let b = gtk::Button::from_icon_name(icon);
    if let Some(t) = tooltip {
        b.set_tooltip_text(Some(t));
    }
    for c in css.split_whitespace() {
        b.add_css_class(c);
    }
    if let Some(cb) = callback {
        b.connect_clicked(move |_| cb());
    }
    b
}

use gtk::gio;
