//! The taskbar: one per monitor.

use std::cell::RefCell;
use std::rc::{Rc, Weak};

use gtk::prelude::*;
use gtk::{gdk, glib};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer};
use serde_json::{Value, json};
use intide_common::config::Config;
use intide_common::ipc::Labwc;
use intide_services::audio::{Audio, SINK, volume_icon};
use intide_services::network::Network;
use intide_services::power::Power;

use crate::clock::Clock;
use crate::previews::PreviewManager;
use crate::surface::{FlyoutManager, LayerOptions, Side, TASKBAR_HEIGHT, layer_window};
use crate::tasks::TaskList;
use crate::tray::Tray;

pub fn alignment_side(monitor: &gdk::Monitor) -> Side {
    let g = monitor.geometry();
    resolve_alignment(&Config::get().string("taskbar.alignment"), g.width(), g.height())
}

fn resolve_alignment(mode: &str, width: i32, height: i32) -> Side {
    match mode {
        "center" => Side::Center,
        // GDK rounds logical dimensions; allow one pixel on either axis.
        "auto" if width > 0 && height > 0 && i64::from(width) * 9 > i64::from(height) * 16 + 16 => Side::Center,
        _ => Side::Left,
    }
}

fn os_release() -> Vec<(String, String)> {
    for path in ["/etc/os-release", "/usr/lib/os-release"] {
        if let Ok(text) = std::fs::read_to_string(path) {
            return text
                .lines()
                .filter_map(|l| l.trim().split_once('=').map(|(k, v)| (k.to_owned(), v.trim_matches('"').to_owned())))
                .collect();
        }
    }
    Vec::new()
}

pub enum Logo {
    Icon(String),
    Paintable(gdk::Texture),
}

/// The Start button logo: the distribution's (os-release `LOGO=`) when chosen
/// and available, preferring a symbolic version, else the Intide mark.
pub fn start_logo(choice: &str, dark_shell: bool) -> Logo {
    if choice == "distro" {
        let osr = os_release();
        let get = |k: &str| osr.iter().find(|(key, _)| key == k).map(|(_, v)| v.clone());
        let names: Vec<String> = [get("LOGO"), get("ID").map(|id| format!("start-here-{id}")), Some("distributor-logo".into())]
            .into_iter()
            .flatten()
            .filter(|n| !n.is_empty())
            .collect();
        if let Some(display) = gdk::Display::default() {
            let theme = gtk::IconTheme::for_display(&display);
            if let Some(n) = names.iter().find(|n| theme.has_icon(&format!("{n}-symbolic"))) {
                return Logo::Icon(format!("{n}-symbolic"));
            }
            if let Some(n) = names.iter().find(|n| theme.has_icon(n)) {
                return Logo::Icon(n.clone());
            }
        }
        for n in &names {
            for ext in ["svg", "png"] {
                let path = format!("/usr/share/pixmaps/{n}.{ext}");
                if std::path::Path::new(&path).is_file() {
                    if let Ok(t) = gdk::Texture::from_filename(&path) {
                        return Logo::Paintable(t);
                    }
                }
            }
        }
    }
    Logo::Icon(if dark_shell { "intide-logo-dark" } else { "intide-logo-light" }.into())
}

/// Network / volume / battery icons; opens quick settings (Windows 11).
struct StatusButton {
    button: gtk::Button,
    net_icon: gtk::Image,
    vol_icon: gtk::Image,
    bat_icon: gtk::Image,
}

impl StatusButton {
    fn new(on_click: Box<dyn Fn()>) -> Rc<StatusButton> {
        let button = gtk::Button::new();
        button.add_css_class("taskbar-button");
        button.add_css_class("status-button");
        // Same 30px icon pitch as the tray icons beside it.
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 14);
        let icon = || gtk::Image::builder().pixel_size(16).build();
        let (net_icon, vol_icon, bat_icon) = (icon(), icon(), icon());
        row.append(&net_icon);
        row.append(&vol_icon);
        row.append(&bat_icon);
        button.set_child(Some(&row));
        button.connect_clicked(move |_| on_click());
        let s = Rc::new(StatusButton { button, net_icon, vol_icon, bat_icon });
        for signal in [&Network::get().changed, &Audio::get().changed, &Power::get().changed] {
            let weak = Rc::downgrade(&s);
            signal.connect(move |_| {
                if let Some(s) = weak.upgrade() {
                    s.update();
                }
            });
        }
        let scroll = gtk::EventControllerScroll::new(gtk::EventControllerScrollFlags::VERTICAL);
        scroll.connect_scroll(|_, _, dy| {
            Audio::get().step_default(-dy * 0.02, SINK);
            glib::Propagation::Stop
        });
        s.vol_icon.add_controller(scroll);
        s.button.set_has_tooltip(true);
        s.button.connect_query_tooltip(|_, _, _, _, tip| {
            let (_, title, sub) = Network::get().status();
            let mut lines = vec![format!("{title}\n{sub}").trim().to_owned()];
            if let Some(n) = Audio::get().default(SINK) {
                let v = if n.mute { "muted".into() } else { format!("{}%", (n.volume * 100.0).round()) };
                lines.push(format!("{}: {v}", n.description));
            }
            let p = Power::get();
            if p.has_battery() {
                let mut t = format!("Battery: {}%", p.percentage().round());
                let time = p.time_text();
                if !time.is_empty() {
                    t.push_str(&format!(" ({time})"));
                }
                lines.push(t);
            }
            tip.set_text(Some(&lines.join("\n")));
            true
        });
        s.update();
        s
    }

    fn update(&self) {
        let net = Network::get();
        let (icon, _, _) = net.status();
        self.net_icon.set_icon_name(Some(&icon));
        self.net_icon.set_visible(net.available());
        let audio = Audio::get();
        self.vol_icon.set_icon_name(Some(volume_icon(audio.default(SINK).as_ref())));
        self.vol_icon.set_visible(audio.ready());
        let p = Power::get();
        self.bat_icon.set_visible(p.has_battery());
        if p.has_battery() {
            self.bat_icon.set_icon_name(Some(&p.icon()));
        }
    }
}

/// What the taskbar asks of the shell.
pub struct TaskbarHooks {
    pub toggle_start: Box<dyn Fn(&gdk::Monitor)>,
    pub toggle_power_menu: Box<dyn Fn(&gdk::Monitor)>,
    pub toggle_quick_settings: Box<dyn Fn(&gdk::Monitor)>,
    pub toggle_calendar: Box<dyn Fn(&gdk::Monitor)>,
    pub toggle_touch_keyboard: Box<dyn Fn(&gdk::Monitor)>,
    pub context_menu: Box<dyn Fn(&Taskbar, f64, f64)>,
    /// Flyouts whose own trigger buttons should not pre-close them: (start, quick, calendar, power).
    pub triggers: Box<dyn Fn() -> [Option<std::rc::Rc<crate::surface::Flyout>>; 4]>,
}

pub struct Taskbar {
    pub window: gtk::Window,
    pub monitor: gdk::Monitor,
    pub connector: String,
    pub bar: gtk::CenterBox,
    touch_keyboard: gtk::Button,
    left: gtk::Box,
    start_button: gtk::Button,
    start_icon: gtk::Image,
    taskview: gtk::Button,
    pub tasklist: Rc<TaskList>,
    _tray: Rc<Tray>,
    status: Rc<StatusButton>,
    clock: Rc<Clock>,
    show_desktop: gtk::Button,
    hooks: Rc<TaskbarHooks>,
    weak: RefCell<Weak<Taskbar>>,
}

impl Taskbar {
    pub fn new(app: &adw::Application, monitor: &gdk::Monitor, hooks: Rc<TaskbarHooks>) -> Rc<Taskbar> {
        let window = gtk::Window::builder().application(app).default_height(TASKBAR_HEIGHT).build();
        layer_window(&window, LayerOptions {
            layer: Layer::Top,
            anchors: &[Edge::Bottom, Edge::Left, Edge::Right],
            monitor: Some(monitor),
            namespace: "intide-taskbar",
            keyboard: KeyboardMode::None,
            exclusive: Some(-1),
            ..Default::default()
        });
        window.add_css_class("taskbar-window");
        let bar = gtk::CenterBox::new();
        bar.add_css_class("taskbar");
        bar.set_size_request(-1, TASKBAR_HEIGHT);

        let start_button = gtk::Button::new();
        start_button.add_css_class("taskbar-button");
        start_button.add_css_class("start-button");
        let start_icon = gtk::Image::builder().pixel_size(22).build();
        start_button.set_child(Some(&start_icon));
        start_button.set_tooltip_text(Some("Apps"));
        let taskview = gtk::Button::new();
        taskview.add_css_class("taskbar-button");
        taskview.set_child(Some(&gtk::Image::builder().icon_name("intide-taskview-symbolic").pixel_size(20).build()));
        taskview.set_tooltip_text(Some("Overview"));
        let start_group = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        start_group.append(&start_button);
        start_group.append(&taskview);
        let tasklist = TaskList::new(monitor);
        let left = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        left.append(&start_group);
        left.append(&tasklist.widget);

        let right = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        right.add_css_class("taskbar-right");
        let tray = Tray::new();
        right.append(&tray.widget);
        let touch_keyboard = gtk::Button::new();
        touch_keyboard.add_css_class("taskbar-button");
        touch_keyboard.set_child(Some(&gtk::Image::builder().icon_name("input-keyboard-symbolic").pixel_size(16).build()));
        touch_keyboard.set_tooltip_text(Some("Touch keyboard"));
        let (h, m) = (hooks.clone(), monitor.clone());
        touch_keyboard.connect_clicked(move |_| (h.toggle_touch_keyboard)(&m));
        right.append(&touch_keyboard);
        let m = monitor.clone();
        let h = hooks.clone();
        let status = StatusButton::new(Box::new(move || (h.toggle_quick_settings)(&m)));
        right.append(&status.button);
        let m = monitor.clone();
        let h = hooks.clone();
        let clock = Clock::new(Box::new(move || (h.toggle_calendar)(&m)));
        right.append(&clock.button);
        let show_desktop = gtk::Button::new();
        show_desktop.add_css_class("show-desktop");
        show_desktop.set_tooltip_text(Some("Show desktop"));
        show_desktop.connect_clicked(|_| {
            Labwc::get().try_call("intide/show-desktop", json!({}), Value::Null);
        });
        right.append(&show_desktop);
        bar.set_end_widget(Some(&right));
        window.set_child(Some(&bar));

        let taskbar = Rc::new(Taskbar {
            window,
            monitor: monitor.clone(),
            connector: monitor.connector().map(|c| c.to_string()).unwrap_or_default(),
            bar,
            left,
            start_button,
            start_icon,
            taskview,
            tasklist,
            _tray: tray,
            touch_keyboard,
            status,
            clock,
            show_desktop,
            hooks,
            weak: RefCell::new(Weak::new()),
        });
        *taskbar.weak.borrow_mut() = Rc::downgrade(&taskbar);
        taskbar.connect();
        taskbar.update_start_icon();
        taskbar.apply_config();
        taskbar.window.present();
        taskbar
    }

    fn connect(self: &Rc<Self>) {
        let (h, m) = (self.hooks.clone(), self.monitor.clone());
        self.start_button.connect_clicked(move |_| (h.toggle_start)(&m));
        let rc = gtk::GestureClick::builder().button(3).build();
        let (h, m) = (self.hooks.clone(), self.monitor.clone());
        rc.connect_released(move |_, _, _, _| (h.toggle_power_menu)(&m));
        self.start_button.add_controller(rc);
        let w = Rc::downgrade(self);
        self.taskview.connect_clicked(move |_| {
            if let Some(t) = w.upgrade() {
                t.toggle_overview();
            }
        });
        // The flyout surface excludes the taskbar; observe presses before buttons consume them.
        let click = gtk::GestureClick::builder().button(0).propagation_phase(gtk::PropagationPhase::Capture).build();
        let w = Rc::downgrade(self);
        click.connect_pressed(move |g, _, x, y| {
            if let Some(t) = w.upgrade() {
                t.on_bar_press(g, x, y);
            }
        });
        self.bar.add_controller(click);
        // Right click on empty taskbar space: taskbar settings menu.
        let rc2 = gtk::GestureClick::builder().button(3).build();
        let w = Rc::downgrade(self);
        rc2.connect_pressed(move |_, _, x, y| {
            if let Some(t) = w.upgrade() {
                t.on_bar_right_click(x, y);
            }
        });
        self.bar.add_controller(rc2);
        let w = Rc::downgrade(self);
        Config::get().connect_changed(move |key| {
            let Some(t) = w.upgrade() else { return };
            if key.starts_with("taskbar") {
                t.apply_config();
            }
            if key == "appearance.start_logo" || key == "appearance.dark_shell" {
                t.update_start_icon();
            }
        });
        let w = Rc::downgrade(self);
        self.monitor.connect_geometry_notify(move |_| {
            if let Some(t) = w.upgrade() {
                t.apply_alignment();
            }
        });
        // A touchscreen or pen plugged in or out shows or hides the touch keyboard button.
        if let Some(seat) = WidgetExt::display(&self.window).default_seat() {
            for added in [true, false] {
                let w = Rc::downgrade(self);
                let update = move |_: &gdk::Seat, _: &gdk::Device| {
                    if let Some(t) = w.upgrade() {
                        t.apply_config();
                    }
                };
                if added { seat.connect_device_added(update); } else { seat.connect_device_removed(update); }
            }
        }
        // The overview capability is negotiated at runtime.
        let w = Rc::downgrade(self);
        Labwc::get().connect_capabilities_changed(move || {
            if let Some(t) = w.upgrade() {
                t.apply_config();
            }
        });
    }

    pub fn destroy(&self) {
        self.window.destroy();
    }

    fn toggle_overview(&self) {
        let ipc = Labwc::get();
        if !ipc.supports("taskview") {
            return;
        }
        FlyoutManager::close_current();
        if let Some(p) = PreviewManager::instance() {
            p.cancel(None);
        }
        // The helper has a different Wayland connection: order release of GTK
        // keyboard/pointer grabs before sending the compositor action.
        gtk::prelude::WidgetExt::display(&self.window).sync();
        let data = if self.connector.is_empty() { json!({}) } else { json!({"output-name": self.connector}) };
        ipc.try_call("intide/overview-toggle", data, Value::Null);
    }

    fn update_start_icon(&self) {
        let config = Config::get();
        let logo = start_logo(&config.string("appearance.start_logo"), config.bool("appearance.dark_shell"));
        match logo {
            Logo::Icon(name) => {
                // The Intide mark is wide and flat, so it gets more room than a square logo.
                self.start_icon.set_pixel_size(if name.starts_with("intide-logo-") { 24 } else { 22 });
                self.start_icon.set_icon_name(Some(&name));
            }
            Logo::Paintable(t) => {
                self.start_icon.set_pixel_size(22);
                self.start_icon.set_paintable(Some(&t));
            }
        }
    }

    fn apply_config(&self) {
        let config = Config::get();
        let ipc = Labwc::get();
        self.taskview.set_visible(config.bool("taskbar.task_view") && ipc.supports("taskview"));
        self.show_desktop.set_visible(config.bool("taskbar.show_desktop") && ipc.supports("show-desktop"));
        // Auto: with a touchscreen or pen, as Windows does.
        let caps = WidgetExt::display(&self.window).default_seat().map(|s| s.capabilities()).unwrap_or(gdk::SeatCapabilities::empty());
        self.touch_keyboard.set_visible(match config.string("taskbar.touch_keyboard").as_str() {
            "always" => true,
            "never" => false,
            _ => caps.intersects(gdk::SeatCapabilities::TOUCH | gdk::SeatCapabilities::TABLET_STYLUS),
        });
        self.apply_alignment();
    }

    fn apply_alignment(&self) {
        if alignment_side(&self.monitor) == Side::Center {
            if self.bar.center_widget().is_none() {
                self.bar.set_start_widget(None::<&gtk::Widget>);
                self.bar.set_center_widget(Some(&self.left));
            }
        } else if self.bar.start_widget().is_none() {
            self.bar.set_center_widget(None::<&gtk::Widget>);
            self.bar.set_start_widget(Some(&self.left));
        }
    }

    fn on_bar_press(&self, gesture: &gtk::GestureClick, x: f64, y: f64) {
        let button = gesture.current_button();
        let [start, quick, calendar, power] = (self.hooks.triggers)();
        let mut triggers: Vec<(gtk::Widget, Option<Rc<crate::surface::Flyout>>)> = Vec::new();
        if button == 1 {
            triggers.push((self.start_button.clone().upcast(), start));
            triggers.push((self.status.button.clone().upcast(), quick));
            triggers.push((self.clock.button.clone().upcast(), calendar));
        } else if button == 3 {
            triggers.push((self.start_button.clone().upcast(), power));
        }
        let mut target: Option<Rc<crate::surface::Flyout>> = None;
        let mut running_click = false;
        let mut w = self.bar.pick(x, y, gtk::PickFlags::DEFAULT);
        while let Some(widget) = w {
            if widget == *self.bar.upcast_ref::<gtk::Widget>() {
                break;
            }
            if widget.is::<gtk::Popover>() {
                return;
            }
            if let Some((_, f)) = triggers.iter().find(|(t, _)| *t == widget) {
                target = f.clone();
            }
            if let Some(b) = self.tasklist.button_for(&widget) {
                running_click = button == 1 && !b.windows().is_empty() && !gesture.current_event_state().contains(gdk::ModifierType::SHIFT_MASK);
            }
            w = widget.parent();
        }
        if !running_click {
            if let Some(p) = PreviewManager::instance() {
                p.cancel(None);
            }
        }
        // Own-trigger toggles run on release; closing here would reopen them.
        let current = FlyoutManager::current();
        let same = match (&current, &target) {
            (Some(c), Some(t)) => Rc::ptr_eq(c, t),
            (None, None) => true,
            _ => false,
        };
        if !same {
            FlyoutManager::close_current();
        }
    }

    fn on_bar_right_click(&self, x: f64, y: f64) {
        // Only on empty space, not on buttons.
        let mut w = self.bar.pick(x, y, gtk::PickFlags::DEFAULT);
        while let Some(widget) = w {
            if widget == *self.bar.upcast_ref::<gtk::Widget>() {
                break;
            }
            if widget.is::<gtk::Button>() || widget.is::<gtk::MenuButton>() || widget.has_css_class("task") {
                return;
            }
            w = widget.parent();
        }
        (self.hooks.context_menu)(self, x, y);
    }
}

#[cfg(test)]
mod tests {
    use super::{Side, resolve_alignment};

    #[test]
    fn automatic_alignment_centers_only_above_16_by_9() {
        assert_eq!(resolve_alignment("auto", 1920, 1080), Side::Left);
        assert_eq!(resolve_alignment("auto", 1919, 1080), Side::Left);
        assert_eq!(resolve_alignment("auto", 1922, 1080), Side::Center);
        assert_eq!(resolve_alignment("auto", 2560, 1080), Side::Center);
        // Common near-16:9 panel and rounded logical sizes at 150% and 175%.
        for (width, height) in [(1366, 768), (1707, 960), (1097, 617)] {
            assert_eq!(resolve_alignment("auto", width, height), Side::Left);
        }
        assert_eq!(resolve_alignment("auto", 1080, 2560), Side::Left);
        assert_eq!(resolve_alignment("auto", 2560, 0), Side::Left);
        assert_eq!(resolve_alignment("left", 3440, 1440), Side::Left);
        assert_eq!(resolve_alignment("center", 1280, 1024), Side::Center);
    }
}
