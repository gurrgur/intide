//! System: sound, notifications, power, multitasking, about, night light.

use std::cell::RefCell;
use std::rc::Rc;

use adw::prelude::*;
use gtk::{gdk, gio, glib};
use wfde_common::apps::{self, Apps};
use wfde_common::config::Config;
use wfde_common::ipc::Labwc;
use wfde_services::audio::{Audio, Node, SINK, SOURCE};
use wfde_services::nightlight::NightLight;
use wfde_services::power::Power;

use crate::widgets::{self as w, Binding, ScaleOptions, TIMEOUTS};

// ---- night light (shown on the Display page) ---------------------------------

fn float_text(key: &str) -> Binding<String> {
    let (k1, k2) = (key.to_owned(), key.to_owned());
    Binding::new(move || Config::get().value(&k1).map(|v| v.to_string()), move |v: String| {
        let f: f64 = v.trim().parse().map_err(|_| "Enter a number".to_owned())?;
        Config::get().set(&k2, f);
        Ok(())
    })
}

pub fn night_light_group(page: &adw::PreferencesPage) -> adw::PreferencesGroup {
    let available = NightLight::get().available;
    let description = format!("Warmer colors to help you sleep{}", if available { "" } else { " (needs gammastep)" });
    let g = w::group(page, Some("Night light"), Some(&description));
    w::switch_row(&g, "Night light", w::config_bool("night_light.enabled"), None, None);
    w::scale_row(&g, "Strength", w::config_number("night_light.temperature"), 2500.0, 6000.0, 100.0, ScaleOptions {
        subtitle: Some("Lower is warmer"),
        format: Some(Box::new(|v| format!("{} K", v as i64))),
        ..Default::default()
    });
    let schedule = w::combo_row(&g, "Schedule", w::config_string("night_light.schedule"),
        &[("manual", "Always on while enabled"), ("hours", "Set hours"), ("sunset", "Sunset to sunrise")], None, None);
    let from = w::entry_row(&g, "Turn on (HH:MM)", w::config_string("night_light.from"));
    let to = w::entry_row(&g, "Turn off (HH:MM)", w::config_string("night_light.to"));
    let lat = w::entry_row(&g, "Latitude", float_text("night_light.latitude"));
    let lon = w::entry_row(&g, "Longitude", float_text("night_light.longitude"));
    let vis = move || {
        let mode = Config::get().string("night_light.schedule");
        from.set_visible(mode == "hours");
        to.set_visible(mode == "hours");
        lat.set_visible(mode == "sunset");
        lon.set_visible(mode == "sunset");
    };
    vis();
    schedule.connect_selected_notify(move |_| vis());
    g
}

// ---- sound ----------------------------------------------------------------------

fn device_rows(g: &adw::PreferencesGroup, class: &'static str, title: &str, icon: &str) -> Rc<dyn Fn()> {
    let audio = Audio::get();
    let combo = adw::ComboRow::new();
    combo.set_use_markup(false);
    combo.set_title(title);
    combo.add_prefix(&gtk::Image::from_icon_name(icon));
    g.add(&combo);
    let vol = w::action_row("Volume", None);
    let sc = gtk::Scale::with_range(gtk::Orientation::Horizontal, 0.0, 100.0, 1.0);
    sc.set_size_request(280, -1);
    sc.set_valign(gtk::Align::Center);
    sc.set_draw_value(true);
    sc.set_value_pos(gtk::PositionType::Left);
    let mute = gtk::ToggleButton::builder().icon_name("audio-volume-muted-symbolic").valign(gtk::Align::Center).tooltip_text("Mute").build();
    mute.add_css_class("flat");
    vol.add_suffix(&mute);
    vol.add_suffix(&sc);
    g.add(&vol);
    let busy = Rc::new(std::cell::Cell::new(false));
    let devices: Rc<RefCell<Vec<Node>>> = Rc::new(RefCell::new(Vec::new()));
    let refresh: Rc<dyn Fn()> = {
        let (combo, vol, sc, mute, busy, devices) = (combo.clone(), vol.clone(), sc.clone(), mute.clone(), busy.clone(), devices.clone());
        Rc::new(move || {
            let audio = Audio::get();
            busy.set(true);
            *devices.borrow_mut() = audio.devices(class);
            let names: Vec<String> = devices.borrow().iter().map(|d| d.description.clone()).collect();
            let refs: Vec<&str> = names.iter().map(String::as_str).collect();
            combo.set_model(Some(&gtk::StringList::new(&refs)));
            let default = audio.default_id(class);
            if let Some(i) = devices.borrow().iter().position(|d| Some(d.id) == default) {
                combo.set_selected(i as u32);
            }
            let n = audio.default(class);
            vol.set_sensitive(n.is_some());
            if let Some(n) = n {
                sc.set_value((n.volume * 100.0).round());
                mute.set_active(n.mute);
            }
            busy.set(false);
        })
    };
    let (b, d) = (busy.clone(), devices.clone());
    combo.connect_selected_notify(move |c| {
        if !b.get() {
            if let Some(n) = d.borrow().get(c.selected() as usize) {
                Audio::get().set_default(n);
            }
        }
    });
    let b = busy.clone();
    sc.connect_value_changed(move |sc| {
        if !b.get() {
            if let Some(id) = Audio::get().default_id(class) {
                Audio::get().set_volume(id, sc.value() / 100.0, None);
            }
        }
    });
    mute.connect_toggled(move |m| {
        if !busy.get() {
            if let Some(id) = Audio::get().default_id(class) {
                Audio::get().set_mute(id, m.is_active());
            }
        }
    });
    let _ = audio;
    refresh
}

pub fn sound() -> adw::PreferencesPage {
    let audio = Audio::get();
    let p = w::page(None, None);
    let out_g = w::group(&p, Some("Output"), None);
    let in_g = w::group(&p, Some("Input"), None);
    let mix_g = w::group(&p, Some("Volume mixer"), Some("Apps playing sound right now"));
    let r_out = device_rows(&out_g, SINK, "Choose where to play sound", "audio-speakers-symbolic");
    let r_in = device_rows(&in_g, SOURCE, "Choose a device for speaking or recording", "audio-input-microphone-symbolic");
    let mix_rows: Rc<RefCell<Vec<adw::ActionRow>>> = Rc::new(RefCell::new(Vec::new()));
    let refresh_mixer = {
        let (mix_g, mix_rows) = (mix_g.clone(), mix_rows.clone());
        move || {
            for r in mix_rows.borrow_mut().drain(..) {
                mix_g.remove(&r);
            }
            let streams = Audio::get().streams();
            mix_g.set_visible(!streams.is_empty());
            for s in streams {
                let r = w::action_row(if s.app_name.is_empty() { "App" } else { &s.app_name }, None);
                let key = if s.icon.is_empty() { s.app_name.clone() } else { s.icon.clone() };
                let icon = gtk::Image::from_gicon(&apps::icon_for(Apps::get().for_app_id(&key).as_ref(), Some(if s.icon.is_empty() { "audio-x-generic" } else { &s.icon })));
                icon.set_pixel_size(24);
                r.add_prefix(&icon);
                let sc = gtk::Scale::with_range(gtk::Orientation::Horizontal, 0.0, 100.0, 1.0);
                sc.set_size_request(280, -1);
                sc.set_valign(gtk::Align::Center);
                sc.set_value((s.volume * 100.0).round());
                let id = s.id;
                sc.connect_value_changed(move |w| Audio::get().set_volume(id, w.value() / 100.0, None));
                r.add_suffix(&sc);
                mix_g.add(&r);
                mix_rows.borrow_mut().push(r);
            }
        }
    };
    let last: RefCell<Option<(Vec<u32>, Option<u32>, Option<u32>)>> = RefCell::new(None);
    let on_change = Rc::new(move || {
        let audio = Audio::get();
        let mut ids: Vec<u32> = audio.nodes().iter().map(|n| n.id).collect();
        ids.sort_unstable();
        let key = (ids, audio.default_id(SINK), audio.default_id(SOURCE));
        r_out();
        r_in();
        if last.borrow().as_ref() != Some(&key) {
            *last.borrow_mut() = Some(key);
            refresh_mixer();
        }
    });
    let oc = on_change.clone();
    let page = p.downgrade();
    let id = audio.changed.connect(move |_| {
        if page.upgrade().is_some() {
            oc();
        }
    });
    p.connect_destroy(move |_| Audio::get().changed.disconnect(id));
    on_change();
    if !audio.ready() {
        out_g.set_description(Some("Connecting to PipeWire…"));
    }
    p
}

// ---- notifications -------------------------------------------------------------

pub fn notifications() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, None, None);
    w::switch_row(&g, "Notifications", w::config_bool("notifications.enabled"), Some("Get notifications from apps and other senders"), None);
    w::switch_row(&g, "Do not disturb", w::config_bool("notifications.dnd"), Some("Notifications go straight to the notification center"), None);
    w::combo_row(&g, "Show banners for", w::config_choice("notifications.banner_seconds"),
        &[("4", "4 seconds"), ("6", "6 seconds"), ("10", "10 seconds"), ("20", "20 seconds")], None, None);
    let g2 = w::group(&p, Some("Muted apps"), Some("Banners from these apps are not shown"));
    let rows: Rc<RefCell<Vec<gtk::Widget>>> = Rc::new(RefCell::new(Vec::new()));
    let refresh = {
        let (g2, rows) = (g2.clone(), rows.clone());
        Rc::new(move || {
            for r in rows.borrow_mut().drain(..) {
                g2.remove(&r);
            }
            for app in Config::get().strings("notifications.muted_apps") {
                let r = w::action_row(&app, None);
                let b = gtk::Button::builder().icon_name("list-remove-symbolic").valign(gtk::Align::Center).build();
                b.add_css_class("flat");
                b.connect_clicked(move |_| {
                    let rest: Vec<String> = Config::get().strings("notifications.muted_apps").into_iter().filter(|x| *x != app).collect();
                    Config::get().set("notifications.muted_apps", rest);
                });
                r.add_suffix(&b);
                g2.add(&r);
                rows.borrow_mut().push(r.upcast());
            }
            let add = adw::EntryRow::builder().title("Mute an app (name as shown on its notifications)").show_apply_button(true).build();
            add.set_use_markup(false);
            add.connect_apply(|r| {
                let text = r.text().to_string();
                if !text.is_empty() {
                    let mut list = Config::get().strings("notifications.muted_apps");
                    list.push(text);
                    Config::get().set("notifications.muted_apps", list);
                }
            });
            g2.add(&add);
            rows.borrow_mut().push(add.upcast());
        })
    };
    let r = refresh.clone();
    let page = p.downgrade();
    Config::get().connect_changed(move |k| {
        if k == "notifications.muted_apps" && page.upgrade().is_some() {
            r();
        }
    });
    refresh();
    p
}

// ---- power -------------------------------------------------------------------

pub fn power() -> adw::PreferencesPage {
    let pw = Power::get();
    let p = w::page(None, None);
    if pw.has_battery() {
        let g = w::group(&p, Some("Battery"), None);
        let status = if !pw.time_text().is_empty() {
            pw.time_text()
        } else if pw.state() == 4 {
            "Fully charged".into()
        } else if pw.charging() {
            "Charging".into()
        } else {
            "On battery".into()
        };
        let row = w::action_row(&format!("{}%", pw.percentage().round()), Some(&status));
        let icon = gtk::Image::from_icon_name(&pw.icon());
        icon.set_pixel_size(32);
        row.add_prefix(&icon);
        let level = gtk::LevelBar::builder().min_value(0.0).max_value(100.0).value(pw.percentage()).valign(gtk::Align::Center).build();
        level.set_size_request(200, -1);
        row.add_suffix(&level);
        g.add(&row);
    }
    if pw.profile().is_some() {
        let g = w::group(&p, Some("Power mode"), Some("Optimize your device based on power use and performance"));
        let options: Vec<(String, String)> = pw
            .available_profiles()
            .into_iter()
            .map(|x| {
                let label = match x.as_str() {
                    "power-saver" => "Best power efficiency".to_owned(),
                    "balanced" => "Balanced".to_owned(),
                    "performance" => "Best performance".to_owned(),
                    other => other.to_owned(),
                };
                (x, label)
            })
            .collect();
        let binding = Binding::new(|| Power::get().profile(), |v: String| {
            Power::get().set_profile(&v);
            Ok(())
        });
        w::combo_row_owned(&g, "Power mode", binding, options, None, None);
    }
    let g = w::group(&p, Some("Screen and sleep"), None);
    w::combo_row(&g, "Turn off my screen after", w::config_choice("power.screen_off_after"), TIMEOUTS, None, None);
    w::combo_row(&g, "Lock after", w::config_choice("power.lock_after"), TIMEOUTS, None, None);
    let sleep = if pw.has_battery() { "Put my device to sleep after (plugged in)" } else { "Put my device to sleep after" };
    w::combo_row(&g, sleep, w::config_choice("power.suspend_after"), TIMEOUTS, None, None);
    if pw.has_battery() {
        w::combo_row(&g, "Put my device to sleep after (on battery)", w::config_choice("power.suspend_after_battery"), TIMEOUTS, None, None);
    }
    w::switch_row(&g, "Lock the screen when the device goes to sleep", w::config_bool("power.lock_on_suspend"), None, None);
    w::group(&p, Some("Lid and power button"), Some("These are handled by systemd-logind (HandleLidSwitch / HandlePowerKey in /etc/systemd/logind.conf)."));
    p
}

// ---- multitasking ---------------------------------------------------------------

fn overview_controls(p: &adw::PreferencesPage) -> adw::PreferencesGroup {
    let g = w::group(p, Some("Task view"), Some("Show windows side by side with Super+Tab or a touchpad swipe"));
    w::switch_row(&g, "Enable Task view", w::ini_bool("overview/enabled", true), None, None);
    w::switch_row(&g, "Include minimized windows", w::ini_bool("overview/include_minimized", true), None, None);
    w::switch_row(&g, "Middle-click a window to close it", w::ini_bool("overview/middle_click_close", true), None, None);
    w::spin_row(&g, "Fingers for touchpad swipes", w::ini_number("overview/fingers", 3.0, true), 2.0, 5.0, 1.0, None);
    w::switch_row(&g, "Swipe down to open Task view", w::ini_bool("overview/invert", false), Some("By default, swipe up to open and down to close"), None);
    w::switch_row(&g, "Swipe horizontally to switch desktops", w::ini_bool("overview/workspace_swipe", true), None, None);
    g
}

pub fn multitasking() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let switcher = w::group(&p, Some("Alt+Tab"), Some("Labwc's native window switcher and previews."));
    w::combo_row(&switcher, "Show windows as", w::ini_string("labwc/switcher_style", "classic"),
        &[("thumbnail", "Compact preview grid"), ("classic", "Icon and title list")], None, None);
    w::group(&p, Some("Labwc window management"), Some(
        "Native Super+arrow snapping and Super+Ctrl+arrow desktop bindings are active. \
         Configure native behavior in the labwc rc.xml profile."));
    let controls: Rc<RefCell<Option<adw::PreferencesGroup>>> = Rc::new(RefCell::new(None));
    let unavailable = w::group(&p, Some("Task view unavailable"), Some("The running compositor has not advertised WFDE overview support."));
    let update = {
        let (page, controls, unavailable) = (p.downgrade(), controls.clone(), unavailable.clone());
        Rc::new(move || {
            let Some(page) = page.upgrade() else { return };
            let ipc = Labwc::get();
            let supported = ipc.supports("overview");
            let enabled = ipc.supports("taskview");
            if let Some(old) = controls.borrow_mut().take() {
                page.remove(&old);
            }
            let g = if supported { overview_controls(&page) } else { w::group(&page, Some("Task view"), None) };
            g.set_visible(supported);
            g.set_description(Some(if enabled { "Super+W / Super+Tab or touchpad swipe" } else { "Enable Task view to use overview shortcuts and gestures." }));
            *controls.borrow_mut() = Some(g);
            unavailable.set_visible(!supported);
        })
    };
    update();
    let u = update.clone();
    let id = Labwc::get().connect_capabilities_changed(move || u());
    p.connect_destroy(move |_| Labwc::get().disconnect_handler(id));
    p
}

// ---- about ------------------------------------------------------------------------

fn os_release() -> Vec<(String, String)> {
    for path in ["/etc/os-release", "/usr/lib/os-release"] {
        if let Ok(text) = std::fs::read_to_string(path) {
            return text.lines().filter_map(|l| l.trim().split_once('=').map(|(k, v)| (k.to_owned(), v.trim_matches('"').to_owned()))).collect();
        }
    }
    Vec::new()
}

fn cpu() -> String {
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1);
    std::fs::read_to_string("/proc/cpuinfo")
        .ok()
        .and_then(|t| t.lines().find(|l| l.starts_with("model name")).and_then(|l| l.split_once(':')).map(|(_, v)| v.split_whitespace().collect::<Vec<_>>().join(" ")))
        .map(|m| format!("{m} ({threads} threads)"))
        .unwrap_or_else(|| "Unknown".into())
}

fn ram() -> String {
    std::fs::read_to_string("/proc/meminfo")
        .ok()
        .and_then(|t| t.lines().next().and_then(|l| l.split_whitespace().nth(1)).and_then(|kb| kb.parse::<f64>().ok()))
        .map(|kb| format!("{:.1} GB", kb / 1024.0 / 1024.0))
        .unwrap_or_else(|| "Unknown".into())
}

fn gpus() -> Vec<String> {
    let Ok(out) = std::process::Command::new("lspci").output() else { return Vec::new() };
    String::from_utf8_lossy(&out.stdout)
        .lines()
        .filter(|l| l.contains("VGA compatible") || l.contains("3D controller") || l.contains("Display controller"))
        .map(|l| l.split_once(": ").map(|(_, r)| r).unwrap_or(l).replace(" (rev ", " (").trim().to_owned())
        .collect()
}

fn kernel() -> String {
    std::fs::read_to_string("/proc/sys/kernel/osrelease").map(|s| s.trim().to_owned()).unwrap_or_default()
}

fn machine() -> String {
    std::env::consts::ARCH.to_owned()
}

pub fn about() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, Some("Device specifications"), None);
    let host = glib::host_name().to_string();
    let name_row = adw::EntryRow::builder().title("Device name").show_apply_button(true).text(&host).build();
    name_row.set_use_markup(false);
    let (h, page) = (host.clone(), p.downgrade());
    name_row.connect_apply(move |r| {
        let new = r.text().trim().to_owned();
        if new.is_empty() || new == h {
            return;
        }
        let Ok(bus) = gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE) else { return };
        let static_name: String = new.chars().map(|c| if c.is_ascii_alphanumeric() || c == '-' { c } else { '-' }).take(63).collect();
        for (method, value) in [("SetPrettyHostname", new.clone()), ("SetStaticHostname", static_name)] {
            bus.call(Some("org.freedesktop.hostname1"), "/org/freedesktop/hostname1", "org.freedesktop.hostname1", method,
                Some(&(value, true).to_variant()), None, gio::DBusCallFlags::ALLOW_INTERACTIVE_AUTHORIZATION, -1, gio::Cancellable::NONE, |_| {});
        }
        if let Some(p) = page.upgrade() {
            w::toast(&p, "Device renamed. Some apps notice after you sign in again.");
        }
    });
    g.add(&name_row);
    let (cpu, ram, gpus) = (cpu(), ram(), gpus());
    w::info_row(&g, "Processor", &cpu);
    w::info_row(&g, "Installed RAM", &ram);
    for (i, gpu) in gpus.iter().enumerate() {
        w::info_row(&g, &if i == 0 { "Graphics".to_owned() } else { format!("Graphics {}", i + 1) }, gpu);
    }
    w::info_row(&g, "System type", &machine());
    let osr = os_release();
    let pretty = osr.iter().find(|(k, _)| k == "PRETTY_NAME").map(|(_, v)| v.clone()).unwrap_or_else(|| "Linux".into());
    let g2 = w::group(&p, Some("Software specifications"), None);
    w::info_row(&g2, "Operating system", &pretty);
    w::info_row(&g2, "Kernel", &kernel());
    w::info_row(&g2, "Desktop", &format!("wfde {}", wfde_common::VERSION));
    w::info_row(&g2, "Compositor", "labwc");
    w::info_row(&g2, "Session", &std::env::var("XDG_SESSION_TYPE").unwrap_or_else(|_| "wayland".into()));
    let copy = gtk::Button::builder().label("Copy").valign(gtk::Align::Center).build();
    let page = p.downgrade();
    copy.connect_clicked(move |_| {
        let mut lines = vec![format!("Device name: {host}"), format!("Processor: {cpu}"), format!("RAM: {ram}")];
        lines.extend(gpus.iter().map(|g| format!("Graphics: {g}")));
        lines.extend([format!("OS: {pretty}"), format!("Kernel: {}", kernel()), format!("Desktop: wfde {}", wfde_common::VERSION)]);
        if let Some(p) = page.upgrade() {
            gdk::prelude::DisplayExt::clipboard(&WidgetExt::display(&p)).set_text(&lines.join("\n"));
            w::toast(&p, "Copied");
        }
    });
    g.set_header_suffix(Some(&copy));
    p
}
