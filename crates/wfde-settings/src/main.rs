//! wfde Settings: a Windows 10/11 style settings app built with libadwaita.
//!
//! A full-width Home page with search and category tiles; inside a category,
//! the sidebar lists that category's pages under a Home button, and the
//! content shows the selected page.

mod pages;
mod widgets;

use std::cell::{Cell, RefCell};
use std::rc::{Rc, Weak};

use adw::prelude::*;
use gtk::{gdk, gio, glib};
use wfde_common::paths;
use wfde_common::settings_pages::{PAGES, search_pages};

/// (category id, title, icon, pages)
const CATEGORIES: &[(&str, &str, &str, &[&str])] = &[
    ("system", "System", "computer-symbolic", &["display", "sound", "notifications", "power", "multitasking", "about"]),
    ("devices", "Bluetooth & devices", "bluetooth-symbolic", &["bluetooth", "mouse", "touchpad", "keyboard"]),
    ("net", "Network & internet", "network-wireless-symbolic", &["wifi", "network"]),
    ("personalization", "Personalization", "applications-graphics-symbolic", &["background", "colors", "themes", "taskbar", "start"]),
    ("apps", "Apps", "view-app-grid-symbolic", &["default-apps", "startup"]),
    ("accounts-cat", "Accounts", "avatar-default-symbolic", &["accounts"]),
    ("time", "Time & language", "preferences-system-time-symbolic", &["datetime", "region"]),
    ("access", "Accessibility", "preferences-desktop-accessibility-symbolic", &["accessibility"]),
];

const CATEGORY_SUBTITLES: &[(&str, &str)] = &[
    ("system", "Display, sound, notifications, power"),
    ("devices", "Bluetooth, mouse, touchpad, keyboard"),
    ("net", "Wi-Fi, Ethernet, airplane mode, VPN"),
    ("personalization", "Background, colors, themes, taskbar, Start"),
    ("apps", "Default apps, startup"),
    ("accounts-cat", "Your info, profile picture"),
    ("time", "Date and time, language, region"),
    ("access", "Text size, cursor, animations"),
];

/// Pages reached from another page rather than from a category.
const PARENT_PAGES: &[(&str, &str)] = &[("outline-apps", "themes"), ("shortcuts", "keyboard")];

const SUBTITLES: &[(&str, &str)] = &[
    ("display", "Monitors, resolution, scale, night light"),
    ("sound", "Volume levels, output, input, sound devices"),
    ("notifications", "Alerts from apps and system, do not disturb"),
    ("power", "Sleep, screen timeout, battery usage, power mode"),
    ("multitasking", "Alt+Tab, Task view, overview gestures"),
    ("about", "Device specifications"),
    ("bluetooth", "Devices, pairing"),
    ("mouse", "Buttons, pointer speed, scrolling"),
    ("touchpad", "Taps, gestures, scrolling"),
    ("keyboard", "Layouts, key repeat, shortcuts"),
    ("wifi", "Connect, manage known networks"),
    ("network", "Status, Ethernet, airplane mode, VPN"),
    ("background", "Picture, solid color"),
    ("colors", "Light or dark mode, accent color, transparency"),
    ("themes", "App theme, window frames, icons, cursor, fonts"),
    ("taskbar", "Taskbar behaviors, system tray"),
    ("start", "Pinned apps, folders"),
    ("default-apps", "Defaults for file and link types"),
    ("startup", "Apps that start when you sign in"),
    ("accounts", "Your info, profile picture"),
    ("datetime", "Time zone, automatic clock settings"),
    ("region", "Language, regional format"),
    ("accessibility", "Text size, cursor, animations"),
];

fn lookup<'a>(table: &'a [(&'a str, &'a str)], key: &str) -> &'a str {
    table.iter().find(|(k, _)| *k == key).map(|(_, v)| *v).unwrap_or("")
}

fn page_info(pid: &str) -> Option<(&'static str, &'static str)> {
    PAGES.iter().find(|(id, ..)| *id == pid).map(|(_, t, i, _)| (*t, *i))
}

fn update_caption_controls(widget: &gtk::Widget) {
    let Some(window) = widget.root().and_downcast::<gtk::Window>() else { return };
    let integrated = window.has_css_class("wfde-integrated");
    fn visit(child: &gtk::Widget, window: &gtk::Window, integrated: bool) {
        if let Some(controls) = child.downcast_ref::<gtk::WindowControls>() {
            // Captions fill the headerbar's height, like Windows 11's tall title bars.
            controls.set_valign(gtk::Align::Fill);
            let mut button = controls.first_child();
            while let Some(b) = button {
                let image = b.downcast_ref::<gtk::Button>().and_then(|b| b.child()).and_downcast::<gtk::Image>();
                let kind = ["minimize", "maximize", "close"].into_iter().find(|k| b.has_css_class(k));
                if let (Some(image), Some(mut kind)) = (image, kind) {
                    if kind == "maximize" && window.is_maximized() {
                        kind = "restore";
                    }
                    // GTK4 GtkImage ignores CSS -gtk-icon-source; FileIcon keeps symbolic recoloring.
                    if integrated {
                        let icon = gio::FileIcon::new(&gio::File::for_path(paths::data_path(&format!("caption-icons/{kind}-symbolic.svg"))));
                        if !image.gicon().is_some_and(|c| c.equal(&icon)) {
                            image.set_from_gicon(&icon);
                        }
                    } else {
                        image.set_icon_name(Some(&format!("window-{kind}-symbolic")));
                    }
                }
                button = b.next_sibling();
            }
        }
        let mut d = child.first_child();
        while let Some(c) = d {
            visit(&c, window, integrated);
            d = c.next_sibling();
        }
    }
    visit(widget, &window, integrated);
}

fn headerbar(bar: adw::HeaderBar) -> adw::HeaderBar {
    bar.connect_map(|b| update_caption_controls(b.upcast_ref()));
    bar
}

/// Flat header over the page; a border under it only while the page is scrolled.
fn scroll_border(tv: &adw::ToolbarView) {
    fn find(w: &gtk::Widget) -> Option<gtk::ScrolledWindow> {
        if let Some(s) = w.downcast_ref::<gtk::ScrolledWindow>() {
            return Some(s.clone());
        }
        let mut c = w.first_child();
        while let Some(child) = c {
            if let Some(s) = find(&child) {
                return Some(s);
            }
            c = child.next_sibling();
        }
        None
    }
    let watched: Rc<RefCell<Option<gtk::ScrolledWindow>>> = Rc::new(RefCell::new(None));
    tv.connect_map(move |tv| {
        let Some(sc) = tv.content().and_then(|c| find(&c)) else { return };
        if watched.borrow().as_ref() == Some(&sc) {
            return;
        }
        *watched.borrow_mut() = Some(sc.clone());
        let adj = sc.vadjustment();
        let tvw = tv.downgrade();
        let update = move |adj: &gtk::Adjustment| {
            if let Some(tv) = tvw.upgrade() {
                tv.set_top_bar_style(if adj.value() > 0.0 { adw::ToolbarStyle::RaisedBorder } else { adw::ToolbarStyle::Flat });
            }
        };
        update(&adj);
        adj.connect_value_changed(update);
    });
}

fn follow_appearance(window: &adw::ApplicationWindow) {
    let style = adw::StyleManager::default();
    let update = {
        let w = window.downgrade();
        move || {
            let Some(w) = w.upgrade() else { return };
            let style = adw::StyleManager::default();
            for (name, on) in [("wfde-integrated", !style.is_high_contrast()), ("wfde-dark", style.is_dark())] {
                if on {
                    w.add_css_class(name);
                } else {
                    w.remove_css_class(name);
                }
            }
        }
    };
    window.connect_css_classes_notify(|w| update_caption_controls(w.upcast_ref()));
    window.connect_maximized_notify(|w| update_caption_controls(w.upcast_ref()));
    update();
    let u = update.clone();
    let h1 = style.connect_dark_notify(move |_| u());
    let h2 = style.connect_high_contrast_notify(move |_| update());
    window.connect_destroy(move |_| {
        let style = adw::StyleManager::default();
        style.disconnect(h1);
        style.disconnect(h2);
    });
}

fn nav_row(pid: &str, title: &str, icon: &str) -> gtk::ListBoxRow {
    let row = gtk::ListBoxRow::new();
    row.set_widget_name(pid);
    let b = gtk::Box::builder().spacing(12).margin_top(6).margin_bottom(6).margin_start(6).build();
    b.append(&gtk::Image::from_icon_name(icon));
    b.append(&gtk::Label::builder().label(title).xalign(0.0).build());
    row.set_child(Some(&b));
    row
}

fn clear_list(list: &gtk::ListBox) {
    while let Some(r) = list.row_at_index(0) {
        list.remove(&r);
    }
}

pub struct SettingsWindow {
    pub window: adw::ApplicationWindow,
    stack: gtk::Stack,
    split: adw::NavigationSplitView,
    nav: adw::NavigationView,
    sidebar: gtk::ListBox,
    results: gtk::ListBox,
    search: gtk::SearchEntry,
    cat_title: gtk::Label,
    home_search: RefCell<Option<gtk::SearchEntry>>,
    category: RefCell<Option<String>>,
    filling: Cell<bool>,
    weak: RefCell<Weak<SettingsWindow>>,
}

thread_local! {
    static WINDOW: RefCell<Weak<SettingsWindow>> = const { RefCell::new(Weak::new()) };
}

/// Navigate the open Settings window (used by pages linking to other pages).
pub fn open_page(pid: &str) {
    if let Some(w) = WINDOW.with(|c| c.borrow().upgrade()) {
        w.open_page(pid);
    }
}

impl SettingsWindow {
    fn new(app: &adw::Application) -> Rc<SettingsWindow> {
        let window = adw::ApplicationWindow::builder().application(app).title("Settings").default_width(1080).default_height(760).build();
        window.set_size_request(360, 400);
        window.add_css_class("wfde-settings");
        follow_appearance(&window);
        let stack = gtk::Stack::builder().transition_type(gtk::StackTransitionType::Crossfade).transition_duration(150).build();
        let split = adw::NavigationSplitView::builder().min_sidebar_width(260.0).max_sidebar_width(300.0).build();
        let nav = adw::NavigationView::new();
        let s = Rc::new(SettingsWindow {
            window,
            stack,
            split,
            nav,
            sidebar: gtk::ListBox::builder().selection_mode(gtk::SelectionMode::Single).build(),
            results: gtk::ListBox::builder().selection_mode(gtk::SelectionMode::None).visible(false).build(),
            search: gtk::SearchEntry::builder().placeholder_text("Find a setting").margin_start(12).margin_end(12).margin_top(4).margin_bottom(8).build(),
            cat_title: gtk::Label::builder().xalign(0.0).margin_start(18).margin_top(8).margin_bottom(4).build(),
            home_search: RefCell::new(None),
            category: RefCell::new(None),
            filling: Cell::new(false),
            weak: RefCell::new(Weak::new()),
        });
        *s.weak.borrow_mut() = Rc::downgrade(&s);
        WINDOW.with(|c| *c.borrow_mut() = Rc::downgrade(&s));
        s.build();
        s
    }

    fn weak(&self) -> Weak<SettingsWindow> {
        self.weak.borrow().clone()
    }

    fn build(self: &Rc<Self>) {
        self.stack.add_named(&self.home_page(), Some("home"));
        self.stack.add_named(&self.split, Some("category"));
        let overlay = adw::ToastOverlay::new();
        overlay.set_child(Some(&self.stack));
        self.window.set_content(Some(&overlay));
        let bp = adw::Breakpoint::new(adw::BreakpointCondition::parse("max-width: 720sp").unwrap());
        bp.add_setter(&self.split, "collapsed", Some(&true.to_value()));
        self.window.add_breakpoint(bp);

        // sidebar: Home, search, the current category's pages
        let side = adw::ToolbarView::new();
        let sh = headerbar(adw::HeaderBar::new());
        sh.set_title_widget(Some(&adw::WindowTitle::new("Settings", "")));
        side.add_top_bar(&sh);
        let sbox = gtk::Box::new(gtk::Orientation::Vertical, 0);
        let home = gtk::ListBox::builder().selection_mode(gtk::SelectionMode::None).build();
        home.add_css_class("navigation-sidebar");
        home.append(&nav_row("home", "Home", "go-home-symbolic"));
        let w = self.weak();
        home.connect_row_activated(move |_, _| {
            if let Some(s) = w.upgrade() {
                s.open_page("home");
            }
        });
        sbox.append(&home);
        let w = self.weak();
        self.search.connect_search_changed(move |_| {
            if let Some(s) = w.upgrade() {
                s.on_search();
            }
        });
        let w = self.weak();
        self.search.connect_activate(move |_| {
            if let Some(s) = w.upgrade() {
                if let Some(r) = s.results.row_at_index(0) {
                    s.open_page(&r.widget_name());
                }
            }
        });
        sbox.append(&self.search);
        self.cat_title.add_css_class("heading");
        sbox.append(&self.cat_title);
        self.sidebar.add_css_class("navigation-sidebar");
        let w = self.weak();
        self.sidebar.connect_row_selected(move |_, row| {
            let (Some(s), Some(row)) = (w.upgrade(), row) else { return };
            if s.filling.get() {
                return;
            }
            s.nav.replace(&[s.page(&row.widget_name())]);
            s.split.set_show_content(true);
        });
        // Narrow window: tapping the current page again goes back to it.
        let split = self.split.downgrade();
        self.sidebar.connect_row_activated(move |_, _| {
            if let Some(s) = split.upgrade() {
                s.set_show_content(true);
            }
        });
        self.results.add_css_class("navigation-sidebar");
        let w = self.weak();
        self.results.connect_row_activated(move |_, row| {
            if let Some(s) = w.upgrade() {
                s.open_page(&row.widget_name());
            }
        });
        let inner = gtk::Box::new(gtk::Orientation::Vertical, 0);
        inner.append(&self.results);
        inner.append(&self.sidebar);
        sbox.append(&gtk::ScrolledWindow::builder().vexpand(true).hscrollbar_policy(gtk::PolicyType::Never).child(&inner).build());
        side.set_content(Some(&sbox));
        scroll_border(&side);
        self.split.set_sidebar(Some(&adw::NavigationPage::new(&side, "Settings")));
        self.split.set_content(Some(&adw::NavigationPage::new(&self.nav, "Content")));
    }

    fn user_card(&self) -> gtk::Button {
        let row = gtk::Box::builder().spacing(12).margin_start(4).margin_end(12).margin_bottom(4).margin_top(4).build();
        let real = glib::real_name().to_string_lossy().into_owned();
        let name = if real.is_empty() || real == "Unknown" { glib::user_name().to_string_lossy().into_owned() } else { real };
        let avatar = adw::Avatar::new(56, Some(&name), true);
        if let Some(t) = pages::accounts::user_avatar() {
            avatar.set_custom_image(Some(&t));
        }
        row.append(&avatar);
        let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).valign(gtk::Align::Center).build();
        let l = gtk::Label::builder().label(&name).xalign(0.0).build();
        l.add_css_class("heading");
        text.append(&l);
        let sub = gtk::Label::builder().label("Local account").xalign(0.0).build();
        sub.add_css_class("dim-label");
        sub.add_css_class("caption");
        text.append(&sub);
        row.append(&text);
        let b = gtk::Button::builder().child(&row).halign(gtk::Align::Start).build();
        b.add_css_class("flat");
        let w = self.weak();
        b.connect_clicked(move |_| {
            if let Some(s) = w.upgrade() {
                s.open_page("accounts");
            }
        });
        b
    }

    fn home_page(&self) -> adw::ToolbarView {
        let content = gtk::Box::builder().orientation(gtk::Orientation::Vertical).spacing(24).margin_top(12).margin_bottom(36).margin_start(24).margin_end(24).build();
        content.append(&self.user_card());
        let title = gtk::Label::new(Some("Settings"));
        title.add_css_class("title-1");
        content.append(&title);
        let search = gtk::SearchEntry::builder().placeholder_text("Find a setting").halign(gtk::Align::Center).hexpand(true).build();
        search.set_size_request(420, -1);
        search.add_css_class("home-search");
        content.append(&search);
        let results = gtk::ListBox::builder().selection_mode(gtk::SelectionMode::None).visible(false).halign(gtk::Align::Center).build();
        results.set_size_request(420, -1);
        results.add_css_class("boxed-list");
        let w = self.weak();
        results.connect_row_activated(move |_, row| {
            if let Some(s) = w.upgrade() {
                s.open_page(&row.widget_name());
            }
        });
        content.append(&results);
        let none = gtk::Label::builder().label("No settings found").visible(false).build();
        none.add_css_class("dim-label");
        content.append(&none);
        let tiles = gtk::FlowBox::builder().selection_mode(gtk::SelectionMode::None).homogeneous(true).min_children_per_line(1)
            .max_children_per_line(4).column_spacing(12).row_spacing(12).valign(gtk::Align::Start).build();
        for (cid, ctitle, icon, _) in CATEGORIES {
            let b = gtk::Box::builder().spacing(14).margin_top(14).margin_bottom(14).margin_start(14).margin_end(14).build();
            b.append(&gtk::Image::builder().icon_name(*icon).pixel_size(32).valign(gtk::Align::Start).build());
            let text = gtk::Box::new(gtk::Orientation::Vertical, 2);
            let t = gtk::Label::builder().label(*ctitle).xalign(0.0).wrap(true).build();
            t.add_css_class("heading");
            let sub = gtk::Label::builder().label(lookup(CATEGORY_SUBTITLES, cid)).xalign(0.0).wrap(true).max_width_chars(24)
                .natural_wrap_mode(gtk::NaturalWrapMode::Word).build();
            sub.add_css_class("dim-label");
            sub.add_css_class("caption");
            text.append(&t);
            text.append(&sub);
            b.append(&text);
            let btn = gtk::Button::builder().child(&b).build();
            btn.add_css_class("card");
            btn.add_css_class("home-tile");
            let (w, cid) = (self.weak(), cid.to_string());
            btn.connect_clicked(move |_| {
                if let Some(s) = w.upgrade() {
                    s.open_page(&cid);
                }
            });
            tiles.append(&btn);
        }
        content.append(&tiles);
        let (r, n, t) = (results.clone(), none.clone(), tiles.clone());
        search.connect_search_changed(move |search| {
            let text = search.text();
            clear_list(&r);
            let hits = if text.is_empty() { Vec::new() } else { search_pages(&text, 12) };
            for (pid, title, icon) in &hits {
                let row = widgets::action_row(title, Some(lookup(SUBTITLES, pid)));
                row.set_activatable(true);
                row.set_widget_name(pid);
                row.add_prefix(&gtk::Image::from_icon_name(icon));
                row.add_suffix(&gtk::Image::from_icon_name("go-next-symbolic"));
                r.append(&row);
            }
            r.set_visible(!hits.is_empty());
            n.set_visible(!text.is_empty() && hits.is_empty());
            t.set_visible(text.is_empty());
        });
        let (w, r) = (self.weak(), results.clone());
        search.connect_activate(move |_| {
            if let (Some(s), Some(row)) = (w.upgrade(), r.row_at_index(0)) {
                s.open_page(&row.widget_name());
            }
        });
        *self.home_search.borrow_mut() = Some(search);
        let clamp = adw::Clamp::builder().maximum_size(1000).child(&content).build();
        let sc = gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).child(&clamp).vexpand(true).build();
        let tv = adw::ToolbarView::new();
        tv.add_top_bar(&headerbar(adw::HeaderBar::builder().show_title(false).build()));
        tv.set_content(Some(&sc));
        scroll_border(&tv);
        tv
    }

    fn show_category(&self, cid: &str) {
        if self.category.borrow().as_deref() == Some(cid) {
            return;
        }
        *self.category.borrow_mut() = Some(cid.to_owned());
        let Some((_, title, _, subs)) = CATEGORIES.iter().find(|c| c.0 == cid) else { return };
        self.cat_title.set_text(title);
        self.filling.set(true);
        clear_list(&self.sidebar);
        for pid in *subs {
            if let Some((t, i)) = page_info(pid) {
                self.sidebar.append(&nav_row(pid, t, i));
            }
        }
        self.filling.set(false);
    }

    fn select(&self, pid: &str) {
        self.filling.set(true);
        let mut i = 0;
        while let Some(r) = self.sidebar.row_at_index(i) {
            if r.widget_name() == pid {
                self.sidebar.select_row(Some(&r));
                break;
            }
            i += 1;
        }
        self.filling.set(false);
    }

    fn page(&self, pid: &str) -> adw::NavigationPage {
        let (title, _) = page_info(pid).unwrap_or(("Settings", ""));
        let content = pages::build(pid);
        let tv = adw::ToolbarView::new();
        tv.add_top_bar(&headerbar(adw::HeaderBar::new()));
        tv.set_content(Some(&content));
        scroll_border(&tv);
        adw::NavigationPage::with_tag(&tv, title, pid)
    }

    /// Open Home, a category (its first page) or a page, from anywhere.
    pub fn open_page(&self, pid: &str) {
        if pid == "home" {
            self.stack.set_visible_child_name("home");
            if let Some(s) = self.home_search.borrow().as_ref() {
                s.set_text("");
                s.grab_focus();
            }
            return;
        }
        let pid = CATEGORIES.iter().find(|c| c.0 == pid).map(|c| c.3[0]).unwrap_or(pid);
        let root = PARENT_PAGES.iter().find(|(p, _)| *p == pid).map(|(_, r)| *r).unwrap_or(pid);
        let Some(cat) = CATEGORIES.iter().find(|c| c.3.contains(&root)) else {
            eprintln!("wfde-settings: unknown page {pid}");
            return;
        };
        self.search.set_text("");
        self.show_category(cat.0);
        self.select(root);
        let mut stack = vec![self.page(root)];
        if pid != root {
            stack.push(self.page(pid));
        }
        self.nav.replace(&stack);
        self.split.set_show_content(true);
        self.stack.set_visible_child_name("category");
    }

    /// Push a sub-page (e.g. Keyboard → Shortcuts) onto the content.
    pub fn push(&self, pid: &str) {
        self.nav.push(&self.page(pid));
        self.split.set_show_content(true);
    }

    fn on_search(&self) {
        let text = self.search.text();
        clear_list(&self.results);
        let hits = if text.is_empty() { Vec::new() } else { search_pages(&text, 12) };
        for (pid, title, icon) in hits {
            self.results.append(&nav_row(pid, title, icon));
        }
        self.results.set_visible(!text.is_empty());
        self.sidebar.set_visible(text.is_empty());
        self.cat_title.set_visible(text.is_empty());
    }
}

/// Push a sub-page in the open window.
pub fn push_page(pid: &str) {
    if let Some(w) = WINDOW.with(|c| c.borrow().upgrade()) {
        w.push(pid);
    }
}

fn main() -> glib::ExitCode {
    let app = adw::Application::builder().application_id("org.wfde.Settings").flags(gio::ApplicationFlags::HANDLES_COMMAND_LINE).build();
    app.connect_startup(|app| {
        if let Some(s) = gtk::Settings::default() {
            s.set_gtk_decoration_layout(Some(":minimize,maximize,close"));
        }
        wfde_common::apps::set_launch_context_factory(Box::new(|| gdk::Display::default().map(|d| d.app_launch_context().upcast())));
        if let Some(display) = gdk::Display::default() {
            gtk::IconTheme::for_display(&display).add_search_path(paths::data_path("icons"));
            let css = gtk::CssProvider::new();
            css.load_from_path(paths::data_path("settings.css"));
            gtk::style_context_add_provider_for_display(&display, &css, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION);
        }
        let quit = gio::SimpleAction::new("quit", None);
        let a = app.downgrade();
        quit.connect_activate(move |_, _| {
            if let Some(a) = a.upgrade() {
                a.quit();
            }
        });
        app.add_action(&quit);
        app.set_accels_for_action("app.quit", &["<Ctrl>q"]);
        app.set_accels_for_action("window.close", &["<Ctrl>w"]);
    });
    let window: Rc<RefCell<Option<Rc<SettingsWindow>>>> = Rc::new(RefCell::new(None));
    app.connect_command_line(move |app, cmdline| {
        let args: Vec<String> = cmdline.arguments().iter().skip(1).map(|a| a.to_string_lossy().into_owned()).collect();
        let created = window.borrow().is_none();
        if created {
            let w = SettingsWindow::new(app);
            if args.is_empty() {
                w.open_page("home");
            }
            *window.borrow_mut() = Some(w);
        }
        let w = window.borrow().clone().unwrap();
        if let Some(page) = args.first() {
            w.open_page(page);
        }
        w.window.present();
        if args.is_empty() && w.stack.visible_child_name().as_deref() == Some("home") {
            // Type right away to search, like Windows Settings' home page.
            let w = w.clone();
            glib::idle_add_local_once(move || {
                if let Some(s) = w.home_search.borrow().as_ref() {
                    s.grab_focus();
                }
            });
        }
        glib::ExitCode::SUCCESS
    });
    app.run()
}
