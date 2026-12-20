//! Quick settings flyout (Windows 11 style): toggles, sliders, sub-pages.

use std::cell::{Cell, RefCell};
use std::rc::{Rc, Weak};

use gtk::prelude::*;
use gtk::{gdk, gio, glib, pango};
use gtk4_layer_shell::KeyboardMode;
use intide_common::apps::{self, Apps};
use intide_common::theme;
use intide_services::audio::{Audio, SINK, volume_icon};
use intide_services::bluetooth::Bluetooth;
use intide_services::brightness::Brightness;
use intide_services::caffeine::Caffeine;
use intide_services::media::Media;
use intide_services::network::{AccessPoint, Network, signal_icon};
use intide_services::nightlight::NightLight;
use intide_services::power::Power;

use crate::notifications::NotificationServer;
use crate::surface::{Flyout, Side, clear};

fn profile_label(p: &str) -> String {
    match p {
        "power-saver" => "Power saver".into(),
        "balanced" => "Balanced".into(),
        "performance" => "Performance".into(),
        other => other.to_owned(),
    }
}

fn profile_icon(p: &str) -> Option<&'static str> {
    match p {
        "power-saver" => Some("power-profile-power-saver-symbolic"),
        "balanced" => Some("power-profile-balanced-symbolic"),
        "performance" => Some("power-profile-performance-symbolic"),
        _ => None,
    }
}

pub fn open_settings(page: Option<&str>) {
    let mut args = vec!["intide-settings"];
    args.extend(page);
    apps::spawn(&args, Some("intide-settings"));
}

/// Toggle tile; with a "more" action a chevron half opens a sub-page.
struct Tile {
    root: gtk::Box,
    toggle: gtk::Button,
    image: gtk::Image,
    caption: gtk::Label,
    cell: gtk::Box,
}

impl Tile {
    fn new(icon: &str, label: &str, on_toggle: Box<dyn Fn()>, on_more: Option<Box<dyn Fn()>>) -> Tile {
        let root = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        root.add_css_class("qs-tile");
        root.add_css_class("linked");
        let toggle = gtk::Button::builder().hexpand(true).build();
        toggle.add_css_class("qs-toggle");
        let inner = gtk::Box::builder().halign(gtk::Align::Center).valign(gtk::Align::Center).build();
        let image = gtk::Image::builder().icon_name(icon).pixel_size(16).build();
        inner.append(&image);
        toggle.set_child(Some(&inner));
        toggle.connect_clicked(move |_| on_toggle());
        root.append(&toggle);
        if let Some(more_cb) = on_more {
            let more = gtk::Button::from_icon_name("pan-end-symbolic");
            more.add_css_class("qs-more");
            more.connect_clicked(move |_| more_cb());
            root.append(&more);
            root.add_css_class("split");
        }
        let caption = gtk::Label::builder().label(label).ellipsize(pango::EllipsizeMode::End).max_width_chars(12).build();
        caption.add_css_class("qs-caption");
        let cell = gtk::Box::new(gtk::Orientation::Vertical, 6);
        cell.add_css_class("qs-cell");
        cell.append(&root);
        cell.append(&caption);
        Tile { root, toggle, image, caption, cell }
    }

    fn set_state(&self, on: bool, icon: Option<&str>, label: Option<&str>) {
        if on {
            self.root.add_css_class("on");
        } else {
            self.root.remove_css_class("on");
        }
        if let Some(i) = icon {
            self.image.set_icon_name(Some(i));
        }
        if let Some(l) = label {
            self.caption.set_text(l);
        }
    }
}

struct SliderRow {
    root: gtk::Box,
    icon: gtk::Button,
    scale: gtk::Scale,
    block: Rc<Cell<bool>>,
}

impl SliderRow {
    fn new(icon: &str, on_change: Box<dyn Fn(f64)>, on_icon: Option<Box<dyn Fn()>>, on_more: Option<Box<dyn Fn()>>) -> SliderRow {
        let root = gtk::Box::new(gtk::Orientation::Horizontal, 8);
        root.add_css_class("qs-slider");
        let icon_button = gtk::Button::from_icon_name(icon);
        icon_button.add_css_class("flat");
        match on_icon {
            Some(cb) => {
                icon_button.connect_clicked(move |_| cb());
            }
            None => icon_button.set_can_target(false),
        }
        let scale = gtk::Scale::with_range(gtk::Orientation::Horizontal, 0.0, 100.0, 1.0);
        scale.set_hexpand(true);
        scale.set_draw_value(false);
        let block = Rc::new(Cell::new(false));
        let b = block.clone();
        scale.connect_value_changed(move |s| {
            if !b.get() {
                on_change(s.value() / 100.0);
            }
        });
        root.append(&icon_button);
        root.append(&scale);
        if let Some(cb) = on_more {
            let more = gtk::Button::from_icon_name("pan-end-symbolic");
            more.add_css_class("flat");
            more.connect_clicked(move |_| cb());
            root.append(&more);
        }
        SliderRow { root, icon: icon_button, scale, block }
    }

    fn set_value(&self, v: f64, icon: Option<&str>) {
        if self.scale.has_css_class("dragging") {
            return;
        }
        self.block.set(true);
        self.scale.set_value((v * 100.0).round());
        self.block.set(false);
        if let Some(i) = icon {
            self.icon.set_icon_name(i);
        }
    }
}

struct SubPage {
    root: gtk::Box,
    switch: Option<gtk::Switch>,
    list: gtk::Box,
}

impl SubPage {
    fn new(qs: Weak<QuickSettings>, title: &str, switch_cb: Option<Box<dyn Fn(bool)>>, footer: (&str, Option<&'static str>)) -> SubPage {
        let root = gtk::Box::new(gtk::Orientation::Vertical, 8);
        root.add_css_class("qs-subpage");
        let head = gtk::Box::new(gtk::Orientation::Horizontal, 8);
        let back = gtk::Button::from_icon_name("go-previous-symbolic");
        back.add_css_class("flat");
        let q = qs.clone();
        back.connect_clicked(move |_| {
            if let Some(q) = q.upgrade() {
                q.show_main();
            }
        });
        head.append(&back);
        let t = gtk::Label::builder().label(title).xalign(0.0).hexpand(true).build();
        t.add_css_class("heading");
        head.append(&t);
        let switch = switch_cb.map(|cb| {
            let s = gtk::Switch::builder().valign(gtk::Align::Center).build();
            s.connect_state_set(move |_, on| {
                cb(on);
                glib::Propagation::Proceed
            });
            head.append(&s);
            s
        });
        root.append(&head);
        let list = gtk::Box::new(gtk::Orientation::Vertical, 2);
        let scroll = gtk::ScrolledWindow::builder().hscrollbar_policy(gtk::PolicyType::Never).propagate_natural_height(true)
            .max_content_height(360).min_content_height(120).child(&list).build();
        root.append(&scroll);
        let f = gtk::Button::builder().label(footer.0).halign(gtk::Align::Start).build();
        f.add_css_class("flat");
        f.add_css_class("link");
        let page = footer.1;
        f.connect_clicked(move |_| {
            if let Some(q) = qs.upgrade() {
                q.flyout.close();
            }
            open_settings(page);
        });
        root.append(&f);
        SubPage { root, switch, list }
    }

    fn set_switch(&self, on: bool) {
        if let Some(s) = &self.switch {
            if s.is_active() != on {
                s.set_active(on);
            }
        }
    }
}

pub struct QuickSettings {
    pub flyout: Rc<Flyout>,
    caffeine: Rc<Caffeine>,
    stack: gtk::Stack,
    tiles: RefCell<Vec<Tile>>,
    grid: gtk::Grid,
    laid_out: RefCell<Vec<gtk::Box>>,
    caffeine_error: gtk::Label,
    brightness: RefCell<Option<SliderRow>>,
    volume: RefCell<Option<SliderRow>>,
    battery_button: gtk::Button,
    bat_icon: gtk::Image,
    bat_label: gtk::Label,
    media_card: gtk::Box,
    m_art: gtk::Image,
    m_title: gtk::Label,
    m_artist: gtk::Label,
    m_play: gtk::Button,
    pages: RefCell<Vec<(&'static str, SubPage)>>,
    expanded_ssid: RefCell<Option<String>>,
    _iface: Option<gio::Settings>,
    weak: RefCell<Weak<QuickSettings>>,
}

// Tile indexes
const WIFI: usize = 0;
const BT: usize = 1;
const AIR: usize = 2;
const PROFILE: usize = 3;
const NIGHT: usize = 4;
const DARK: usize = 5;
const DND: usize = 6;
const CAFFEINE: usize = 7;

impl QuickSettings {
    pub fn new(caffeine: Rc<Caffeine>) -> Rc<QuickSettings> {
        let flyout = Flyout::new("intide-quick-settings", Side::Right, KeyboardMode::Exclusive, Some("quick-settings"));
        let stack = gtk::Stack::builder().transition_type(gtk::StackTransitionType::SlideLeftRight).transition_duration(180)
            .vhomogeneous(false).interpolate_size(true).build();
        flyout.set_body(&stack);
        let media_card = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        media_card.add_css_class("qs-media");
        let m_art = gtk::Image::builder().pixel_size(56).build();
        m_art.add_css_class("art");
        let m_title = gtk::Label::builder().xalign(0.0).ellipsize(pango::EllipsizeMode::End).max_width_chars(24).build();
        m_title.add_css_class("title");
        let m_artist = gtk::Label::builder().xalign(0.0).ellipsize(pango::EllipsizeMode::End).max_width_chars(24).build();
        m_artist.add_css_class("dim-label");
        let m_play = gtk::Button::from_icon_name("media-playback-start-symbolic");
        let bat_icon = gtk::Image::from_icon_name("battery-full-symbolic");
        let bat_label = gtk::Label::builder().xalign(0.0).build();
        let battery = gtk::Box::builder().spacing(6).hexpand(true).build();
        battery.append(&bat_icon);
        battery.append(&bat_label);
        let battery_button = gtk::Button::builder().child(&battery).halign(gtk::Align::Start).build();
        battery_button.add_css_class("flat");
        let qs = Rc::new(QuickSettings {
            flyout,
            caffeine,
            stack,
            tiles: RefCell::new(Vec::new()),
            grid: gtk::Grid::builder().column_spacing(12).row_spacing(14).column_homogeneous(true).build(),
            laid_out: RefCell::new(Vec::new()),
            caffeine_error: gtk::Label::builder().xalign(0.0).wrap(true).max_width_chars(32).build(),
            brightness: RefCell::new(None),
            volume: RefCell::new(None),
            battery_button,
            bat_icon,
            bat_label,
            media_card,
            m_art,
            m_title,
            m_artist,
            m_play,
            pages: RefCell::new(Vec::new()),
            expanded_ssid: RefCell::new(None),
            _iface: theme::settings(),
            weak: RefCell::new(Weak::new()),
        });
        *qs.weak.borrow_mut() = Rc::downgrade(&qs);
        qs.build();
        qs
    }

    fn weak(&self) -> Weak<QuickSettings> {
        self.weak.borrow().clone()
    }

    fn build(self: &Rc<Self>) {
        let main = gtk::Box::new(gtk::Orientation::Vertical, 0);
        self.build_media();
        main.append(&self.media_card);
        let body = gtk::Box::new(gtk::Orientation::Vertical, 16);
        body.add_css_class("qs-body");
        let net = Network::get();
        let bt = Bluetooth::get();
        let w = self.weak();
        let page = move |name: &'static str| -> Option<Box<dyn Fn()>> {
            let w = w.clone();
            Some(Box::new(move || {
                if let Some(q) = w.upgrade() {
                    q.show_page(name);
                }
            }))
        };
        let caffeine = self.caffeine.clone();
        let tiles = vec![
            Tile::new("network-wireless-symbolic", "Wi-Fi", Box::new(|| {
                let n = Network::get();
                n.set_wifi_enabled(!n.wifi_enabled());
            }), page("wifi")),
            Tile::new("bluetooth-active-symbolic", "Bluetooth", Box::new(|| {
                let b = Bluetooth::get();
                b.set_powered(!b.powered());
            }), page("bluetooth")),
            Tile::new("airplane-mode-symbolic", "Airplane mode", Box::new(|| {
                let on = !Network::get().airplane();
                Network::get().set_airplane(on);
                if Bluetooth::get().available() {
                    Bluetooth::get().set_powered(!on);
                }
            }), None),
            Tile::new("power-profile-balanced-symbolic", "Balanced", Box::new(|| {
                let p = Power::get();
                let avail = p.available_profiles();
                if let Some(i) = p.profile().and_then(|cur| avail.iter().position(|a| *a == cur)) {
                    p.set_profile(&avail[(i + 1) % avail.len()]);
                }
            }), None),
            Tile::new("night-light-symbolic", "Night light", Box::new(|| {
                let n = NightLight::get();
                n.set_enabled(!n.enabled());
            }), None),
            Tile::new("intide-dark-mode-symbolic", "Dark mode", Box::new(|| {
                if let Err(e) = theme::set_dark(!theme::is_dark()) {
                    eprintln!("intide: dark mode: {e}");
                }
            }), None),
            Tile::new("notifications-disabled-symbolic", "Do not disturb", Box::new(|| {
                let n = NotificationServer::get();
                n.set_dnd(!n.dnd());
            }), None),
            Tile::new("display-brightness-symbolic", "Caffeine", Box::new(move || caffeine.set_enabled(!caffeine.enabled())), None),
        ];
        tiles[CAFFEINE].toggle.set_tooltip_text(Some("Prevent automatic screen-off, lock and sleep; manual lock, sleep and lid actions still work"));
        *self.tiles.borrow_mut() = tiles;
        body.append(&self.grid);
        self.reflow_tiles();
        self.caffeine_error.add_css_class("error");
        body.append(&self.caffeine_error);
        self.update_caffeine();
        let brightness = SliderRow::new("display-brightness-symbolic", Box::new(|v| Brightness::get().set(v)), None, None);
        body.append(&brightness.root);
        *self.brightness.borrow_mut() = Some(brightness);
        let volume = SliderRow::new("audio-volume-high-symbolic", Box::new(|v| {
            let a = Audio::get();
            if let Some(n) = a.default(SINK) {
                a.set_volume(n.id, v, Some(false));
            }
        }), Some(Box::new(|| Audio::get().toggle_mute(SINK))), page("audio"));
        body.append(&volume.root);
        *self.volume.borrow_mut() = Some(volume);
        main.append(&body);

        let footer = gtk::Box::new(gtk::Orientation::Horizontal, 4);
        footer.add_css_class("qs-footer");
        let w = self.weak();
        self.battery_button.connect_clicked(move |_| {
            if let Some(q) = w.upgrade() {
                q.flyout.close();
            }
            open_settings(Some("power"));
        });
        footer.append(&self.battery_button);
        footer.append(&gtk::Box::builder().hexpand(true).build());
        let gear = gtk::Button::builder().icon_name("emblem-system-symbolic").tooltip_text("All settings").build();
        gear.add_css_class("flat");
        let w = self.weak();
        gear.connect_clicked(move |_| {
            if let Some(q) = w.upgrade() {
                q.flyout.close();
            }
            open_settings(None);
        });
        footer.append(&gear);
        main.append(&footer);
        self.stack.add_named(&main, Some("main"));

        let pages = vec![
            ("wifi", SubPage::new(self.weak(), "Wi-Fi", Some(Box::new(|on| Network::get().set_wifi_enabled(on))), ("More Wi-Fi settings", Some("wifi")))),
            ("bluetooth", SubPage::new(self.weak(), "Bluetooth", Some(Box::new(|on| Bluetooth::get().set_powered(on))), ("More Bluetooth settings", Some("bluetooth")))),
            ("audio", SubPage::new(self.weak(), "Sound output", None, ("More volume settings", Some("sound")))),
        ];
        for (name, p) in &pages {
            self.stack.add_named(&p.root, Some(name));
        }
        *self.pages.borrow_mut() = pages;

        // Keep in step with the services while open.
        let connect = |signal: &intide_common::signal::Signal, f: fn(&QuickSettings)| {
            let w = self.weak();
            signal.connect(move |_| {
                if let Some(q) = w.upgrade() {
                    if q.flyout.is_open() {
                        f(&q);
                    }
                }
            });
        };
        connect(&Audio::get().changed, QuickSettings::update_audio);
        connect(&net.changed, QuickSettings::update_network);
        connect(&bt.changed, QuickSettings::update_bluetooth);
        connect(&Power::get().changed, QuickSettings::update_power);
        connect(&Brightness::get().changed, QuickSettings::update_brightness);
        connect(&NightLight::get().changed, QuickSettings::update_toggles);
        connect(&NotificationServer::get().changed, QuickSettings::update_toggles);
        connect(&Media::get().changed, QuickSettings::update_media);
        connect(&self.caffeine.changed, QuickSettings::update_caffeine);
        connect(&net.access_points_changed, QuickSettings::fill_wifi);
        if let Some(iface) = &self._iface {
            let w = self.weak();
            iface.connect_changed(Some("color-scheme"), move |_, _| {
                if let Some(q) = w.upgrade() {
                    q.update_toggles();
                }
            });
        }
        let w = self.weak();
        *self.flyout.on_open.borrow_mut() = Some(Box::new(move || {
            if let Some(q) = w.upgrade() {
                q.stack.set_transition_type(gtk::StackTransitionType::None);
                q.stack.set_visible_child_name("main");
                q.stack.set_transition_type(gtk::StackTransitionType::SlideLeftRight);
                q.update_all();
            }
        }));
        *self.flyout.on_close.borrow_mut() = Some(Box::new(|| Bluetooth::get().stop_discovery()));
    }

    fn build_media(&self) {
        self.media_card.append(&self.m_art);
        let info = gtk::Box::builder().orientation(gtk::Orientation::Vertical).hexpand(true).valign(gtk::Align::Center).build();
        info.append(&self.m_title);
        info.append(&self.m_artist);
        self.media_card.append(&info);
        let controls = gtk::Box::builder().spacing(2).valign(gtk::Align::Center).build();
        let prev = gtk::Button::from_icon_name("media-skip-backward-symbolic");
        prev.connect_clicked(|_| Media::get().previous());
        self.m_play.connect_clicked(|_| Media::get().play_pause());
        let next = gtk::Button::from_icon_name("media-skip-forward-symbolic");
        next.connect_clicked(|_| Media::get().next());
        for b in [&prev, &self.m_play, &next] {
            b.add_css_class("flat");
            b.add_css_class("circular");
            controls.append(b);
        }
        self.media_card.append(&controls);
    }

    fn page(&self, name: &str) -> Option<(gtk::Box, Option<gtk::Switch>)> {
        self.pages.borrow().iter().find(|(n, _)| *n == name).map(|(_, p)| (p.list.clone(), p.switch.clone()))
    }

    fn set_page_switch(&self, name: &str, on: bool) {
        if let Some((_, p)) = self.pages.borrow().iter().find(|(n, _)| *n == name) {
            p.set_switch(on);
        }
    }

    fn visible_page(&self) -> String {
        self.stack.visible_child_name().map(|s| s.to_string()).unwrap_or_default()
    }

    pub fn show_main(&self) {
        self.stack.set_transition_type(gtk::StackTransitionType::SlideRight);
        self.stack.set_visible_child_name("main");
        Bluetooth::get().stop_discovery();
    }

    fn show_page(&self, name: &str) {
        self.stack.set_transition_type(gtk::StackTransitionType::SlideLeft);
        match name {
            "wifi" => {
                Network::get().scan();
                self.fill_wifi();
            }
            "bluetooth" => {
                Bluetooth::get().start_discovery();
                self.fill_bluetooth();
            }
            "audio" => self.fill_audio(),
            _ => {}
        }
        self.stack.set_visible_child_name(name);
    }

    /// Lay out only the available tiles: a tile hidden for missing hardware
    /// or software must not leave an empty cell behind.
    fn reflow_tiles(&self) {
        let visible: Vec<gtk::Box> = self.tiles.borrow().iter().map(|t| t.cell.clone()).filter(|c| c.is_visible()).collect();
        if *self.laid_out.borrow() == visible {
            return;
        }
        for t in self.tiles.borrow().iter() {
            if t.cell.parent().as_ref() == Some(self.grid.upcast_ref()) {
                self.grid.remove(&t.cell);
            }
        }
        for (i, cell) in visible.iter().enumerate() {
            self.grid.attach(cell, (i % 3) as i32, (i / 3) as i32, 1, 1);
        }
        *self.laid_out.borrow_mut() = visible;
    }

    fn update_all(&self) {
        self.update_network();
        self.update_bluetooth();
        self.update_toggles();
        self.update_caffeine();
        self.update_power();
        self.update_brightness();
        self.update_audio();
        self.update_media();
    }

    fn update_network(&self) {
        let net = Network::get();
        let (icon, title, _) = net.status();
        let has_wifi = !net.wifi_devices().is_empty();
        let on = net.wifi_enabled();
        let connected = net.access_points().iter().any(|a| a.active);
        {
            let tiles = self.tiles.borrow();
            tiles[WIFI].cell.set_visible(has_wifi);
            tiles[WIFI].set_state(on, Some(if on { &icon } else { "network-wireless-disabled-symbolic" }), Some(if on && connected { &title } else { "Wi-Fi" }));
            tiles[AIR].set_state(net.airplane(), None, None);
        }
        self.reflow_tiles();
        self.set_page_switch("wifi", on);
        if self.visible_page() == "wifi" {
            self.fill_wifi();
        }
    }

    fn update_bluetooth(&self) {
        let bt = Bluetooth::get();
        let on = bt.powered();
        let connected: Vec<_> = bt.devices().into_iter().filter(|d| d.connected()).collect();
        let label = match connected.len() {
            0 => "Bluetooth".to_owned(),
            1 => connected[0].name(),
            n => format!("{n} devices"),
        };
        {
            let tiles = self.tiles.borrow();
            tiles[BT].cell.set_visible(bt.available());
            tiles[BT].set_state(on, Some(if on { "bluetooth-active-symbolic" } else { "bluetooth-disabled-symbolic" }), Some(&label));
        }
        self.reflow_tiles();
        self.set_page_switch("bluetooth", on);
        if self.visible_page() == "bluetooth" {
            self.fill_bluetooth();
        }
    }

    fn update_toggles(&self) {
        {
            let tiles = self.tiles.borrow();
            tiles[DARK].set_state(theme::is_dark(), None, None);
            let night = NightLight::get();
            tiles[NIGHT].cell.set_visible(night.available);
            tiles[NIGHT].set_state(night.enabled(), None, None);
            tiles[DND].set_state(NotificationServer::get().dnd(), None, None);
        }
        self.reflow_tiles();
    }

    fn update_caffeine(&self) {
        let on = self.caffeine.enabled();
        let tiles = self.tiles.borrow();
        if let Some(t) = tiles.get(CAFFEINE) {
            t.set_state(on, None, None);
            t.toggle.update_property(&[gtk::accessible::Property::Label(if on { "Caffeine — On" } else { "Caffeine — Off" })]);
        }
        let error = self.caffeine.error.borrow().clone();
        self.caffeine_error.set_text(error.as_deref().unwrap_or(""));
        self.caffeine_error.set_visible(error.is_some());
    }

    fn update_power(&self) {
        let p = Power::get();
        let profile = p.profile();
        {
            let tiles = self.tiles.borrow();
            tiles[PROFILE].cell.set_visible(profile.is_some());
            if let Some(prof) = &profile {
                tiles[PROFILE].set_state(prof != "balanced", profile_icon(prof), Some(&profile_label(prof)));
            }
        }
        self.reflow_tiles();
        self.battery_button.set_visible(p.has_battery());
        if p.has_battery() {
            self.bat_icon.set_icon_name(Some(&p.icon()));
            let mut text = format!("{}%", p.percentage().round());
            if p.charging() && p.state() != 4 {
                text.push_str(" · charging");
            }
            self.bat_label.set_text(&text);
            let t = p.time_text();
            self.bat_label.set_tooltip_text(if t.is_empty() { None } else { Some(&t) });
        }
    }

    fn update_brightness(&self) {
        let b = Brightness::get();
        if let Some(s) = self.brightness.borrow().as_ref() {
            s.root.set_visible(b.available());
            s.set_value(b.value(), None);
        }
    }

    fn update_audio(&self) {
        let n = Audio::get().default(SINK);
        if let Some(s) = self.volume.borrow().as_ref() {
            s.root.set_sensitive(n.is_some());
            if let Some(n) = &n {
                s.set_value(if n.mute { 0.0 } else { n.volume }, Some(volume_icon(Some(n))));
                s.root.set_tooltip_text(Some(&n.description));
            }
        }
        if self.visible_page() == "audio" {
            self.fill_audio();
        }
    }

    fn update_media(&self) {
        let info = Media::get().info();
        self.media_card.set_visible(info.as_ref().is_some_and(|i| !i.title.is_empty() || !i.artist.is_empty()));
        let Some(info) = info else { return };
        self.m_title.set_text(if info.title.is_empty() { &info.app } else { &info.title });
        self.m_artist.set_text(&info.artist);
        self.m_play.set_icon_name(if info.playing { "media-playback-pause-symbolic" } else { "media-playback-start-symbolic" });
        if info.art.starts_with("file://") {
            match gdk::Texture::from_file(&gio::File::for_uri(&info.art)) {
                Ok(t) => self.m_art.set_paintable(Some(&t)),
                Err(_) => self.m_art.set_icon_name(Some("audio-x-generic-symbolic")),
            }
        } else {
            let app = Apps::get().for_app_id(&info.app);
            self.m_art.set_from_gicon(&apps::icon_for(app.as_ref(), Some(&info.app)));
        }
    }

    // ---- sub-pages ----------------------------------------------------------

    fn row(icon: &str, title: &str, subtitle: Option<&str>, active: bool, trailing: Option<&gtk::Widget>, on_click: Option<Box<dyn Fn()>>) -> gtk::Button {
        let btn = gtk::Button::new();
        btn.add_css_class("flat");
        btn.add_css_class("qs-row");
        if active {
            btn.add_css_class("active");
        }
        let content = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        content.append(&gtk::Image::builder().icon_name(icon).pixel_size(16).build());
        let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).hexpand(true).build();
        text.append(&gtk::Label::builder().label(title).xalign(0.0).ellipsize(pango::EllipsizeMode::End).build());
        if let Some(sub) = subtitle {
            let s = gtk::Label::builder().label(sub).xalign(0.0).build();
            s.add_css_class("caption");
            s.add_css_class("dim-label");
            text.append(&s);
        }
        content.append(&text);
        if let Some(t) = trailing {
            content.append(t);
        }
        btn.set_child(Some(&content));
        if let Some(cb) = on_click {
            btn.connect_clicked(move |_| cb());
        }
        btn
    }

    fn fill_wifi(&self) {
        let Some((list, _)) = self.page("wifi") else { return };
        clear(&list);
        let net = Network::get();
        if !net.wifi_enabled() {
            let l = gtk::Label::new(Some("Wi-Fi is turned off"));
            l.add_css_class("dim-label");
            list.append(&l);
            return;
        }
        let expanded = self.expanded_ssid.borrow().clone();
        for e in net.access_points().into_iter().take(25) {
            let sub = match (e.active, e.secure) {
                (true, true) => "Connected, secured",
                (true, false) => "Connected",
                (false, true) => "Secured",
                (false, false) => "Open",
            };
            let lock = gtk::Image::builder().icon_name(if e.secure { "channel-secure-symbolic" } else { "channel-insecure-symbolic" }).pixel_size(12).build();
            lock.add_css_class("dim-label");
            let is_expanded = expanded.as_deref() == Some(e.ssid.as_str());
            let (w, ssid) = (self.weak(), e.ssid.clone());
            list.append(&Self::row(signal_icon(Some(e.strength)), &e.ssid, (e.active || is_expanded).then_some(sub), e.active,
                Some(lock.upcast_ref()), Some(Box::new(move || {
                    if let Some(q) = w.upgrade() {
                        q.toggle_expand(&ssid);
                    }
                }))));
            if is_expanded {
                list.append(&self.wifi_details(&e));
            }
        }
    }

    fn toggle_expand(&self, ssid: &str) {
        let current = self.expanded_ssid.borrow().clone();
        *self.expanded_ssid.borrow_mut() = if current.as_deref() == Some(ssid) { None } else { Some(ssid.to_owned()) };
        self.fill_wifi();
    }

    fn wifi_details(&self, e: &AccessPoint) -> gtk::Box {
        let content = gtk::Box::new(gtk::Orientation::Vertical, 8);
        content.add_css_class("qs-expand");
        let status = gtk::Label::builder().xalign(0.0).wrap(true).build();
        status.add_css_class("caption");
        let buttons = gtk::Box::builder().spacing(8).halign(gtk::Align::End).build();
        if e.active {
            let b = gtk::Button::with_label("Disconnect");
            let (w, ssid) = (self.weak(), e.ssid.clone());
            b.connect_clicked(move |_| {
                Network::get().disconnect_wifi();
                if let Some(q) = w.upgrade() {
                    q.toggle_expand(&ssid);
                }
            });
            buttons.append(&b);
            content.append(&buttons);
            return content;
        }
        if e.enterprise && e.known.is_none() {
            status.set_text("This network needs enterprise sign-in. Set it up in Settings.");
            content.append(&status);
            return content;
        }
        let entry = (e.secure && e.known.is_none()).then(|| {
            let entry = gtk::PasswordEntry::builder().show_peek_icon(true).placeholder_text("Enter the network security key").build();
            content.append(&entry);
            entry
        });
        content.append(&status);
        let connect = gtk::Button::with_label("Connect");
        connect.add_css_class("suggested-action");
        let go = {
            let (w, e, status, connect, entry) = (self.weak(), e.clone(), status.clone(), connect.clone(), entry.clone());
            Rc::new(move || {
                status.set_text("Connecting…");
                connect.set_sensitive(false);
                let password = entry.as_ref().map(|en| en.text().to_string());
                let (w, status, connect) = (w.clone(), status.clone(), connect.clone());
                Network::get().connect_ap(&e, password.as_deref(), Some(Box::new(move |ok, err| {
                    if ok {
                        if let Some(q) = w.upgrade() {
                            *q.expanded_ssid.borrow_mut() = None;
                            q.fill_wifi();
                        }
                    } else {
                        status.set_text(&format!("Can't connect to this network.{}", err.map(|e| format!("\n{e}")).unwrap_or_default()));
                        connect.set_sensitive(true);
                    }
                })));
            })
        };
        let g = go.clone();
        connect.connect_clicked(move |_| g());
        if let Some(entry) = &entry {
            entry.connect_activate(move |_| go());
            let entry = entry.clone();
            glib::idle_add_local_once(move || {
                entry.grab_focus();
            });
        }
        buttons.append(&connect);
        content.append(&buttons);
        content
    }

    fn fill_bluetooth(&self) {
        let Some((list, _)) = self.page("bluetooth") else { return };
        clear(&list);
        let bt = Bluetooth::get();
        if !bt.powered() {
            let l = gtk::Label::new(Some("Bluetooth is turned off"));
            l.add_css_class("dim-label");
            list.append(&l);
            return;
        }
        let paired: Vec<_> = bt.devices().into_iter().filter(|d| d.paired()).collect();
        if paired.is_empty() {
            let l = gtk::Label::builder().label("No paired devices. Pair one in Settings.").wrap(true).build();
            l.add_css_class("dim-label");
            list.append(&l);
        }
        for d in paired {
            let busy = bt.busy.borrow().contains(&d.path);
            let mut sub = if busy { "Connecting…" } else if d.connected() { "Connected" } else { "Paired" }.to_owned();
            if let (true, Some(b)) = (d.connected(), d.battery()) {
                sub.push_str(&format!(" · {b}% battery"));
            }
            let dev = d.clone();
            list.append(&Self::row(d.icon(), &d.name(), Some(&sub), d.connected(), None, Some(Box::new(move || {
                let bt = Bluetooth::get();
                if dev.connected() { bt.disconnect_device(&dev, None) } else { bt.connect_device(&dev, None) }
            }))));
        }
    }

    fn fill_audio(&self) {
        let Some((list, _)) = self.page("audio") else { return };
        clear(&list);
        let audio = Audio::get();
        let default = audio.default_id(SINK);
        for n in audio.devices(SINK) {
            let check = (Some(n.id) == default).then(|| gtk::Image::from_icon_name("object-select-symbolic"));
            let node = n.clone();
            list.append(&Self::row("audio-speakers-symbolic", &n.description, None, Some(n.id) == default,
                check.as_ref().map(|c| c.upcast_ref()), Some(Box::new(move || Audio::get().set_default(&node)))));
        }
        let streams = audio.streams();
        if !streams.is_empty() {
            let h = gtk::Label::builder().label("Volume mixer").xalign(0.0).build();
            h.add_css_class("heading");
            h.add_css_class("qs-section");
            list.append(&h);
            for s in streams {
                let row = gtk::Box::new(gtk::Orientation::Horizontal, 8);
                row.add_css_class("qs-mixer");
                let key = if s.icon.is_empty() { s.app_name.clone() } else { s.icon.clone() };
                let app = Apps::get().for_app_id(&key);
                let icon = gtk::Image::from_gicon(&apps::icon_for(app.as_ref(), Some(if s.icon.is_empty() { "audio-x-generic" } else { &s.icon })));
                icon.set_pixel_size(20);
                icon.set_tooltip_text(Some(&s.app_name));
                row.append(&icon);
                let scale = gtk::Scale::with_range(gtk::Orientation::Horizontal, 0.0, 100.0, 1.0);
                scale.set_hexpand(true);
                scale.set_draw_value(false);
                scale.set_value((s.volume * 100.0).round());
                let id = s.id;
                scale.connect_value_changed(move |w| Audio::get().set_volume(id, w.value() / 100.0, None));
                row.append(&scale);
                list.append(&row);
            }
        }
    }
}
