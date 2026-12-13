//! Start menu: search, all apps (A–Z with letter jump), pinned grid, user and
//! power menus and folder shortcuts. Windows 10 layout, Windows 11 looks.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gio_unix::prelude::*;
use gtk::prelude::*;
use gtk::{gdk, gio, glib, graphene, pango};
use gtk4_layer_shell::KeyboardMode;
use wfde_common::apps::{self, Apps};
use wfde_common::config::Config;
use wfde_common::paths;
use wfde_common::settings_pages::search_pages;
use wfde_services::power;

use crate::surface::{Flyout, Side, TASKBAR_HEIGHT, clear};

const MAX_DESKTOP_ACTIONS: usize = 6;

/// (key, title, icon, special directory)
const FOLDERS: &[(&str, &str, &str, Option<glib::UserDirectory>)] = &[
    ("documents", "Documents", "folder-documents-symbolic", Some(glib::UserDirectory::Documents)),
    ("downloads", "Downloads", "folder-download-symbolic", Some(glib::UserDirectory::Downloads)),
    ("pictures", "Pictures", "folder-pictures-symbolic", Some(glib::UserDirectory::Pictures)),
    ("music", "Music", "folder-music-symbolic", Some(glib::UserDirectory::Music)),
    ("videos", "Videos", "folder-videos-symbolic", Some(glib::UserDirectory::Videos)),
    ("home", "Home", "user-home-symbolic", None),
];

fn letter(name: &str) -> char {
    match name.chars().next() {
        Some(c) if c.is_alphabetic() => c.to_uppercase().next().unwrap_or('#'),
        _ => '#',
    }
}

fn user_avatar() -> Option<gdk::Texture> {
    let user = glib::user_name().to_string_lossy().into_owned();
    for p in [format!("/var/lib/AccountsService/icons/{user}"), paths::home().join(".face").to_string_lossy().into_owned()] {
        if std::path::Path::new(&p).is_file() {
            if let Ok(t) = gdk::Texture::from_filename(&p) {
                return Some(t);
            }
        }
    }
    None
}

type Item = (&'static str, String, Rc<dyn Fn()>);

/// Taskbar pin hooks: (is pinned, set pinned).
pub type TaskbarPin = (Rc<dyn Fn(&str) -> bool>, Rc<dyn Fn(&str, bool)>);

struct ResultRow {
    row: gtk::ListBoxRow,
    title: String,
    icon: gio::Icon,
    kind: String,
    activate: Rc<dyn Fn()>,
    app: Option<gio_unix::DesktopAppInfo>,
}

pub struct StartMenu {
    pub flyout: Rc<Flyout>,
    search: gtk::SearchEntry,
    stack: gtk::Stack,
    app_list: gtk::Box,
    app_scroll: gtk::ScrolledWindow,
    letter_grid: gtk::FlowBox,
    letter_box: gtk::Box,
    headers: RefCell<HashMap<char, gtk::Button>>,
    pinned: gtk::FlowBox,
    results: gtk::ListBox,
    results_heading: gtk::Label,
    rows: RefCell<Vec<ResultRow>>,
    preview: gtk::Box,
    popover: RefCell<Option<gtk::Popover>>,
    hover: RefCell<Option<(glib::SourceId, gtk::ListBoxRow)>>,
    taskbar_pin: TaskbarPin,
    weak: RefCell<Weak<StartMenu>>,
}

impl StartMenu {
    pub fn new(taskbar_pin: TaskbarPin) -> Rc<StartMenu> {
        let flyout = Flyout::new("wfde-start-menu", Side::Left, KeyboardMode::Exclusive, Some("start-menu"));
        let search = gtk::SearchEntry::builder().placeholder_text("Search apps, settings and commands").hexpand(true).build();
        search.add_css_class("start-search");
        search.set_key_capture_widget(Some(&flyout.window));
        let top = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        top.add_css_class("start-top");
        top.append(&search);
        flyout.set_body(&top);
        let stack = gtk::Stack::builder().transition_type(gtk::StackTransitionType::Crossfade).transition_duration(120).vexpand(true).build();

        // home: all apps + pinned
        let home = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        home.add_css_class("start-home");
        let left = gtk::Box::new(gtk::Orientation::Vertical, 0);
        left.add_css_class("start-apps");
        let heading = gtk::Label::builder().label("All apps").xalign(0.0).build();
        heading.add_css_class("start-heading");
        left.append(&heading);
        let overlay = gtk::Overlay::builder().vexpand(true).build();
        let app_list = gtk::Box::new(gtk::Orientation::Vertical, 0);
        let app_scroll = gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).vexpand(true).child(&app_list).build();
        overlay.set_child(Some(&app_scroll));
        let letter_grid = gtk::FlowBox::builder().max_children_per_line(4).min_children_per_line(4).homogeneous(true)
            .selection_mode(gtk::SelectionMode::None).valign(gtk::Align::Center).halign(gtk::Align::Center).hexpand(true).build();
        letter_grid.add_css_class("letter-grid");
        let letter_box = gtk::Box::builder().hexpand(true).vexpand(true).visible(false).build();
        letter_box.add_css_class("letter-overlay");
        letter_box.append(&letter_grid);
        overlay.add_overlay(&letter_box);
        left.append(&overlay);
        home.append(&left);
        let right = gtk::Box::builder().orientation(gtk::Orientation::Vertical).hexpand(true).build();
        right.add_css_class("start-pinned");
        let heading = gtk::Label::builder().label("Pinned").xalign(0.0).build();
        heading.add_css_class("start-heading");
        right.append(&heading);
        let pinned = gtk::FlowBox::builder().max_children_per_line(4).min_children_per_line(4).homogeneous(true)
            .selection_mode(gtk::SelectionMode::None).valign(gtk::Align::Start).row_spacing(4).column_spacing(4).build();
        right.append(&gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).vexpand(true).child(&pinned).build());
        home.append(&right);
        stack.add_named(&home, Some("home"));

        // results
        let results_box = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        results_box.add_css_class("start-results");
        let rleft = gtk::Box::new(gtk::Orientation::Vertical, 0);
        let results_heading = gtk::Label::builder().label("Best match").xalign(0.0).build();
        results_heading.add_css_class("start-heading");
        rleft.append(&results_heading);
        let results = gtk::ListBox::builder().selection_mode(gtk::SelectionMode::Single).build();
        results.add_css_class("results-list");
        rleft.append(&gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).vexpand(true).child(&results).build());
        rleft.set_size_request(300, -1);
        results_box.append(&rleft);
        let preview = gtk::Box::builder().orientation(gtk::Orientation::Vertical).spacing(8).hexpand(true).build();
        preview.add_css_class("start-preview");
        results_box.append(&preview);
        stack.add_named(&results_box, Some("results"));
        flyout.set_body(&stack);

        let menu = Rc::new(StartMenu {
            flyout,
            search,
            stack,
            app_list,
            app_scroll,
            letter_grid,
            letter_box,
            headers: RefCell::new(HashMap::new()),
            pinned,
            results,
            results_heading,
            rows: RefCell::new(Vec::new()),
            preview,
            popover: RefCell::new(None),
            hover: RefCell::new(None),
            taskbar_pin,
            weak: RefCell::new(Weak::new()),
        });
        *menu.weak.borrow_mut() = Rc::downgrade(&menu);
        menu.flyout.set_body(&menu.build_footer());
        menu.connect_signals();
        menu.rebuild();
        menu
    }

    fn weak(&self) -> Weak<StartMenu> {
        self.weak.borrow().clone()
    }

    fn connect_signals(self: &Rc<Self>) {
        let w = self.weak();
        self.search.connect_search_changed(move |_| {
            if let Some(m) = w.upgrade() {
                m.on_search();
            }
        });
        let w = self.weak();
        self.search.connect_activate(move |_| {
            if let Some(m) = w.upgrade() {
                m.activate_selection();
            }
        });
        // The search entry eats Escape (as "stop-search"); Escape closes Start.
        let w = self.weak();
        self.search.connect_stop_search(move |_| {
            if let Some(m) = w.upgrade() {
                m.flyout.close();
            }
        });
        let key = gtk::EventControllerKey::new();
        let w = self.weak();
        key.connect_key_pressed(move |_, keyval, _, _| match w.upgrade() {
            Some(m) if m.on_search_key(keyval) => glib::Propagation::Stop,
            _ => glib::Propagation::Proceed,
        });
        self.search.add_controller(key);
        let w = self.weak();
        self.results.connect_row_activated(move |_, row| {
            if let Some(m) = w.upgrade() {
                let cb = m.rows.borrow().iter().find(|r| &r.row == row).map(|r| r.activate.clone());
                if let Some(cb) = cb {
                    cb();
                }
            }
        });
        let w = self.weak();
        self.results.connect_row_selected(move |_, row| {
            if let Some(m) = w.upgrade() {
                m.show_preview(row);
            }
        });
        let w = self.weak();
        Apps::get().changed.connect(move |_| {
            if let Some(m) = w.upgrade() {
                m.rebuild();
            }
        });
        let w = self.weak();
        Config::get().connect_changed(move |k| {
            if k.starts_with("start") {
                if let Some(m) = w.upgrade() {
                    m.rebuild_pinned();
                }
            }
        });
        let w = self.weak();
        *self.flyout.on_open.borrow_mut() = Some(Box::new(move || {
            if let Some(m) = w.upgrade() {
                m.on_open();
            }
        }));
    }

    fn menu_popover(&self, items: Vec<Item>, close_start: bool) -> gtk::Popover {
        let pop = gtk::Popover::builder().has_arrow(false).position(gtk::PositionType::Top).build();
        pop.add_css_class("wfde-menu");
        let list = gtk::Box::new(gtk::Orientation::Vertical, 2);
        for (icon, text, cb) in items {
            let b = gtk::Button::new();
            b.add_css_class("flat");
            b.add_css_class("menu-item");
            let row = gtk::Box::new(gtk::Orientation::Horizontal, 12);
            row.append(&gtk::Image::from_icon_name(icon));
            row.append(&gtk::Label::builder().label(&text).xalign(0.0).hexpand(true).build());
            b.set_child(Some(&row));
            let (pop, w) = (pop.downgrade(), self.weak());
            b.connect_clicked(move |_| {
                if let Some(p) = pop.upgrade() {
                    p.popdown();
                }
                if close_start {
                    if let Some(m) = w.upgrade() {
                        m.flyout.close();
                    }
                }
                cb();
            });
            list.append(&b);
        }
        pop.set_child(Some(&list));
        pop
    }

    fn build_footer(&self) -> gtk::Box {
        let foot = gtk::Box::new(gtk::Orientation::Horizontal, 4);
        foot.add_css_class("start-footer");
        let user = gtk::MenuButton::new();
        user.add_css_class("flat");
        user.add_css_class("user-button");
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 10);
        let avatar = gtk::Image::builder().pixel_size(32).build();
        match user_avatar() {
            Some(t) => avatar.set_paintable(Some(&t)),
            None => avatar.set_icon_name(Some("avatar-default-symbolic")),
        }
        avatar.add_css_class("avatar");
        row.append(&avatar);
        let real = glib::real_name().to_string_lossy().into_owned();
        let name = if real.is_empty() || real == "Unknown" { glib::user_name().to_string_lossy().into_owned() } else { real };
        row.append(&gtk::Label::new(Some(&name)));
        user.set_child(Some(&row));
        user.set_popover(Some(&self.menu_popover(vec![
            ("system-lock-screen-symbolic", "Lock".into(), Rc::new(power::lock)),
            ("avatar-default-symbolic", "Change account settings".into(), Rc::new(|| {
                apps::spawn(&["wfde-settings", "accounts"], None);
            })),
        ], true)));
        foot.append(&user);
        foot.append(&gtk::Box::builder().hexpand(true).build());
        for key in Config::get().strings("start.folders") {
            let Some((_, title, icon, dir)) = FOLDERS.iter().find(|(k, ..)| *k == key) else { continue };
            let b = gtk::Button::builder().icon_name(*icon).tooltip_text(*title).build();
            b.add_css_class("flat");
            b.add_css_class("footer-button");
            let path = dir.and_then(glib::user_special_dir).unwrap_or_else(paths::home);
            let w = self.weak();
            b.connect_clicked(move |_| {
                if let Some(m) = w.upgrade() {
                    m.flyout.close();
                }
                apps::open_uri(&gio::File::for_path(&path).uri());
            });
            foot.append(&b);
        }
        let settings = gtk::Button::builder().icon_name("emblem-system-symbolic").tooltip_text("Settings").build();
        settings.add_css_class("flat");
        settings.add_css_class("footer-button");
        let w = self.weak();
        settings.connect_clicked(move |_| {
            if let Some(m) = w.upgrade() {
                m.flyout.close();
            }
            apps::spawn(&["wfde-settings"], None);
        });
        foot.append(&settings);
        let pw = gtk::MenuButton::builder().icon_name("system-shutdown-symbolic").tooltip_text("Power").build();
        pw.add_css_class("flat");
        pw.add_css_class("footer-button");
        let mut items: Vec<Item> = vec![
            ("system-lock-screen-symbolic", "Lock".into(), Rc::new(power::lock)),
            ("system-log-out-symbolic", "Log out".into(), Rc::new(|| {
                if let Err(e) = power::logout() {
                    eprintln!("wfde: logout: {e}");
                }
            })),
        ];
        if power::can("Suspend") {
            items.push(("weather-clear-night-symbolic", "Sleep".into(), Rc::new(power::suspend)));
        }
        if power::can("Hibernate") {
            items.push(("document-save-symbolic", "Hibernate".into(), Rc::new(power::hibernate)));
        }
        items.push(("system-shutdown-symbolic", "Shut down".into(), Rc::new(power::power_off)));
        items.push(("system-reboot-symbolic", "Restart".into(), Rc::new(power::reboot)));
        pw.set_popover(Some(&self.menu_popover(items, true)));
        foot.append(&pw);
        foot
    }

    fn app_row(&self, app: &gio_unix::DesktopAppInfo) -> gtk::Button {
        let b = gtk::Button::new();
        b.add_css_class("flat");
        b.add_css_class("app-row");
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        let icon = gtk::Image::from_gicon(&apps::icon_for(Some(app), None));
        icon.set_pixel_size(24);
        row.append(&icon);
        let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).valign(gtk::Align::Center).build();
        text.append(&gtk::Label::builder().label(app.display_name()).xalign(0.0).ellipsize(pango::EllipsizeMode::End).build());
        row.append(&text);
        b.set_child(Some(&row));
        let (w, a) = (self.weak(), app.clone());
        b.connect_clicked(move |_| {
            if let Some(m) = w.upgrade() {
                m.launch(&a, None);
            }
        });
        self.attach_context(b.upcast_ref(), app);
        b
    }

    fn pinned_tile(&self, app: &gio_unix::DesktopAppInfo) -> gtk::Button {
        let b = gtk::Button::new();
        b.add_css_class("flat");
        b.add_css_class("pinned-tile");
        let col = gtk::Box::new(gtk::Orientation::Vertical, 6);
        let icon = gtk::Image::from_gicon(&apps::icon_for(Some(app), None));
        icon.set_pixel_size(32);
        col.append(&icon);
        col.append(&gtk::Label::builder().label(app.display_name()).ellipsize(pango::EllipsizeMode::End).max_width_chars(10).justify(gtk::Justification::Center).build());
        b.set_child(Some(&col));
        let description = app.description().map(|d| d.to_string()).filter(|d| !d.is_empty()).unwrap_or_else(|| app.display_name().to_string());
        b.set_tooltip_text(Some(&description));
        let (w, a) = (self.weak(), app.clone());
        b.connect_clicked(move |_| {
            if let Some(m) = w.upgrade() {
                m.launch(&a, None);
            }
        });
        self.attach_context(b.upcast_ref(), app);
        let id = app.id().map(|s| s.to_string()).unwrap_or_default();
        let drag = gtk::DragSource::builder().actions(gdk::DragAction::MOVE).build();
        let drag_id = id.clone();
        drag.connect_prepare(move |_, _, _| Some(gdk::ContentProvider::for_value(&drag_id.to_value())));
        b.add_controller(drag);
        let drop = gtk::DropTarget::new(glib::Type::STRING, gdk::DragAction::MOVE);
        let w = self.weak();
        drop.connect_drop(move |_, v, _, _| {
            if let (Some(m), Ok(moved)) = (w.upgrade(), v.get::<String>()) {
                m.move_pinned(&moved, &id);
            }
            true
        });
        b.add_controller(drop);
        b
    }

    fn rebuild(&self) {
        clear(&self.app_list);
        self.letter_grid.remove_all();
        let mut headers = HashMap::new();
        let mut current = None;
        for app in Apps::get().visible() {
            let l = letter(&app.display_name());
            if current != Some(l) {
                current = Some(l);
                let h = gtk::Button::builder().label(l.to_string()).halign(gtk::Align::Start).build();
                h.add_css_class("flat");
                h.add_css_class("letter-header");
                let w = self.weak();
                h.connect_clicked(move |_| {
                    if let Some(m) = w.upgrade() {
                        m.letter_box.set_visible(true);
                    }
                });
                self.app_list.append(&h);
                headers.insert(l, h);
            }
            self.app_list.append(&self.app_row(&app));
        }
        for l in "#ABCDEFGHIJKLMNOPQRSTUVWXYZ".chars() {
            let b = gtk::Button::with_label(&l.to_string());
            b.add_css_class("flat");
            b.add_css_class("letter");
            b.set_sensitive(headers.contains_key(&l));
            let w = self.weak();
            b.connect_clicked(move |_| {
                if let Some(m) = w.upgrade() {
                    m.jump(l);
                }
            });
            self.letter_grid.append(&b);
        }
        *self.headers.borrow_mut() = headers;
        self.rebuild_pinned();
    }

    fn rebuild_pinned(&self) {
        self.pinned.remove_all();
        let apps = Apps::get();
        for id in Config::get().strings("start.pinned") {
            if let Some(a) = apps.lookup(&id) {
                self.pinned.append(&self.pinned_tile(&a));
            }
        }
    }

    fn jump(&self, l: char) {
        self.letter_box.set_visible(false);
        let Some(h) = self.headers.borrow().get(&l).cloned() else { return };
        if let Some(p) = h.compute_point(&self.app_list, &graphene::Point::new(0.0, 0.0)) {
            self.app_scroll.vadjustment().set_value(p.y() as f64);
        }
    }

    // ---- pins ----------------------------------------------------------

    fn is_start_pinned(&self, id: &str) -> bool {
        Config::get().strings("start.pinned").iter().any(|p| p == id)
    }

    fn pin_start(&self, id: &str, on: bool) {
        let mut pinned: Vec<String> = Config::get().strings("start.pinned").into_iter().filter(|p| p != id).collect();
        if on {
            pinned.push(id.to_owned());
        }
        Config::get().set("start.pinned", pinned);
    }

    fn move_pinned(&self, id: &str, before: &str) {
        let mut pinned = Config::get().strings("start.pinned");
        if pinned.iter().any(|p| p == id) && pinned.iter().any(|p| p == before) && id != before {
            pinned.retain(|p| p != id);
            let i = pinned.iter().position(|p| p == before).unwrap();
            pinned.insert(i, id.to_owned());
            Config::get().set("start.pinned", pinned);
        }
    }

    fn pin_items(&self, app: &gio_unix::DesktopAppInfo, after: Option<Rc<dyn Fn()>>) -> Vec<Item> {
        let id = app.id().map(|s| s.to_string()).unwrap_or_default();
        let sp = self.is_start_pinned(&id);
        let tp = (self.taskbar_pin.0)(&id);
        let (w, i, a1) = (self.weak(), id.clone(), after.clone());
        let set_tb = self.taskbar_pin.1.clone();
        vec![
            ("view-pin-symbolic", if sp { "Unpin from Start" } else { "Pin to Start" }.into(), Rc::new(move || {
                if let Some(m) = w.upgrade() {
                    m.pin_start(&i, !sp);
                }
                if let Some(a) = &a1 {
                    a();
                }
            })),
            ("view-pin-symbolic", if tp { "Unpin from taskbar" } else { "Pin to taskbar" }.into(), Rc::new(move || {
                set_tb(&id, !tp);
                if let Some(a) = &after {
                    a();
                }
            })),
        ]
    }

    fn attach_context(&self, widget: &gtk::Widget, app: &gio_unix::DesktopAppInfo) {
        let g = gtk::GestureClick::builder().button(3).build();
        let (w, a, wd) = (self.weak(), app.clone(), widget.downgrade());
        g.connect_pressed(move |_, _, _, _| {
            if let (Some(m), Some(widget)) = (w.upgrade(), wd.upgrade()) {
                m.context(&widget, &a);
            }
        });
        widget.add_controller(g);
    }

    fn context(&self, widget: &gtk::Widget, app: &gio_unix::DesktopAppInfo) {
        let mut items: Vec<Item> = Vec::new();
        for action in app.list_actions().iter().take(MAX_DESKTOP_ACTIONS) {
            let (w, a, act) = (self.weak(), app.clone(), action.to_string());
            items.push(("", app.action_name(action).to_string(), Rc::new(move || {
                if let Some(m) = w.upgrade() {
                    m.launch(&a, Some(&act));
                }
            })));
        }
        items.extend(self.pin_items(app, None));
        if let Some(old) = self.popover.borrow_mut().take() {
            old.unparent();
        }
        let pop = self.menu_popover(items, false);
        pop.set_position(gtk::PositionType::Bottom);
        pop.set_parent(widget);
        pop.connect_closed(|p| {
            let p = p.clone();
            glib::idle_add_local_once(move || {
                if p.parent().is_some() {
                    p.unparent();
                }
            });
        });
        *self.popover.borrow_mut() = Some(pop.clone());
        pop.popup();
    }

    // ---- search ----------------------------------------------------------

    fn on_search(&self) {
        let text = self.search.text().trim().to_owned();
        if text.is_empty() {
            self.stack.set_visible_child_name("home");
            return;
        }
        self.stack.set_visible_child_name("results");
        clear(&self.results);
        self.rows.borrow_mut().clear();
        let hits = Apps::get().search(&text, 24);
        for a in &hits {
            let (w, app) = (self.weak(), a.clone());
            let kind = a.generic_name().map(|g| g.to_string()).filter(|g| !g.is_empty()).unwrap_or_else(|| "App".into());
            self.add_result(&a.display_name(), apps::icon_for(Some(a), None), &kind, Rc::new(move || {
                if let Some(m) = w.upgrade() {
                    m.launch(&app, None);
                }
            }), Some(a.clone()));
        }
        for (page, title, icon) in search_pages(&text, 4) {
            let w = self.weak();
            self.add_result(title, gio::ThemedIcon::new(icon).upcast(), "Settings", Rc::new(move || {
                if let Some(m) = w.upgrade() {
                    m.flyout.close();
                }
                apps::spawn(&["wfde-settings", page], None);
            }), None);
        }
        let (w, t) = (self.weak(), text.clone());
        self.add_result(&format!("Run “{text}”"), gio::ThemedIcon::new("utilities-terminal-symbolic").upcast(), "Command", Rc::new(move || {
            if let Some(m) = w.upgrade() {
                m.flyout.close();
            }
            apps::spawn(&["/bin/sh", "-c", &t], t.split_whitespace().next());
        }), None);
        if let Some(first) = self.results.row_at_index(0) {
            self.results.select_row(Some(&first));
        }
        self.results_heading.set_text(if hits.is_empty() { "Results" } else { "Best match" });
    }

    fn add_result(&self, title: &str, icon: gio::Icon, kind: &str, activate: Rc<dyn Fn()>, app: Option<gio_unix::DesktopAppInfo>) {
        let row = gtk::ListBoxRow::new();
        row.add_css_class("result-row");
        let content = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        let image = gtk::Image::from_gicon(&icon);
        image.set_pixel_size(24);
        content.append(&image);
        let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).valign(gtk::Align::Center).build();
        text.append(&gtk::Label::builder().label(title).xalign(0.0).ellipsize(pango::EllipsizeMode::End).build());
        let k = gtk::Label::builder().label(kind).xalign(0.0).build();
        k.add_css_class("caption");
        k.add_css_class("dim-label");
        text.append(&k);
        content.append(&text);
        row.set_child(Some(&content));
        // Hovering selects the row (shows it in the preview) after a short
        // pause, so passing over rows on the way to the preview doesn't change it.
        let hover = gtk::EventControllerMotion::new();
        let (w, r) = (self.weak(), row.downgrade());
        hover.connect_enter(move |_, _, _| {
            let (Some(m), Some(row)) = (w.upgrade(), r.upgrade()) else { return };
            m.hover_cancel(None);
            let w2 = m.weak();
            let target = row.clone();
            let id = glib::timeout_add_local_once(Duration::from_millis(120), move || {
                if let Some(m) = w2.upgrade() {
                    m.hover.borrow_mut().take();
                    if target.parent().as_ref() == Some(m.results.upcast_ref()) {
                        m.results.select_row(Some(&target));
                    }
                }
            });
            *m.hover.borrow_mut() = Some((id, row));
        });
        let (w, r) = (self.weak(), row.downgrade());
        hover.connect_leave(move |_| {
            if let (Some(m), Some(row)) = (w.upgrade(), r.upgrade()) {
                m.hover_cancel(Some(&row));
            }
        });
        row.add_controller(hover);
        if let Some(a) = &app {
            self.attach_context(row.upcast_ref(), a);
        }
        self.results.append(&row);
        self.rows.borrow_mut().push(ResultRow { row, title: title.to_owned(), icon, kind: kind.to_owned(), activate, app });
    }

    fn hover_cancel(&self, row: Option<&gtk::ListBoxRow>) {
        let matches = self.hover.borrow().as_ref().is_some_and(|(_, r)| row.is_none_or(|x| x == r));
        if matches {
            if let Some((id, _)) = self.hover.borrow_mut().take() {
                id.remove();
            }
        }
    }

    fn show_preview(&self, row: Option<&gtk::ListBoxRow>) {
        clear(&self.preview);
        let Some(row) = row else { return };
        let rows = self.rows.borrow();
        let Some(r) = rows.iter().find(|r| &r.row == row) else { return };
        let image = gtk::Image::from_gicon(&r.icon);
        image.set_pixel_size(64);
        image.set_margin_top(24);
        self.preview.append(&image);
        let t = gtk::Label::builder().label(&r.title).wrap(true).justify(gtk::Justification::Center).build();
        t.add_css_class("title-3");
        self.preview.append(&t);
        let k = gtk::Label::new(Some(&r.kind));
        k.add_css_class("dim-label");
        self.preview.append(&k);
        let sep = gtk::Separator::new(gtk::Orientation::Horizontal);
        sep.set_margin_top(8);
        sep.set_margin_bottom(4);
        self.preview.append(&sep);
        let actions = gtk::Box::new(gtk::Orientation::Vertical, 2);
        let add = |icon: &str, label: &str, cb: Rc<dyn Fn()>| {
            let b = gtk::Button::new();
            b.add_css_class("flat");
            b.add_css_class("menu-item");
            let row = gtk::Box::new(gtk::Orientation::Horizontal, 12);
            row.append(&gtk::Image::from_icon_name(icon));
            row.append(&gtk::Label::builder().label(label).xalign(0.0).build());
            b.set_child(Some(&row));
            b.connect_clicked(move |_| cb());
            actions.append(&b);
        };
        add("document-open-symbolic", "Open", r.activate.clone());
        if let Some(a) = r.app.clone() {
            for action in a.list_actions().iter().take(MAX_DESKTOP_ACTIONS) {
                let (w, app, act) = (self.weak(), a.clone(), action.to_string());
                add("go-next-symbolic", &a.action_name(action), Rc::new(move || {
                    if let Some(m) = w.upgrade() {
                        m.launch(&app, Some(&act));
                    }
                }));
            }
            let (w, row) = (self.weak(), row.clone());
            let refresh: Rc<dyn Fn()> = Rc::new(move || {
                if let Some(m) = w.upgrade() {
                    let row = row.clone();
                    glib::idle_add_local_once(move || m.show_preview(Some(&row)));
                }
            });
            for (icon, label, cb) in self.pin_items(&a, Some(refresh)) {
                add(icon, &label, cb);
            }
        }
        self.preview.append(&actions);
    }

    fn on_search_key(&self, keyval: gdk::Key) -> bool {
        if self.stack.visible_child_name().as_deref() != Some("results") {
            return false;
        }
        if keyval != gdk::Key::Down && keyval != gdk::Key::Up {
            return false;
        }
        let index = self.results.selected_row().map(|r| r.index()).unwrap_or(-1);
        if let Some(next) = self.results.row_at_index(index + if keyval == gdk::Key::Down { 1 } else { -1 }) {
            self.results.select_row(Some(&next));
            next.grab_focus();
            self.search.grab_focus();
            self.search.set_position(-1);
        }
        true
    }

    fn activate_selection(&self) {
        if self.stack.visible_child_name().as_deref() != Some("results") {
            return;
        }
        let row = self.results.selected_row().or_else(|| self.results.row_at_index(0));
        let cb = row.and_then(|row| self.rows.borrow().iter().find(|r| r.row == row).map(|r| r.activate.clone()));
        if let Some(cb) = cb {
            cb();
        }
    }

    // ---- open/close ------------------------------------------------------

    fn launch(&self, app: &gio_unix::DesktopAppInfo, action: Option<&str>) {
        self.flyout.close();
        apps::launch(app, &[], action);
    }

    pub fn open_search(self: &Rc<Self>, monitor: &gdk::Monitor, side: Side) {
        if !self.flyout.is_open() {
            self.flyout.popup(monitor, Some(side), None);
        }
        self.search.grab_focus();
    }

    fn on_open(&self) {
        // Windows 11 size, but never taller than the space above the taskbar.
        if let Some(monitor) = self.flyout.monitor() {
            let g = monitor.geometry();
            self.flyout.content.set_size_request(680.min(g.width() - 24), 720.min(g.height() - TASKBAR_HEIGHT - 24));
        }
        self.flyout.content.set_vexpand(false);
        self.search.set_text("");
        self.stack.set_visible_child_name("home");
        self.letter_box.set_visible(false);
        self.app_scroll.vadjustment().set_value(0.0);
        let search = self.search.clone();
        glib::idle_add_local_once(move || {
            search.grab_focus();
        });
    }
}
