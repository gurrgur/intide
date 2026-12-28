//! Taskbar clock and the notification center + calendar flyout.

use std::rc::{Rc, Weak};
use std::time::Duration;

use gtk::prelude::*;
use gtk::glib;
use gtk4_layer_shell::KeyboardMode;
use intide_common::config::Config;
use intide_common::theme;

use crate::notifications::{NotificationList, NotificationServer};
use crate::surface::{Flyout, Side};

fn use_24h() -> bool {
    theme::settings().map_or(true, |s| s.string("clock-format") != "12h")
}

pub struct Clock {
    pub button: gtk::Button,
    time: gtk::Label,
    date: gtk::Label,
    badge: gtk::Label,
    dnd_icon: gtk::Image,
}

impl Clock {
    pub fn new(on_click: Box<dyn Fn()>) -> Rc<Clock> {
        let button = gtk::Button::new();
        button.add_css_class("taskbar-button");
        button.add_css_class("clock");
        let row = gtk::Box::new(gtk::Orientation::Horizontal, 8);
        let text = gtk::Box::builder().orientation(gtk::Orientation::Vertical).valign(gtk::Align::Center).build();
        let time = gtk::Label::builder().halign(gtk::Align::End).build();
        let date = gtk::Label::builder().halign(gtk::Align::End).build();
        text.append(&time);
        text.append(&date);
        row.append(&text);
        let badge = gtk::Label::builder().valign(gtk::Align::Center).build();
        badge.add_css_class("notif-badge");
        let dnd_icon = gtk::Image::builder().icon_name("notifications-disabled-symbolic").pixel_size(14).valign(gtk::Align::Center).build();
        row.append(&dnd_icon);
        row.append(&badge);
        button.set_child(Some(&row));
        button.connect_clicked(move |_| on_click());
        let clock = Rc::new(Clock { button, time, date, badge, dnd_icon });
        let weak = Rc::downgrade(&clock);
        NotificationServer::get().changed.connect(move |_| {
            if let Some(c) = weak.upgrade() {
                c.update_badge();
            }
        });
        clock.update_badge();
        Clock::tick(&Rc::downgrade(&clock));
        clock
    }

    fn tick(weak: &Weak<Clock>) {
        let Some(c) = weak.upgrade() else { return };
        let Ok(now) = glib::DateTime::now_local() else { return };
        let secs = Config::get().bool("taskbar.seconds");
        let fmt = match (secs, use_24h()) {
            (false, true) => "%H:%M",
            (false, false) => "%-I:%M %p",
            (true, true) => "%H:%M:%S",
            (true, false) => "%-I:%M:%S %p",
        };
        let f = |fmt: &str| now.format(fmt).map(|s| s.to_string()).unwrap_or_default();
        c.time.set_text(&f(fmt));
        c.date.set_text(&f("%a %-d %b"));
        c.button.set_tooltip_text(Some(&f("%A, %e %B %Y")));
        let delay = if secs { 1000 - (now.microsecond() / 1000) as u64 } else { (60 - now.second() as u64) * 1000 };
        let weak = weak.clone();
        glib::timeout_add_local_once(Duration::from_millis(delay.max(50)), move || Clock::tick(&weak));
    }

    fn update_badge(&self) {
        let server = NotificationServer::get();
        let n = server.history.borrow().len();
        self.badge.set_text(&if n < 10 { n.to_string() } else { "9+".into() });
        self.badge.set_visible(n > 0 && !server.dnd());
        self.dnd_icon.set_visible(server.dnd());
    }
}

pub struct CalendarFlyout {
    pub flyout: Rc<Flyout>,
    _notifications: Rc<NotificationList>,
}

impl CalendarFlyout {
    pub fn new() -> Rc<CalendarFlyout> {
        let flyout = Flyout::new("intide-calendar", Side::Right, KeyboardMode::Exclusive, Some("calendar-flyout"));
        let notifications = NotificationList::new();
        notifications.widget.add_css_class("flyout-card");
        notifications.widget.add_css_class("notification-center");
        flyout.set_body(&notifications.widget);
        let card = gtk::Box::new(gtk::Orientation::Vertical, 0);
        card.add_css_class("flyout-card");
        card.add_css_class("calendar-card");
        let header = gtk::Button::new();
        header.add_css_class("flat");
        header.add_css_class("calendar-header");
        let header_label = gtk::Label::builder().xalign(0.0).build();
        header.set_child(Some(&header_label));
        let calendar = gtk::Calendar::builder().show_week_numbers(false).build();
        let cal = calendar.clone();
        header.connect_clicked(move |_| {
            if let Ok(now) = glib::DateTime::now_local() {
                cal.select_day(&now);
            }
        });
        card.append(&header);
        card.append(&calendar);
        flyout.set_body(&card);
        flyout.content.set_spacing(12);
        *flyout.on_open.borrow_mut() = Some(Box::new(move || {
            if let Ok(now) = glib::DateTime::now_local() {
                header_label.set_text(&now.format("%A, %-d %B").map(|s| s.to_string()).unwrap_or_default());
                calendar.select_day(&now);
            }
        }));
        Rc::new(CalendarFlyout { flyout, _notifications: notifications })
    }
}
