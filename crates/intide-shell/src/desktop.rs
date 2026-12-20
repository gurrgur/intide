//! Wallpaper surface per monitor, with the desktop right-click menu.

use std::cell::RefCell;
use std::path::PathBuf;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{gdk, gio, glib};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer};
use intide_common::apps::{launch_preferred, spawn};
use intide_common::config::Config;
use intide_common::paths;

use crate::surface::{LayerOptions, layer_window};

thread_local! {
    static TEXTURE: RefCell<Option<((PathBuf, std::time::SystemTime), Option<gdk::Texture>)>> = const { RefCell::new(None) };
    static COLOR: RefCell<Option<gtk::CssProvider>> = const { RefCell::new(None) };
}

fn set_color(color: &str) {
    COLOR.with(|c| {
        let mut c = c.borrow_mut();
        let provider = c.get_or_insert_with(|| {
            let p = gtk::CssProvider::new();
            if let Some(d) = gdk::Display::default() {
                gtk::style_context_add_provider_for_display(&d, &p, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
            }
            p
        });
        provider.load_from_string(&format!("window.desktop {{ background: {color}; }}"));
    });
}

fn texture(path: &PathBuf) -> Option<gdk::Texture> {
    let mtime = std::fs::metadata(path).and_then(|m| m.modified()).ok()?;
    let key = (path.clone(), mtime);
    TEXTURE.with(|t| {
        if let Some((k, tex)) = t.borrow().as_ref() {
            if *k == key {
                return tex.clone();
            }
        }
        let tex = match gdk::Texture::from_filename(path) {
            Ok(t) => Some(t),
            Err(e) => {
                eprintln!("intide: wallpaper {}: {}", path.display(), e.message());
                None
            }
        };
        *t.borrow_mut() = Some((key, tex.clone()));
        tex
    })
}

pub struct Desktop {
    pub window: gtk::Window,
    picture: gtk::Picture,
    popover: RefCell<Option<gtk::PopoverMenu>>,
}

impl Desktop {
    pub fn new(app: &adw::Application, monitor: &gdk::Monitor) -> Rc<Desktop> {
        let window = gtk::Window::builder().application(app).build();
        layer_window(&window, LayerOptions {
            layer: Layer::Background,
            anchors: &[Edge::Top, Edge::Bottom, Edge::Left, Edge::Right],
            monitor: Some(monitor),
            namespace: "intide-desktop",
            keyboard: KeyboardMode::None,
            exclusive: Some(-1),
            ..Default::default()
        });
        window.add_css_class("desktop");
        let picture = gtk::Picture::builder().can_shrink(true).hexpand(true).vexpand(true).build();
        window.set_child(Some(&picture));
        let desktop = Rc::new(Desktop { window, picture, popover: RefCell::new(None) });
        let weak = Rc::downgrade(&desktop);
        Config::get().connect_changed(move |k| {
            if (k == "appearance" || k.starts_with("appearance.wallpaper") || k.starts_with("appearance.tides"))
                && let Some(d) = weak.upgrade()
            {
                d.update();
            }
        });
        let rc = gtk::GestureClick::builder().button(3).build();
        let weak = Rc::downgrade(&desktop);
        rc.connect_pressed(move |_, _, x, y| {
            if let Some(d) = weak.upgrade() {
                d.menu(x, y);
            }
        });
        desktop.window.add_controller(rc);
        desktop.update();
        desktop.window.present();
        desktop
    }

    fn update(&self) {
        let config = Config::get();
        if let Some(monitor) = gtk4_layer_shell::LayerShell::monitor(&self.window)
            && crate::tides::apply(&self.picture, &monitor)
        {
            return;
        }
        let raw = config.string("appearance.wallpaper");
        let path = match raw.strip_prefix('~') {
            Some(rest) => PathBuf::from(format!("{}{rest}", paths::home().display())),
            None => PathBuf::from(&raw),
        };
        let solid = config.bool("appearance.wallpaper_solid");
        let mut tex = if solid || raw.is_empty() { None } else { texture(&path) };
        if !solid && raw.is_empty() {
            for candidate in ["/usr/share/backgrounds/gnome/adwaita-d.jpg", "/usr/share/backgrounds/gnome/adwaita-l.jpg", "/usr/share/backgrounds/default.png"] {
                let p = PathBuf::from(candidate);
                if p.exists() {
                    tex = texture(&p);
                    break;
                }
            }
        }
        self.picture.set_paintable(tex.as_ref());
        self.picture.set_content_fit(match config.string("appearance.wallpaper_mode").as_str() {
            "fit" => gtk::ContentFit::Contain,
            "stretch" => gtk::ContentFit::Fill,
            "center" => gtk::ContentFit::ScaleDown,
            _ => gtk::ContentFit::Cover,
        });
        let color = config.string("appearance.wallpaper_color");
        set_color(if color.is_empty() { "#1c3f6e" } else { &color });
    }

    fn menu(&self, x: f64, y: f64) {
        let menu = gio::Menu::new();
        let actions = gio::SimpleActionGroup::new();
        let entries: [(&str, &str, Box<dyn Fn()>); 3] = [
            ("display", "Display settings", Box::new(|| {
                spawn(&["intide-settings", "display"], None);
            })),
            ("personalize", "Personalize", Box::new(|| {
                spawn(&["intide-settings", "background"], None);
            })),
            ("terminal", "Open in Terminal", Box::new(|| {
                launch_preferred("terminal", &[]);
            })),
        ];
        for (name, label, cb) in entries {
            let action = gio::SimpleAction::new(name, None);
            action.connect_activate(move |_, _| cb());
            actions.add_action(&action);
            menu.append(Some(label), Some(&format!("desk.{name}")));
        }
        self.window.insert_action_group("desk", Some(&actions));
        if let Some(old) = self.popover.borrow_mut().take() {
            old.unparent();
        }
        let pop = gtk::PopoverMenu::from_model(Some(&menu));
        pop.set_has_arrow(false);
        pop.add_css_class("intide-menu");
        pop.set_parent(&self.picture);
        pop.set_pointing_to(Some(&gdk::Rectangle::new(x as i32, y as i32, 1, 1)));
        pop.set_position(gtk::PositionType::Bottom);
        // GTK centers bottom popovers on the anchor; measure contents, including CSS padding.
        if let Some(child) = pop.first_child() {
            let (_, natural, _, _) = child.measure(gtk::Orientation::Horizontal, -1);
            pop.set_offset(natural / 2, 0);
        }
        pop.popup();
        *self.popover.borrow_mut() = Some(pop);
    }
}

#[allow(dead_code)]
fn _unused(_: glib::Propagation) {}
