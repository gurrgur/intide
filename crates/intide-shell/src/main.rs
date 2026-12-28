//! intide-shell: taskbars, flyouts, notifications, tray, OSD.

mod clock;
mod dbusmenu;
mod desktop;
mod idle;
mod keyboard;
mod menus;
mod notifications;
mod osd;
mod previews;
mod quicksettings;
mod startmenu;
mod surface;
mod taskbar;
mod tasks;
mod tray;
mod windows;

use std::cell::{Cell, RefCell};
use std::os::unix::process::CommandExt;
use std::rc::{Rc, Weak};
use std::time::Duration;

use adw::prelude::*;
use gtk::{gdk, gio, glib};
use intide_common::apps::{launch_preferred, open_uri, spawn};
use intide_common::config::Config;
use intide_common::ipc::Labwc;
use intide_common::labwc_config::LabwcConfig;
use intide_common::{paths, qt_theme, session_styles, theme};
use intide_services::audio::{Audio, SINK, SOURCE, volume_icon};
use intide_services::bluetooth::{AgentRequest, Bluetooth};
use intide_services::brightness::Brightness;
use intide_services::caffeine::Caffeine;
use intide_services::media::Media;
use intide_services::nightlight::NightLight;
use intide_services::power;

use crate::clock::CalendarFlyout;
use crate::desktop::Desktop;
use crate::idle::Idle;
use crate::keyboard::TouchKeyboard;
use crate::menus::{PowerMenu, PowerMenuHooks, RunDialog};
use crate::notifications::Banners;
use crate::osd::Osd;
use crate::quicksettings::QuickSettings;
use crate::startmenu::StartMenu;
use crate::surface::{FlyoutManager, Side};
use crate::taskbar::{Taskbar, TaskbarHooks, alignment_side};
use crate::windows::WindowTracker;

const DBUS_XML: &str = r#"
<node><interface name="org.intide.Shell">
  <method name="Action"><arg type="s" name="name" direction="in"/></method>
  <method name="ShowOSD"><arg type="s" name="icon" direction="in"/><arg type="d" name="value" direction="in"/></method>
</interface></node>
"#;

const LAYER_SHELL_LIBS: &[&str] = &[
    "/usr/lib/libgtk4-layer-shell.so.0", "/usr/lib64/libgtk4-layer-shell.so.0",
    "/usr/lib/x86_64-linux-gnu/libgtk4-layer-shell.so.0", "/usr/lib/libgtk4-layer-shell.so",
];

struct Shell {
    app: adw::Application,
    taskbars: RefCell<Vec<Rc<Taskbar>>>,
    desktops: RefCell<Vec<Rc<Desktop>>>,
    start: RefCell<Option<Rc<StartMenu>>>,
    quick: RefCell<Option<Rc<QuickSettings>>>,
    calendar: RefCell<Option<Rc<CalendarFlyout>>>,
    run: RefCell<Option<Rc<RunDialog>>>,
    power_menu: RefCell<Option<Rc<PowerMenu>>>,
    osd: RefCell<Option<Rc<Osd>>>,
    banners: RefCell<Option<Rc<Banners>>>,
    caffeine: Rc<Caffeine>,
    idle: RefCell<Option<Rc<Idle>>>,
    touch_keyboard: RefCell<Option<Rc<TouchKeyboard>>>,
    palette: gtk::CssProvider,
    backdrop_pending: Cell<bool>,
    bt_dialog: RefCell<Option<adw::AlertDialog>>,
    _keep: RefCell<Vec<Box<dyn std::any::Any>>>,
    overview_initialized: Cell<bool>,
    reconnect_delay: Cell<u32>,
    weak: RefCell<Weak<Shell>>,
}

impl Shell {
    fn new(app: &adw::Application) -> Rc<Shell> {
        let shell = Rc::new(Shell {
            app: app.clone(),
            taskbars: RefCell::new(Vec::new()),
            desktops: RefCell::new(Vec::new()),
            start: RefCell::new(None),
            quick: RefCell::new(None),
            calendar: RefCell::new(None),
            run: RefCell::new(None),
            power_menu: RefCell::new(None),
            osd: RefCell::new(None),
            banners: RefCell::new(None),
            caffeine: Caffeine::new(Some(Config::get())),
            idle: RefCell::new(None),
            touch_keyboard: RefCell::new(None),
            palette: gtk::CssProvider::new(),
            backdrop_pending: Cell::new(false),
            bt_dialog: RefCell::new(None),
            _keep: RefCell::new(Vec::new()),
            overview_initialized: Cell::new(false),
            reconnect_delay: Cell::new(2),
            weak: RefCell::new(Weak::new()),
        });
        *shell.weak.borrow_mut() = Rc::downgrade(&shell);
        shell.setup();
        shell
    }

    fn weak(&self) -> Weak<Shell> {
        self.weak.borrow().clone()
    }

    fn setup(self: &Rc<Self>) {
        intide_common::apps::set_launch_context_factory(Box::new(|| {
            gdk::Display::default().map(|d| d.app_launch_context().upcast())
        }));
        WindowTracker::get();
        self.load_css();
        let w = self.weak();
        let caffeine = self.caffeine.clone();
        self.app.connect_shutdown(move |_| {
            if let Some(s) = w.upgrade() {
                if let Some(i) = s.idle.borrow().as_ref() {
                    i.stop();
                }
            }
            caffeine.close();
        });

        let w = self.weak();
        let pin_get: Rc<dyn Fn(&str) -> bool> = Rc::new(|id| Config::get().strings("pinned").iter().any(|p| p == id));
        let pin_set: Rc<dyn Fn(&str, bool)> = Rc::new(|id, on| {
            let mut pinned: Vec<String> = Config::get().strings("pinned").into_iter().filter(|p| p != id).collect();
            if on {
                pinned.push(id.to_owned());
            }
            Config::get().set("pinned", pinned);
        });
        *self.start.borrow_mut() = Some(StartMenu::new((pin_get, pin_set)));
        *self.quick.borrow_mut() = Some(QuickSettings::new(self.caffeine.clone()));
        *self.calendar.borrow_mut() = Some(CalendarFlyout::new());
        *self.run.borrow_mut() = Some(RunDialog::new());
        let (w1, w2, w3) = (w.clone(), w.clone(), w.clone());
        *self.power_menu.borrow_mut() = Some(PowerMenu::new(PowerMenuHooks {
            open_search: Box::new(move || {
                if let Some(s) = w1.upgrade() {
                    s.open_search();
                }
            }),
            open_run: Box::new(move || {
                if let Some(s) = w2.upgrade() {
                    s.open_run();
                }
            }),
            show_desktop: Box::new(move || {
                if let Some(s) = w3.upgrade() {
                    s.show_desktop();
                }
            }),
        }));
        if let Some(banners) = Banners::new(&self.app) {
            let w = self.weak();
            *banners.suppress.borrow_mut() = Box::new(move || {
                // No banners over fullscreen apps or while the notification center is open.
                let Some(s) = w.upgrade() else { return false };
                if s.calendar.borrow().as_ref().is_some_and(|c| c.flyout.is_open()) {
                    return true;
                }
                WindowTracker::get().active().is_some_and(|w| w.fullscreen)
            });
            *self.banners.borrow_mut() = Some(banners);
        }
        *self.osd.borrow_mut() = Some(Osd::new(&self.app));
        self.caffeine.restore();

        if let Some(display) = gdk::Display::default() {
            let monitors = display.monitors();
            let w = self.weak();
            monitors.connect_items_changed(move |_, _, _, _| {
                let w = w.clone();
                glib::timeout_add_local_once(Duration::from_millis(200), move || {
                    if let Some(s) = w.upgrade() {
                        s.sync_monitors();
                    }
                });
            });
        }
        self.sync_monitors();

        NightLight::get().apply();
        self._keep.borrow_mut().push(Box::new(theme::TitleFontSync::new()));
        *self.idle.borrow_mut() = Some(Idle::new());
        // Listening for taps on text fields needs the keyboard's connection.
        if Config::get().bool("touch_keyboard.show_on_tap") {
            self.touch_keyboard();
        }
        let w = self.weak();
        Bluetooth::get().agent_request.connect(move |r| {
            if let Some(s) = w.upgrade() {
                s.bt_agent(r);
            }
        });
        self.register_dbus();
        self.watch_overview();
        // Theme integration is optional; initialize it after the shell starts.
        let w = self.weak();
        glib::idle_add_local_once(move || {
            if let Some(s) = w.upgrade() {
                s._keep.borrow_mut().push(Box::new(qt_theme::Sync::new()));
                s._keep.borrow_mut().push(Box::new(session_styles::Watch::new()));
            }
        });
    }

    /// Install overview shortcuts once negotiated; recover from helper restarts.
    fn watch_overview(self: &Rc<Self>) {
        let ipc = Labwc::get();
        let w = self.weak();
        ipc.connect_capabilities_changed(move || {
            let Some(s) = w.upgrade() else { return };
            if !s.overview_initialized.get() && Labwc::get().supports("overview") {
                s.overview_initialized.set(true);
                match LabwcConfig::open() {
                    Ok(mut c) => {
                        c.initialize_overview();
                        if let Err(e) = c.save() {
                            eprintln!("intide: overview defaults: {e}");
                        }
                    }
                    Err(e) => eprintln!("intide: overview defaults: {e}"),
                }
            }
        });
        let w = self.weak();
        ipc.connect_disconnected(move || {
            if let Some(s) = w.upgrade() {
                s.schedule_reconnect();
            }
        });
        // Trigger negotiation now.
        ipc.supports("overview");
    }

    /// A failed handshake backs off to 30 seconds.
    fn schedule_reconnect(&self) {
        let w = self.weak();
        glib::timeout_add_seconds_local_once(self.reconnect_delay.get(), move || {
            let Some(s) = w.upgrade() else { return };
            if std::env::var_os("WAYLAND_DISPLAY").is_none() {
                return;
            }
            match Labwc::get().reconnect() {
                Ok(()) => s.reconnect_delay.set(2),
                Err(_) => {
                    s.reconnect_delay.set((s.reconnect_delay.get() * 2).min(30));
                    s.schedule_reconnect();
                }
            }
        });
    }

    // ---- css -----------------------------------------------------------

    fn load_css(&self) {
        let Some(display) = gdk::Display::default() else { return };
        gtk::IconTheme::for_display(&display).add_search_path(paths::data_path("icons"));
        let css = gtk::CssProvider::new();
        css.load_from_path(paths::data_path("shell.css"));
        gtk::style_context_add_provider_for_display(&display, &css, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION);
        gtk::style_context_add_provider_for_display(&display, &self.palette, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION);
        self._keep.borrow_mut().push(Box::new(css));
        let w = self.weak();
        adw::StyleManager::default().connect_dark_notify(move |_| {
            if let Some(s) = w.upgrade() {
                s.apply_palette();
                s.queue_overview_backdrop();
            }
        });
        let w = self.weak();
        Config::get().connect_changed(move |k| {
            let Some(s) = w.upgrade() else { return };
            match k {
                "appearance.transparency" => s.apply_palette(),
                "appearance.dark_shell" => s.apply_color_scheme(),
                "touch_keyboard.show_on_tap" if Config::get().bool(k) => {
                    s.touch_keyboard();
                }
                _ => {}
            }
        });
        self.apply_color_scheme();
        self.apply_palette();
        self.queue_overview_backdrop();
    }

    /// "Dark taskbar" option: force the whole shell dark, so libadwaita
    /// widgets in flyouts match too.
    fn apply_color_scheme(&self) {
        adw::StyleManager::default().set_color_scheme(if Config::get().bool("appearance.dark_shell") {
            adw::ColorScheme::ForceDark
        } else {
            adw::ColorScheme::Default
        });
    }

    fn apply_palette(&self) {
        let dark = adw::StyleManager::default().is_dark();
        let name = if dark { "shell-dark.css" } else { "shell-light.css" };
        let gray = theme::taskbar_gray(dark);
        let mut css = std::fs::read_to_string(paths::data_path(name)).unwrap_or_default();
        css.push_str(&format!("\nwindow.intide-surface {{ --intide-taskbar-bg: rgba({gray}, {gray}, {gray}, var(--intide-alpha, 0.86)); }}"));
        if !Config::get().bool("appearance.transparency") {
            css.push_str("\n.intide-surface { --intide-alpha: 1; }");
        }
        self.palette.load_from_string(&css);
    }

    fn queue_overview_backdrop(&self) {
        if self.backdrop_pending.replace(true) {
            return;
        }
        // Let the initiating Settings process finish its window theme update.
        let weak = self.weak();
        glib::timeout_add_local_once(Duration::from_millis(150), move || {
            let Some(shell) = weak.upgrade() else { return };
            shell.backdrop_pending.set(false);
            let dark = adw::StyleManager::default().is_dark();
            if let Err(e) = theme::sync_overview_backdrop(dark) {
                eprintln!("intide: cannot update overview backdrop: {e}");
            }
        });
    }

    // ---- monitors --------------------------------------------------------

    fn sync_monitors(self: &Rc<Self>) {
        let Some(display) = gdk::Display::default() else { return };
        let monitors = display.monitors();
        let current: Vec<gdk::Monitor> = (0..monitors.n_items()).filter_map(|i| monitors.item(i).and_downcast::<gdk::Monitor>()).collect();
        let gone: Vec<Rc<Taskbar>> = self.taskbars.borrow().iter().filter(|t| !current.contains(&t.monitor)).cloned().collect();
        for t in gone {
            FlyoutManager::forget_monitor(&t.monitor);
            t.destroy();
            self.taskbars.borrow_mut().retain(|x| !Rc::ptr_eq(x, &t));
        }
        self.desktops.borrow_mut().retain(|d| {
            let keep = d.window.monitor_for_layer().is_some_and(|m| current.contains(&m));
            if !keep {
                d.window.destroy();
            }
            keep
        });
        for m in &current {
            if self.taskbars.borrow().iter().any(|t| &t.monitor == m) {
                continue;
            }
            self.desktops.borrow_mut().push(Desktop::new(&self.app, m));
            self.taskbars.borrow_mut().push(Taskbar::new(&self.app, m, self.taskbar_hooks()));
        }
    }

    fn taskbar_hooks(&self) -> Rc<TaskbarHooks> {
        let w = self.weak();
        let make = |f: fn(&Shell, Option<&gdk::Monitor>)| -> Box<dyn Fn(&gdk::Monitor)> {
            let w = w.clone();
            Box::new(move |m| {
                if let Some(s) = w.upgrade() {
                    f(&s, Some(m));
                }
            })
        };
        let w2 = w.clone();
        let w3 = w.clone();
        Rc::new(TaskbarHooks {
            toggle_start: make(Shell::toggle_start),
            toggle_power_menu: make(Shell::toggle_power_menu),
            toggle_quick_settings: make(Shell::toggle_quick_settings),
            toggle_calendar: make(Shell::toggle_calendar),
            toggle_touch_keyboard: make(Shell::toggle_touch_keyboard),
            context_menu: Box::new(move |tb, x, y| {
                if let Some(s) = w2.upgrade() {
                    s.taskbar_menu(tb, x, y);
                }
            }),
            triggers: Box::new(move || {
                let Some(s) = w3.upgrade() else { return [None, None, None, None] };
                let start = s.start.borrow().as_ref().map(|f| f.flyout.clone());
                let quick = s.quick.borrow().as_ref().map(|f| f.flyout.clone());
                let calendar = s.calendar.borrow().as_ref().map(|f| f.flyout.clone());
                let power = s.power_menu.borrow().as_ref().map(|f| f.flyout.clone());
                [start, quick, calendar, power]
            }),
        })
    }

    /// The focused output is unknown to the labwc backend: the first monitor.
    fn focused_monitor(&self) -> Option<gdk::Monitor> {
        self.taskbars.borrow().first().map(|t| t.monitor.clone())
    }

    // ---- flyouts ---------------------------------------------------------

    fn monitor_or_focused(&self, m: Option<&gdk::Monitor>) -> Option<gdk::Monitor> {
        m.cloned().or_else(|| self.focused_monitor())
    }

    fn toggle_start(&self, m: Option<&gdk::Monitor>) {
        if let (Some(m), Some(s)) = (self.monitor_or_focused(m), self.start.borrow().clone()) {
            s.flyout.toggle(Some(&m), Some(alignment_side(&m)), None);
        }
    }

    fn open_search(&self) {
        if let (Some(m), Some(s)) = (self.focused_monitor(), self.start.borrow().clone()) {
            s.open_search(&m, alignment_side(&m));
        }
    }

    fn toggle_quick_settings(&self, m: Option<&gdk::Monitor>) {
        if let (Some(m), Some(q)) = (self.monitor_or_focused(m), self.quick.borrow().clone()) {
            q.flyout.toggle(Some(&m), None, None);
        }
    }

    fn toggle_calendar(&self, m: Option<&gdk::Monitor>) {
        if let (Some(m), Some(c)) = (self.monitor_or_focused(m), self.calendar.borrow().clone()) {
            c.flyout.toggle(Some(&m), None, None);
        }
    }

    /// The touch keyboard, created on first use: it opens its own Wayland connection.
    fn touch_keyboard(&self) -> Option<Rc<TouchKeyboard>> {
        if self.touch_keyboard.borrow().is_none() {
            *self.touch_keyboard.borrow_mut() = TouchKeyboard::new(&self.app);
        }
        self.touch_keyboard.borrow().clone()
    }

    fn toggle_touch_keyboard(&self, m: Option<&gdk::Monitor>) {
        if let (Some(m), Some(k)) = (self.monitor_or_focused(m), self.touch_keyboard()) {
            k.toggle(&m);
        }
    }

    fn toggle_power_menu(&self, m: Option<&gdk::Monitor>) {
        if let (Some(m), Some(p)) = (self.monitor_or_focused(m), self.power_menu.borrow().clone()) {
            p.flyout.toggle(Some(&m), Some(alignment_side(&m)), None);
        }
    }

    fn open_run(&self) {
        if let (Some(m), Some(r)) = (self.focused_monitor(), self.run.borrow().clone()) {
            r.flyout.popup(&m, Some(Side::Left), None);
        }
    }

    fn show_desktop(&self) {
        let ipc = Labwc::get();
        if ipc.supports("show-desktop") {
            ipc.try_call("intide/show-desktop", serde_json::json!({}), serde_json::Value::Null);
        }
    }

    fn taskbar_menu(&self, taskbar: &Taskbar, x: f64, y: f64) {
        let menu = gio::Menu::new();
        menu.append(Some("System monitor"), Some("tb.taskmgr"));
        menu.append(Some("Taskbar settings"), Some("tb.settings"));
        let group = gio::SimpleActionGroup::new();
        let taskmgr = gio::SimpleAction::new("taskmgr", None);
        taskmgr.connect_activate(|_, _| {
            launch_preferred("task_manager", &[]);
        });
        let settings = gio::SimpleAction::new("settings", None);
        settings.connect_activate(|_, _| {
            spawn(&["intide-settings", "taskbar"], None);
        });
        group.add_action(&taskmgr);
        group.add_action(&settings);
        taskbar.window.insert_action_group("tb", Some(&group));
        let pop = gtk::PopoverMenu::from_model(Some(&menu));
        pop.set_has_arrow(false);
        pop.add_css_class("intide-menu");
        pop.set_parent(&taskbar.bar);
        pop.set_pointing_to(Some(&gdk::Rectangle::new(x as i32, y as i32, 1, 1)));
        pop.set_position(gtk::PositionType::Top);
        pop.connect_closed(|p| {
            let p = p.clone();
            glib::idle_add_local_once(move || {
                if p.parent().is_some() {
                    p.unparent();
                }
            });
        });
        pop.popup();
    }

    // ---- actions (key bindings, intide-ctl) ----------------------------------

    fn action(self: &Rc<Self>, name: &str) {
        let name = name.replace('_', "-");
        let audio = Audio::get();
        match name.as_str() {
            "start-menu" => self.toggle_start(None),
            "search" => self.open_search(),
            "quick-settings" => self.toggle_quick_settings(None),
            "notification-center" => self.toggle_calendar(None),
            "touch-keyboard" => self.toggle_touch_keyboard(None),
            "settings" => {
                spawn(&["intide-settings"], None);
            }
            "run" => self.open_run(),
            "power-menu" => self.toggle_power_menu(None),
            "lock" => power::lock(),
            "lock-ready" => {
                if let Some(i) = self.idle.borrow().as_ref() {
                    i.lock_ready();
                }
            }
            "lock-released" => {
                if let Some(i) = self.idle.borrow().as_ref() {
                    i.lock_released();
                }
            }
            "logout" => {
                if let Err(e) = power::logout() {
                    eprintln!("intide: logout: {e}");
                }
            }
            "volume-up" | "volume-down" => {
                let delta = if name == "volume-up" { 0.05 } else { -0.05 };
                audio.step_default(delta, SINK);
                if let Some(n) = audio.default(SINK) {
                    let v = (n.volume + delta).clamp(0.0, 1.0);
                    self.osd(if v > 0.0 { volume_icon(Some(&n)) } else { "audio-volume-muted-symbolic" }, v);
                }
            }
            "volume-mute" => {
                audio.toggle_mute(SINK);
                if let Some(n) = audio.default(SINK) {
                    // The node still shows the old state: the toggle result is its inverse.
                    if n.mute { self.osd(volume_icon(Some(&n)), n.volume) } else { self.osd("audio-volume-muted-symbolic", 0.0) }
                }
            }
            "mic-mute" => {
                audio.toggle_mute(SOURCE);
                if let Some(n) = audio.default(SOURCE) {
                    if n.mute { self.osd("audio-input-microphone-symbolic", n.volume) } else { self.osd("microphone-disabled-symbolic", 0.0) }
                }
            }
            "brightness-up" | "brightness-down" => {
                let b = Brightness::get();
                if b.available() {
                    b.step(if name == "brightness-up" { 0.05 } else { -0.05 });
                    self.osd("display-brightness-symbolic", b.value());
                }
            }
            "media-play-pause" => Media::get().play_pause(),
            "media-next" => Media::get().next(),
            "media-previous" => Media::get().previous(),
            "show-desktop" => self.show_desktop(),
            "terminal" => {
                launch_preferred("terminal", &[]);
            }
            "task-manager" => {
                launch_preferred("task_manager", &[]);
            }
            "file-manager" => {
                if !launch_preferred("file_manager", &[]) {
                    open_uri(&gio::File::for_path(paths::home()).uri());
                }
            }
            "close-flyouts" => FlyoutManager::close_current(),
            other => eprintln!("intide: unknown action {other}"),
        }
    }

    fn osd(&self, icon: &str, value: f64) {
        let monitor = self.focused_monitor();
        if let Some(o) = self.osd.borrow().as_ref() {
            o.show_value(icon, value, monitor.as_ref());
        }
    }

    fn register_dbus(&self) {
        let Some(conn) = self.app.dbus_connection() else { return };
        let info = gio::DBusNodeInfo::for_xml(DBUS_XML).expect("shell interface");
        let iface = info.interfaces()[0].clone();
        let w = self.weak();
        let reg = conn
            .register_object("/org/intide/Shell", &iface)
            .method_call(move |_, _, _, _, method, params, inv| {
                if let Some(s) = w.upgrade() {
                    match method {
                        "Action" => {
                            if let Some(name) = params.child_value(0).get::<String>() {
                                s.action(&name);
                            }
                        }
                        "ShowOSD" => {
                            if let Some((icon, value)) = params.get::<(String, f64)>() {
                                s.osd(&icon, value);
                            }
                        }
                        _ => {}
                    }
                }
                inv.return_value(None);
            })
            .build();
        match reg {
            Ok(id) => self._keep.borrow_mut().push(Box::new(id)),
            Err(e) => eprintln!("intide-shell: D-Bus interface: {}", e.message()),
        }
    }

    // ---- bluetooth pairing prompts ------------------------------------------

    fn bt_agent(&self, r: &AgentRequest) {
        if r.kind == "cancel" {
            if let Some(d) = self.bt_dialog.borrow_mut().take() {
                d.close();
            }
            return;
        }
        let device = &r.device;
        let (heading, body) = match r.kind {
            "confirm" => ("Pair device?".into(), format!("Make sure this code is shown on “{device}”:\n\n{}", r.value)),
            "authorize" => ("Allow Bluetooth connection?".into(), format!("“{device}” wants to connect to this computer.")),
            "pin" => ("Enter PIN".into(), format!("Enter the PIN for “{device}”.")),
            "passkey" => ("Enter passkey".into(), format!("Enter the passkey shown on “{device}”.")),
            "display" => ("Pairing code".into(), format!("Type this code on “{device}”:\n\n{}", r.value)),
            _ => ("Bluetooth".to_owned(), String::new()),
        };
        let dialog = adw::AlertDialog::new(Some(&heading), Some(&body));
        let entry = matches!(r.kind, "pin" | "passkey").then(|| {
            let e = gtk::Entry::new();
            dialog.set_extra_child(Some(&e));
            e
        });
        match &r.reply {
            Some(reply) => {
                dialog.add_response("no", "Cancel");
                dialog.add_response("yes", if r.kind == "authorize" { "Allow" } else { "Pair" });
                dialog.set_response_appearance("yes", adw::ResponseAppearance::Suggested);
                let reply = reply.clone();
                dialog.connect_response(None, move |_, response| {
                    reply(response == "yes", entry.as_ref().map(|e| e.text().to_string()).unwrap_or_default());
                });
            }
            None => dialog.add_response("ok", "OK"),
        }
        let host = adw::Window::builder().application(&self.app).title("Bluetooth").default_width(1).default_height(1).decorated(false).build();
        host.add_css_class("transparent-host");
        host.present();
        let h = host.clone();
        dialog.connect_closed(move |_| h.destroy());
        dialog.present(Some(&host));
        *self.bt_dialog.borrow_mut() = Some(dialog);
    }
}

trait LayerMonitor {
    fn monitor_for_layer(&self) -> Option<gdk::Monitor>;
}

impl LayerMonitor for gtk::Window {
    fn monitor_for_layer(&self) -> Option<gdk::Monitor> {
        gtk4_layer_shell::LayerShell::monitor(self)
    }
}

/// gtk4-layer-shell must be loaded before libwayland-client: re-exec with it
/// preloaded, then keep it out of the environment of launched apps (it would
/// load GTK 4 into GTK 3 apps and crash them).
fn ensure_layer_shell_preload() {
    let preload = std::env::var("LD_PRELOAD").unwrap_or_default();
    if preload.contains("libgtk4-layer-shell") {
        let rest: Vec<&str> = preload.split([' ', ':']).filter(|x| !x.is_empty() && !x.contains("libgtk4-layer-shell")).collect();
        // SAFETY: single-threaded at this point (before GTK starts).
        unsafe {
            if rest.is_empty() {
                std::env::remove_var("LD_PRELOAD");
            } else {
                std::env::set_var("LD_PRELOAD", rest.join(" "));
            }
        }
        return;
    }
    let Some(lib) = LAYER_SHELL_LIBS.iter().find(|p| std::path::Path::new(p).exists()) else { return };
    let Ok(exe) = std::env::current_exe() else { return };
    let value = format!("{lib} {preload}").trim().to_owned();
    let err = std::process::Command::new(exe).args(std::env::args_os().skip(1)).env("LD_PRELOAD", value).exec();
    eprintln!("intide-shell: cannot re-exec with gtk4-layer-shell preloaded: {err}");
}

fn main() -> glib::ExitCode {
    ensure_layer_shell_preload();
    // Layer shell is Wayland-only: never fall back to X11, but don't pass the
    // choice on to launched apps.
    let backend = std::env::var_os("GDK_BACKEND");
    // SAFETY: single-threaded at this point.
    unsafe { std::env::set_var("GDK_BACKEND", "wayland") };
    if gtk::init().is_err() || gdk::Display::default().is_none() {
        eprintln!("intide-shell: cannot connect to the Wayland compositor");
        return glib::ExitCode::FAILURE;
    }
    unsafe {
        match backend {
            Some(b) => std::env::set_var("GDK_BACKEND", b),
            None => std::env::remove_var("GDK_BACKEND"),
        }
    }
    if !Labwc::get().available() {
        eprintln!("intide-shell: compositor backend unavailable; window buttons will not work.");
    }
    let app = adw::Application::builder().application_id("org.intide.Shell").flags(gio::ApplicationFlags::empty()).build();
    let holder: Rc<RefCell<Option<Rc<Shell>>>> = Rc::new(RefCell::new(None));
    let status = Rc::new(Cell::new(0u8));
    let (h, st) = (holder.clone(), status.clone());
    app.connect_activate(move |app| {
        if h.borrow().is_some() {
            return;
        }
        // Without a compositor there's nothing to show: fail, so systemd sees it.
        if gdk::Display::default().is_none() {
            eprintln!("intide-shell: no Wayland display");
            st.set(1);
            return;
        }
        *h.borrow_mut() = Some(Shell::new(app));
        // Keep running without windows of our own.
        std::mem::forget(app.hold());
    });
    for signal in [libc::SIGTERM, libc::SIGINT] {
        let app = app.clone();
        glib_unix::unix_signal_add_local(signal, move || {
            app.quit();
            glib::ControlFlow::Break
        });
    }
    let code = app.run_with_args(&[std::env::args().next().unwrap_or_default()]);
    if status.get() != 0 { glib::ExitCode::from(status.get()) } else { code }
}
