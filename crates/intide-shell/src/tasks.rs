//! Taskbar window buttons: pinned apps and running windows, grouped by app.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gio_unix::prelude::*;
use gtk::prelude::*;
use gtk::{gdk, gio, glib, pango};
use intide_common::apps::{self, Apps};
use intide_common::config::Config;

use crate::previews::PreviewManager;
use crate::windows::{Window, WindowTracker};

/// One app on the taskbar: maybe pinned, with 0..n windows.
#[derive(Clone)]
pub struct Group {
    pub key: String,
    pub app: Option<gio_unix::DesktopAppInfo>,
    pub app_id: Option<String>,
    pub windows: Vec<Window>,
}

impl Group {
    pub fn name(&self) -> String {
        match &self.app {
            Some(a) => a.display_name().to_string(),
            None => self.app_id.clone().filter(|s| !s.is_empty()).unwrap_or_else(|| "Application".into()),
        }
    }

    pub fn desktop_id(&self) -> Option<String> {
        self.app.as_ref().and_then(|a| a.id()).map(|s| s.to_string())
    }

    fn icon(&self) -> gio::Icon {
        apps::icon_for(self.app.as_ref(), self.app_id.as_deref())
    }
}

/// Icon (+ optional label) with the Windows 11 running/active pill.
pub struct TaskButton {
    pub widget: gtk::Overlay,
    icon: gtk::Image,
    label: gtk::Label,
    group: RefCell<Group>,
    tasklist: Weak<TaskList>,
}

impl TaskButton {
    fn new(tasklist: &Rc<TaskList>, group: Group) -> Rc<TaskButton> {
        let widget = gtk::Overlay::new();
        widget.add_css_class("task");
        widget.set_focusable(true);
        let content = gtk::Box::builder().spacing(8).halign(gtk::Align::Center).valign(gtk::Align::Center).build();
        content.add_css_class("task-content");
        let icon = gtk::Image::builder().pixel_size(24).build();
        let label = gtk::Label::builder().ellipsize(pango::EllipsizeMode::End).xalign(0.0).max_width_chars(18).width_chars(14).build();
        label.add_css_class("task-label");
        content.append(&icon);
        content.append(&label);
        widget.set_child(Some(&content));
        let pill = gtk::Box::builder().halign(gtk::Align::Center).valign(gtk::Align::End).build();
        pill.add_css_class("pill");
        widget.add_overlay(&pill);
        let button = Rc::new(TaskButton { widget, icon, label, group: RefCell::new(group), tasklist: Rc::downgrade(tasklist) });

        let click = gtk::GestureClick::builder().button(0).build();
        let weak = Rc::downgrade(&button);
        click.connect_released(move |gesture, _, _, _| {
            if let Some(b) = weak.upgrade() {
                b.on_click(gesture.current_button(), gesture.current_event_state());
            }
        });
        button.widget.add_controller(click);
        let motion = gtk::EventControllerMotion::new();
        let weak = Rc::downgrade(&button);
        motion.connect_enter(move |_, _, _| {
            if let Some(b) = weak.upgrade() {
                b.widget.add_css_class("hover");
                PreviewManager::get().enter(&b);
            }
        });
        let weak = Rc::downgrade(&button);
        motion.connect_leave(move |_| {
            if let Some(b) = weak.upgrade() {
                b.widget.remove_css_class("hover");
                if let Some(p) = PreviewManager::instance() {
                    p.leave(&b);
                }
            }
        });
        button.widget.add_controller(motion);
        let weak = Rc::downgrade(&button);
        button.widget.connect_unmap(move |_| {
            let weak = weak.clone();
            glib::idle_add_local_once(move || {
                if let Some(b) = weak.upgrade() {
                    if !b.widget.is_mapped() {
                        if let Some(p) = PreviewManager::instance() {
                            p.cancel(Some(&b));
                        }
                    }
                }
            });
        });
        button.widget.set_has_tooltip(true);
        let weak = Rc::downgrade(&button);
        button.widget.connect_query_tooltip(move |_, _, _, keyboard, tooltip| {
            let Some(b) = weak.upgrade() else { return false };
            let g = b.group.borrow();
            match g.windows.len() {
                0 => tooltip.set_text(Some(&g.name())),
                1 if keyboard => tooltip.set_text(Some(if g.windows[0].title.is_empty() { &g.windows[0].app_id } else { &g.windows[0].title })),
                n if keyboard && n > 1 => tooltip.set_text(Some(&format!("{} — {n} windows", g.name()))),
                _ => return false,
            }
            true
        });

        // Drag pinned buttons to reorder.
        let drag = gtk::DragSource::builder().actions(gdk::DragAction::MOVE).build();
        let weak = Rc::downgrade(&button);
        drag.connect_prepare(move |_, _, _| {
            let b = weak.upgrade()?;
            if let Some(p) = PreviewManager::instance() {
                p.cancel(Some(&b));
            }
            let g = b.group.borrow();
            let id = g.desktop_id()?;
            let list = b.tasklist.upgrade()?;
            list.pinned().contains(&g.key).then(|| gdk::ContentProvider::for_value(&id.to_value()))
        });
        let weak = Rc::downgrade(&button);
        drag.connect_drag_begin(move |src, _| {
            let Some(b) = weak.upgrade() else { return };
            let theme = gtk::IconTheme::for_display(&b.widget.display());
            let icon = b.group.borrow().icon();
            let paintable = theme.lookup_by_gicon(&icon, 32, b.widget.scale_factor(), gtk::TextDirection::None, gtk::IconLookupFlags::empty());
            src.set_icon(Some(&paintable), 16, 16);
        });
        button.widget.add_controller(drag);
        let drop = gtk::DropTarget::new(glib::Type::STRING, gdk::DragAction::MOVE);
        let weak = Rc::downgrade(&button);
        drop.connect_drop(move |_, value, _, _| {
            let Some(b) = weak.upgrade() else { return false };
            let (Ok(moved), Some(before)) = (value.get::<String>(), b.group.borrow().desktop_id()) else { return false };
            if let Some(list) = b.tasklist.upgrade() {
                list.move_pinned(&moved, &before);
            }
            true
        });
        button.widget.add_controller(drop);
        button.update();
        button
    }

    pub fn windows(&self) -> Vec<Window> {
        self.group.borrow().windows.clone()
    }

    pub fn group_name(&self) -> String {
        self.group.borrow().name()
    }

    pub fn monitor(&self) -> Option<gdk::Monitor> {
        self.tasklist.upgrade().map(|l| l.monitor.clone())
    }

    fn main_window(&self) -> Option<Window> {
        let g = self.group.borrow();
        g.windows.iter().find(|w| w.activated).or_else(|| g.windows.iter().max_by_key(|w| w.focus_ts)).cloned()
    }

    fn update(&self) {
        let show_labels = self.tasklist.upgrade().is_some_and(|l| l.show_labels());
        let g = self.group.borrow().clone();
        self.icon.set_from_gicon(&g.icon());
        let wins = &g.windows;
        self.label.set_visible(show_labels && !wins.is_empty());
        if let Some(w) = self.main_window() {
            self.label.set_text(&if w.title.is_empty() { g.name() } else { w.title.clone() });
        }
        let accessible = match wins.len() {
            0 => g.name(),
            1 => if wins[0].title.is_empty() { g.name() } else { wins[0].title.clone() },
            n => format!("{} — {n} windows", g.name()),
        };
        self.widget.update_property(&[gtk::accessible::Property::Label(&accessible)]);
        let active = wins.iter().any(|w| w.activated && !w.minimized);
        for (class, on) in [("running", !wins.is_empty()), ("active", active), ("multiple", wins.len() > 1), ("labeled", self.label.is_visible())] {
            if on {
                self.widget.add_css_class(class);
            } else {
                self.widget.remove_css_class(class);
            }
        }
    }

    fn on_click(self: &Rc<Self>, button: u32, state: gdk::ModifierType) {
        let g = self.group.borrow().clone();
        let shift = state.contains(gdk::ModifierType::SHIFT_MASK);
        let running_click = button == 1 && !g.windows.is_empty() && !shift;
        if !running_click {
            if let Some(p) = PreviewManager::instance() {
                p.cancel(None);
            }
        }
        let tracker = WindowTracker::get();
        match button {
            1 if g.windows.is_empty() || shift => self.launch(),
            1 if g.windows.len() == 1 => tracker.toggle(&g.windows[0]),
            1 => {
                // Focus timestamps reorder MRU lists; window identity gives a stable ring.
                let mut wins = g.windows.clone();
                wins.sort_by(|a, b| a.id.cmp(&b.id));
                let active = wins.iter().position(|w| w.activated && !w.minimized);
                let chosen = match active {
                    Some(i) => wins[(i + 1) % wins.len()].clone(),
                    None => wins.iter().max_by_key(|w| w.focus_ts).cloned().unwrap(),
                };
                tracker.activate(&chosen);
            }
            2 => self.launch(),
            3 => {
                if let Some(list) = self.tasklist.upgrade() {
                    list.show_context_menu(self);
                }
            }
            _ => {}
        }
    }

    fn launch(&self) {
        let Some(app) = self.group.borrow().app.clone() else { return };
        self.widget.add_css_class("launching");
        let w = self.widget.downgrade();
        glib::timeout_add_local_once(Duration::from_millis(600), move || {
            if let Some(w) = w.upgrade() {
                w.remove_css_class("launching");
            }
        });
        apps::launch(&app, &[], None);
    }
}

/// The middle part of the taskbar.
pub struct TaskList {
    pub widget: gtk::Box,
    pub connector: String,
    pub monitor: gdk::Monitor,
    buttons: RefCell<Vec<(String, Rc<TaskButton>)>>,
    popover: RefCell<Option<gtk::Popover>>,
    weak: RefCell<Weak<TaskList>>,
}

thread_local! {
    static LISTS: RefCell<Vec<Weak<TaskList>>> = const { RefCell::new(Vec::new()) };
}

impl TaskList {
    pub fn new(monitor: &gdk::Monitor) -> Rc<TaskList> {
        let widget = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        widget.add_css_class("tasklist");
        let list = Rc::new(TaskList {
            widget,
            connector: monitor.connector().map(|c| c.to_string()).unwrap_or_default(),
            monitor: monitor.clone(),
            buttons: RefCell::new(Vec::new()),
            popover: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
        });
        *list.weak.borrow_mut() = Rc::downgrade(&list);
        LISTS.with(|l| {
            let mut l = l.borrow_mut();
            l.retain(|w| w.strong_count() > 0);
            l.push(Rc::downgrade(&list));
        });
        let weak = Rc::downgrade(&list);
        WindowTracker::get().changed.connect(move |_| {
            if let Some(l) = weak.upgrade() {
                l.rebuild();
            }
        });
        let weak = Rc::downgrade(&list);
        Apps::get().changed.connect(move |_| {
            if let Some(l) = weak.upgrade() {
                l.rebuild();
            }
        });
        let weak = Rc::downgrade(&list);
        Config::get().connect_changed(move |key| {
            if matches!(key, "pinned" | "taskbar.combine" | "taskbar.buttons_on" | "taskbar.current_workspace_only") {
                if let Some(l) = weak.upgrade() {
                    l.rebuild();
                }
            }
        });
        list.rebuild();
        list
    }

    pub fn show_labels(&self) -> bool {
        Config::get().string("taskbar.combine") == "never"
    }

    pub fn pinned(&self) -> Vec<String> {
        Config::get().strings("pinned")
    }

    /// Whether `widget` (or an ancestor up to the list) is a task button with windows.
    pub fn button_for(&self, widget: &gtk::Widget) -> Option<Rc<TaskButton>> {
        self.buttons.borrow().iter().find(|(_, b)| b.widget.upcast_ref::<gtk::Widget>() == widget).map(|(_, b)| b.clone())
    }

    fn visible_windows(&self) -> Vec<Window> {
        let config = Config::get();
        let own = config.string("taskbar.buttons_on") == "own";
        let tracker = WindowTracker::get();
        let mut out: Vec<Window> = tracker
            .windows()
            .into_iter()
            .filter(|w| !own || tracker.on_output(w, &self.connector))
            .filter(|w| !config.bool("taskbar.current_workspace_only") || tracker.on_current_workspace(w))
            .collect();
        out.sort_by_key(|w| w.order);
        out
    }

    fn build_groups(&self) -> Vec<Group> {
        let apps = Apps::get();
        let mut groups: HashMap<String, Group> = HashMap::new();
        let mut order: Vec<String> = Vec::new();
        for id in self.pinned() {
            let Some(app) = apps.lookup(&id) else { continue };
            if groups.contains_key(&id) {
                continue;
            }
            groups.insert(id.clone(), Group { key: id.clone(), app: Some(app), app_id: None, windows: Vec::new() });
            order.push(id);
        }
        for w in self.visible_windows() {
            let app = apps.for_app_id(&w.app_id);
            let key = match &app {
                Some(a) => a.id().map(|s| s.to_string()).unwrap_or_default(),
                None => format!("appid:{}", if w.app_id.is_empty() { &w.id } else { &w.app_id }),
            };
            let g = groups.entry(key.clone()).or_insert_with(|| {
                order.push(key.clone());
                Group { key: key.clone(), app, app_id: Some(w.app_id.clone()), windows: Vec::new() }
            });
            if g.app_id.as_deref().is_none_or(str::is_empty) {
                g.app_id = Some(w.app_id.clone());
            }
            g.windows.push(w);
        }
        order.into_iter().filter_map(|k| groups.remove(&k)).collect()
    }

    pub fn rebuild(self: &Rc<Self>) {
        let groups = self.build_groups();
        let never = Config::get().string("taskbar.combine") == "never";
        // "never combine": one button per window, with labels.
        let mut items: Vec<Group> = Vec::new();
        for g in groups {
            if never && g.windows.len() > 1 {
                for w in &g.windows {
                    items.push(Group { key: format!("{}#{}", g.key, w.id), app: g.app.clone(), app_id: g.app_id.clone(), windows: vec![w.clone()] });
                }
            } else {
                items.push(g);
            }
        }
        let keys: Vec<&String> = items.iter().map(|g| &g.key).collect();
        {
            let mut buttons = self.buttons.borrow_mut();
            buttons.retain(|(k, b)| {
                let keep = keys.contains(&k);
                if !keep {
                    self.widget.remove(&b.widget);
                }
                keep
            });
        }
        let mut previous: Option<gtk::Widget> = None;
        let mut ordered = Vec::new();
        for g in items {
            let existing = self.buttons.borrow().iter().find(|(k, _)| *k == g.key).map(|(_, b)| b.clone());
            let b = match existing {
                Some(b) => {
                    *b.group.borrow_mut() = g.clone();
                    if b.widget.prev_sibling() != previous {
                        self.widget.reorder_child_after(&b.widget, previous.as_ref());
                    }
                    b.update();
                    b
                }
                None => {
                    let b = TaskButton::new(self, g.clone());
                    self.widget.insert_child_after(&b.widget, previous.as_ref());
                    b
                }
            };
            previous = Some(b.widget.clone().upcast());
            ordered.push((g.key, b));
        }
        *self.buttons.borrow_mut() = ordered;
        self.check_preview();
    }

    fn check_preview(&self) {
        let Some(p) = PreviewManager::instance() else { return };
        let Some(current) = p.current_button() else { return };
        let ours = current.tasklist.upgrade().is_some_and(|l| std::ptr::eq(&*l, self));
        if ours && !self.buttons.borrow().iter().any(|(_, b)| Rc::ptr_eq(b, &current)) {
            p.cancel(None);
        } else {
            p.reconcile();
        }
    }

    // ---- pins ----------------------------------------------------------

    pub fn is_pinned(&self, id: &str) -> bool {
        self.pinned().iter().any(|p| p == id)
    }

    pub fn pin(&self, id: &str, on: bool) {
        let mut pinned: Vec<String> = self.pinned().into_iter().filter(|p| p != id).collect();
        if on {
            pinned.push(id.to_owned());
        }
        Config::get().set("pinned", pinned);
    }

    pub fn move_pinned(&self, id: &str, before: &str) {
        let mut pinned = self.pinned();
        if !pinned.iter().any(|p| p == id) || !pinned.iter().any(|p| p == before) || id == before {
            return;
        }
        pinned.retain(|p| p != id);
        let index = pinned.iter().position(|p| p == before).unwrap();
        pinned.insert(index, id.to_owned());
        Config::get().set("pinned", pinned);
    }

    // ---- context menu ------------------------------------------------------

    fn popover_for(&self, button: &TaskButton, child: &gtk::Box) -> gtk::Popover {
        let previews = PreviewManager::get();
        previews.cancel(None);
        if let Some(old) = self.popover.borrow_mut().take() {
            old.popdown();
            old.unparent();
        }
        let pop = gtk::Popover::builder().has_arrow(false).position(gtk::PositionType::Top).build();
        pop.add_css_class("intide-menu");
        pop.set_offset(0, -6);
        pop.set_child(Some(child));
        pop.set_parent(&button.widget);
        previews.popovers.set(previews.popovers.get() + 1);
        let weak = self.weak.borrow().clone();
        pop.connect_closed(move |pop| {
            let pop = pop.clone();
            let weak = weak.clone();
            glib::idle_add_local_once(move || {
                let previews = PreviewManager::get();
                previews.popovers.set(previews.popovers.get().saturating_sub(1));
                if let Some(l) = weak.upgrade() {
                    let current = l.popover.borrow().as_ref() == Some(&pop);
                    if current {
                        l.popover.borrow_mut().take();
                    }
                }
                if pop.parent().is_some() {
                    pop.unparent();
                }
            });
        });
        *self.popover.borrow_mut() = Some(pop.clone());
        pop.popup();
        pop
    }

    /// Jump list, laid out like GNOME's app menu: text only, in sections —
    /// app name; new window and the app's own actions; pin; close.
    pub fn show_context_menu(self: &Rc<Self>, button: &Rc<TaskButton>) {
        let g = button.group.borrow().clone();
        let menu = gtk::Box::new(gtk::Orientation::Vertical, 0);
        menu.add_css_class("context-menu");
        let pop_cell: Rc<RefCell<Option<gtk::Popover>>> = Rc::new(RefCell::new(None));
        let item = |text: &str, cb: Box<dyn Fn()>| {
            let b = gtk::Button::new();
            b.add_css_class("flat");
            b.add_css_class("menu-item");
            b.set_child(Some(&gtk::Label::builder().label(text).xalign(0.0).hexpand(true).build()));
            let pop_cell = pop_cell.clone();
            b.connect_clicked(move |_| {
                if let Some(p) = pop_cell.borrow().as_ref() {
                    p.popdown();
                }
                cb();
            });
            menu.append(&b);
        };
        let separator = || menu.append(&gtk::Separator::new(gtk::Orientation::Horizontal));
        if let Some(app) = g.app.clone() {
            let title = gtk::Label::builder().label(app.display_name().as_str()).xalign(0.0)
                .ellipsize(gtk::pango::EllipsizeMode::End).max_width_chars(32).build();
            title.add_css_class("menu-title");
            menu.append(&title);
            let actions: Vec<String> = app.list_actions().iter().take(8).map(|a| a.to_string()).collect();
            // Most apps that open windows list it as an action; don't show it twice.
            let has_new_window = actions.iter().any(|a| {
                let name = app.action_name(a).to_lowercase();
                let id = a.to_lowercase().replace(['-', '_'], "");
                id == "newwindow" || name == "new window" || name == "open a new window"
            });
            if !has_new_window {
                let a = app.clone();
                item(if g.windows.is_empty() { "Open" } else { "New window" }, Box::new(move || {
                    apps::launch(&a, &[], None);
                }));
            }
            for action in actions {
                let a = app.clone();
                item(&app.action_name(&action), Box::new(move || {
                    apps::launch(&a, &[], Some(&action));
                }));
            }
            separator();
            let id = app.id().map(|s| s.to_string()).unwrap_or_default();
            let pinned = self.is_pinned(&id);
            let weak = Rc::downgrade(self);
            item(if pinned { "Unpin from taskbar" } else { "Pin to taskbar" }, Box::new(move || {
                if let Some(l) = weak.upgrade() {
                    l.pin(&id, !pinned);
                }
            }));
        }
        if !g.windows.is_empty() {
            if g.app.is_some() {
                separator();
            }
            let windows = g.windows.clone();
            let label = if windows.len() == 1 { "Close window".to_owned() } else { format!("Close {} windows", windows.len()) };
            item(&label, Box::new(move || {
                let tracker = WindowTracker::get();
                for w in &windows {
                    tracker.close(w);
                }
            }));
        }
        let pop = self.popover_for(button, &menu);
        *pop_cell.borrow_mut() = Some(pop);
    }
}
