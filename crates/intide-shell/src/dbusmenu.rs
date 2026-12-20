//! com.canonical.dbusmenu client: turns an app's tray menu into a
//! `gio::Menu` + action group for `gtk::PopoverMenu`.

use std::rc::{Rc, Weak};

use gtk::prelude::*;
use gtk::{gio, glib};
use intide_common::signal::Signal;

const IFACE: &str = "com.canonical.dbusmenu";

pub struct DBusMenu {
    bus: gio::DBusConnection,
    name: String,
    path: String,
    pub model: gio::Menu,
    pub actions: gio::SimpleActionGroup,
    _sub: gio::SignalSubscription,
    weak: std::cell::RefCell<Weak<DBusMenu>>,
    pub updated: Signal,
}

fn prop<T: glib::variant::FromVariant>(props: &glib::VariantDict, key: &str) -> Option<T> {
    props.lookup::<T>(key).ok().flatten()
}

impl DBusMenu {
    pub fn new(bus: &gio::DBusConnection, name: &str, path: &str) -> Rc<DBusMenu> {
        let weak_cell: Rc<std::cell::RefCell<Weak<DBusMenu>>> = Rc::new(std::cell::RefCell::new(Weak::new()));
        let w = weak_cell.clone();
        let sub = bus.subscribe_to_signal(Some(name), Some(IFACE), None, Some(path), None, gio::DBusSignalFlags::NONE, move |s| {
            if matches!(s.signal_name, "LayoutUpdated" | "ItemsPropertiesUpdated") {
                if let Some(m) = w.borrow().upgrade() {
                    m.refresh();
                }
            }
        });
        let menu = Rc::new(DBusMenu {
            bus: bus.clone(),
            name: name.to_owned(),
            path: path.to_owned(),
            model: gio::Menu::new(),
            actions: gio::SimpleActionGroup::new(),
            _sub: sub,
            weak: std::cell::RefCell::new(Weak::new()),
            updated: Signal::new(),
        });
        *weak_cell.borrow_mut() = Rc::downgrade(&menu);
        *menu.weak.borrow_mut() = Rc::downgrade(&menu);
        menu.refresh();
        menu
    }

    pub fn refresh(&self) {
        let weak = self.weak.borrow().clone();
        let name = self.name.clone();
        let props: Vec<String> = Vec::new();
        self.bus.call(Some(&self.name), &self.path, IFACE, "GetLayout", Some(&(0i32, -1i32, props).to_variant()), None,
            gio::DBusCallFlags::NONE, 3000, gio::Cancellable::NONE, move |r| {
                let Some(m) = weak.upgrade() else { return };
                match r {
                    Ok(reply) => m.apply_layout(&reply.child_value(1)),
                    Err(e) => eprintln!("intide: dbusmenu {name}: {}", e.message()),
                }
            });
    }

    pub fn about_to_show(&self) {
        let weak = self.weak.borrow().clone();
        self.bus.call(Some(&self.name), &self.path, IFACE, "AboutToShow", Some(&(0i32,).to_variant()), None,
            gio::DBusCallFlags::NONE, 1000, gio::Cancellable::NONE, move |r| {
                if let (Some(m), Ok(reply)) = (weak.upgrade(), r) {
                    if reply.child_value(0).get::<bool>().unwrap_or(false) {
                        m.refresh();
                    }
                }
            });
    }

    fn apply_layout(&self, layout: &glib::Variant) {
        for a in self.actions.list_actions() {
            self.actions.remove_action(&a);
        }
        self.model.remove_all();
        // layout: (ia{sv}av)
        self.fill(&self.model, &layout.child_value(2));
        self.updated.notify();
    }

    fn fill(&self, menu: &gio::Menu, children: &glib::Variant) {
        let mut section = gio::Menu::new();
        for child in children.iter() {
            let child = child.as_variant().unwrap_or(child);
            let id: i32 = child.child_value(0).get().unwrap_or(0);
            let props = glib::VariantDict::new(Some(&child.child_value(1)));
            let sub = child.child_value(2);
            if !prop::<bool>(&props, "visible").unwrap_or(true) {
                continue;
            }
            if prop::<String>(&props, "type").as_deref() == Some("separator") {
                if section.n_items() > 0 {
                    menu.append_section(None, &section);
                }
                section = gio::Menu::new();
                continue;
            }
            let label = prop::<String>(&props, "label").unwrap_or_default().replace("__", "\0").replace('_', "").replace('\0', "_");
            let action_name = format!("i{id}");
            let action = match prop::<String>(&props, "toggle-type").as_deref() {
                Some("checkmark" | "radio") => {
                    gio::SimpleAction::new_stateful(&action_name, None, &(prop::<i32>(&props, "toggle-state").unwrap_or(0) == 1).to_variant())
                }
                _ => gio::SimpleAction::new(&action_name, None),
            };
            action.set_enabled(prop::<bool>(&props, "enabled").unwrap_or(true));
            let weak = self.weak.borrow().clone();
            action.connect_activate(move |_, _| {
                if let Some(m) = weak.upgrade() {
                    m.click(id);
                }
            });
            self.actions.add_action(&action);
            let has_children = sub.n_children() > 0;
            let item = if prop::<String>(&props, "children-display").as_deref() == Some("submenu") || has_children {
                let submenu = gio::Menu::new();
                self.fill(&submenu, &sub);
                gio::MenuItem::new_submenu(Some(&label), &submenu)
            } else {
                let item = gio::MenuItem::new(Some(&label), Some(&format!("dbusmenu.{action_name}")));
                if let Some(icon) = prop::<String>(&props, "icon-name").filter(|i| !i.is_empty()) {
                    item.set_icon(&gio::ThemedIcon::new(&icon));
                }
                item
            };
            section.append_item(&item);
        }
        if section.n_items() > 0 {
            menu.append_section(None, &section);
        }
    }

    pub fn click(&self, id: i32) {
        self.bus.call(Some(&self.name), &self.path, IFACE, "Event",
            Some(&(id, "clicked", 0i32.to_variant(), 0u32).to_variant()), None, gio::DBusCallFlags::NONE, 1000,
            gio::Cancellable::NONE, |_| {});
    }
}
