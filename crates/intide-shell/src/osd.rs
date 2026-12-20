//! Volume / brightness OSD above the taskbar (Windows 11 style pill).

use std::cell::RefCell;
use std::rc::Rc;
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, glib};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer, LayerShell};

use crate::surface::{LayerOptions, layer_window};

pub struct Osd {
    window: gtk::Window,
    icon: gtk::Image,
    bar: gtk::LevelBar,
    value: gtk::Label,
    hide: RefCell<Option<glib::SourceId>>,
}

impl Osd {
    pub fn new(app: &adw::Application) -> Rc<Osd> {
        let window = gtk::Window::builder().application(app).can_target(false).build();
        layer_window(&window, LayerOptions {
            layer: Layer::Overlay,
            anchors: &[Edge::Bottom],
            namespace: "intide-osd",
            keyboard: KeyboardMode::None,
            margins: &[(Edge::Bottom, 24)],
            ..Default::default()
        });
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        row.add_css_class("osd-pill");
        let icon = gtk::Image::builder().pixel_size(16).build();
        let bar = gtk::LevelBar::builder().min_value(0.0).max_value(1.0).hexpand(true).build();
        bar.set_size_request(120, -1);
        let value = gtk::Label::builder().width_chars(3).xalign(1.0).build();
        row.append(&icon);
        row.append(&bar);
        row.append(&value);
        window.set_child(Some(&row));
        Rc::new(Osd { window, icon, bar, value, hide: RefCell::new(None) })
    }

    pub fn show_value(self: &Rc<Self>, icon: &str, fraction: f64, monitor: Option<&gdk::Monitor>) {
        if let Some(m) = monitor {
            self.window.set_monitor(Some(m));
        }
        self.icon.set_icon_name(Some(icon));
        self.bar.set_value(fraction.clamp(0.0, 1.0));
        self.value.set_text(&(fraction * 100.0).round().to_string());
        self.window.present();
        if let Some(id) = self.hide.borrow_mut().take() {
            id.remove();
        }
        let weak = Rc::downgrade(self);
        let id = glib::timeout_add_local_once(Duration::from_millis(1500), move || {
            if let Some(o) = weak.upgrade() {
                o.hide.borrow_mut().take();
                o.window.set_visible(false);
            }
        });
        *self.hide.borrow_mut() = Some(id);
    }
}
