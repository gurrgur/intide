//! Small flyouts: Run dialog (Win+R) and the power user menu (Win+X).

use std::cell::RefCell;
use std::rc::Rc;

use gtk::prelude::*;
use gtk::{gio, glib};
use gtk4_layer_shell::KeyboardMode;
use intide_common::apps::{launch_preferred, open_uri, spawn};
use intide_common::paths;
use intide_services::power;

use crate::surface::{Flyout, Side};

pub struct RunDialog {
    pub flyout: Rc<Flyout>,
}

fn home_uri() -> String {
    gio::File::for_path(paths::home()).uri().to_string()
}

impl RunDialog {
    pub fn new() -> Rc<RunDialog> {
        let flyout = Flyout::new("intide-run", Side::Left, KeyboardMode::Exclusive, Some("run-dialog"));
        let body = gtk::Box::new(gtk::Orientation::Vertical, 12);
        let head = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        let icon = gtk::Image::from_icon_name("system-run-symbolic");
        icon.set_pixel_size(32);
        head.append(&icon);
        head.append(&gtk::Label::builder()
            .label("Type the name of a program, folder, document or internet resource, and it will be opened for you.")
            .wrap(true).xalign(0.0).max_width_chars(40).build());
        body.append(&head);
        let entry = gtk::Entry::builder().placeholder_text("Open:").hexpand(true).build();
        body.append(&entry);
        let buttons = gtk::Box::builder().spacing(8).halign(gtk::Align::End).build();
        let ok = gtk::Button::with_label("OK");
        ok.add_css_class("suggested-action");
        let cancel = gtk::Button::with_label("Cancel");
        buttons.append(&ok);
        buttons.append(&cancel);
        body.append(&buttons);
        flyout.set_body(&body);
        let history: Rc<RefCell<Vec<String>>> = Rc::new(RefCell::new(Vec::new()));
        let run = {
            let (entry, history, weak) = (entry.clone(), history.clone(), Rc::downgrade(&flyout));
            Rc::new(move || {
                let text = entry.text().trim().to_owned();
                if text.is_empty() {
                    return;
                }
                history.borrow_mut().retain(|h| h != &text);
                history.borrow_mut().push(text.clone());
                if let Some(f) = weak.upgrade() {
                    f.close();
                }
                if text.contains("://") {
                    open_uri(&text);
                } else if text.starts_with('/') || text.starts_with('~') {
                    let path = match text.strip_prefix('~') {
                        Some(rest) => format!("{}{rest}", paths::home().display()),
                        None => text,
                    };
                    open_uri(&gio::File::for_path(path).uri());
                } else {
                    spawn(&["/bin/sh", "-c", &text], text.split_whitespace().next());
                }
            })
        };
        let r = run.clone();
        entry.connect_activate(move |_| r());
        ok.connect_clicked(move |_| run());
        let weak = Rc::downgrade(&flyout);
        cancel.connect_clicked(move |_| {
            if let Some(f) = weak.upgrade() {
                f.close();
            }
        });
        *flyout.on_open.borrow_mut() = Some(Box::new(move || {
            entry.set_text(history.borrow().last().map(String::as_str).unwrap_or(""));
            let entry = entry.clone();
            glib::idle_add_local_once(move || {
                entry.grab_focus();
                entry.select_region(0, -1);
            });
        }));
        Rc::new(RunDialog { flyout })
    }
}

pub struct PowerMenu {
    pub flyout: Rc<Flyout>,
}

/// Actions the power menu needs from the shell.
pub struct PowerMenuHooks {
    pub open_search: Box<dyn Fn()>,
    pub open_run: Box<dyn Fn()>,
    pub show_desktop: Box<dyn Fn()>,
}

impl PowerMenu {
    pub fn new(hooks: PowerMenuHooks) -> Rc<PowerMenu> {
        let flyout = Flyout::new("intide-power-menu", Side::Left, KeyboardMode::Exclusive, Some("power-menu"));
        let hooks = Rc::new(hooks);
        let body = gtk::Box::new(gtk::Orientation::Vertical, 1);
        let add = |target: &gtk::Box, label: &str, cb: Rc<dyn Fn()>| {
            let b = gtk::Button::with_label(label);
            if let Some(l) = b.child().and_downcast::<gtk::Label>() {
                l.set_xalign(0.0);
            }
            b.add_css_class("flat");
            b.add_css_class("menu-item");
            let weak = Rc::downgrade(&flyout);
            b.connect_clicked(move |_| {
                if let Some(f) = weak.upgrade() {
                    f.close();
                }
                cb();
            });
            target.append(&b);
        };
        let settings = |page: &'static str| -> Rc<dyn Fn()> {
            Rc::new(move || {
                spawn(&["intide-settings", page], None);
            })
        };
        let h = hooks.clone();
        let h2 = hooks.clone();
        let items: Vec<Option<(&str, Rc<dyn Fn()>)>> = vec![
            Some(("Apps", settings("default-apps"))),
            Some(("Power", settings("power"))),
            Some(("System", settings("about"))),
            Some(("Devices", settings("bluetooth"))),
            Some(("Network", settings("network"))),
            None,
            Some(("Terminal", Rc::new(|| {
                launch_preferred("terminal", &[]);
            }))),
            Some(("System monitor", Rc::new(|| {
                launch_preferred("task_manager", &[]);
            }))),
            Some(("Settings", Rc::new(|| {
                spawn(&["intide-settings"], None);
            }))),
            Some(("Files", Rc::new(|| open_uri(&home_uri())))),
            Some(("Search", Rc::new(move || (h.open_search)()))),
            Some(("Run", Rc::new(move || (h2.open_run)()))),
            None,
        ];
        for item in items {
            match item {
                None => body.append(&gtk::Separator::new(gtk::Orientation::Horizontal)),
                Some((label, cb)) => add(&body, label, cb),
            }
        }
        // Power actions open in a submenu.
        let sub = gtk::Box::new(gtk::Orientation::Vertical, 1);
        sub.add_css_class("submenu");
        add(&sub, "Lock", Rc::new(power::lock));
        add(&sub, "Log out", Rc::new(|| {
            if let Err(e) = power::logout() {
                eprintln!("intide: logout: {e}");
            }
        }));
        if power::can("Suspend") {
            add(&sub, "Sleep", Rc::new(power::suspend));
        }
        add(&sub, "Shut down", Rc::new(power::power_off));
        add(&sub, "Restart", Rc::new(power::reboot));
        let revealer = gtk::Revealer::builder().child(&sub).transition_type(gtk::RevealerTransitionType::SlideDown).transition_duration(120).build();
        let toggle = gtk::Button::new();
        toggle.add_css_class("flat");
        toggle.add_css_class("menu-item");
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        row.append(&gtk::Label::builder().label("Shut down or log out").xalign(0.0).hexpand(true).build());
        let arrow = gtk::Image::from_icon_name("pan-end-symbolic");
        row.append(&arrow);
        toggle.set_child(Some(&row));
        let flip = {
            let (revealer, arrow) = (revealer.clone(), arrow.clone());
            Rc::new(move |on: bool| {
                revealer.set_reveal_child(on);
                arrow.set_icon_name(Some(if on { "pan-down-symbolic" } else { "pan-end-symbolic" }));
            })
        };
        let (f, r) = (flip.clone(), revealer.clone());
        toggle.connect_clicked(move |_| f(!r.reveals_child()));
        body.append(&toggle);
        body.append(&revealer);
        body.append(&gtk::Separator::new(gtk::Orientation::Horizontal));
        let h = hooks.clone();
        add(&body, "Desktop", Rc::new(move || (h.show_desktop)()));
        flyout.set_body(&body);
        *flyout.on_open.borrow_mut() = Some(Box::new(move || {
            revealer.set_transition_duration(0);
            flip(false);
            revealer.set_transition_duration(120);
        }));
        Rc::new(PowerMenu { flyout })
    }
}
