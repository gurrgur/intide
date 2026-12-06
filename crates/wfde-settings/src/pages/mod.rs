//! Settings pages.

pub mod accessibility;
pub mod accounts;
pub mod apps;
pub mod devices;
pub mod display;
pub mod network;
pub mod outline;
pub mod personalization;
pub mod shortcuts;
pub mod system;
pub mod timelang;

use adw::prelude::*;

/// Build the content of a page by id.
pub fn build(pid: &str) -> gtk::Widget {
    let page: Option<gtk::Widget> = match pid {
        "display" => Some(display::build().upcast()),
        "sound" => Some(system::sound().upcast()),
        "notifications" => Some(system::notifications().upcast()),
        "power" => Some(system::power().upcast()),
        "multitasking" => Some(system::multitasking().upcast()),
        "about" => Some(system::about().upcast()),
        "bluetooth" => Some(devices::bluetooth().upcast()),
        "mouse" => Some(devices::mouse().upcast()),
        "touchpad" => Some(devices::touchpad().upcast()),
        "keyboard" => Some(devices::keyboard().upcast()),
        "shortcuts" => Some(shortcuts::build().upcast()),
        "wifi" => Some(network::wifi().upcast()),
        "network" => Some(network::overview().upcast()),
        "background" => Some(personalization::background().upcast()),
        "colors" => Some(personalization::colors().upcast()),
        "themes" => Some(personalization::themes().upcast()),
        "outline-apps" => Some(outline::build().upcast()),
        "taskbar" => Some(personalization::taskbar().upcast()),
        "start" => Some(personalization::start().upcast()),
        "default-apps" => Some(apps::default_apps().upcast()),
        "startup" => Some(apps::startup().upcast()),
        "accounts" => Some(accounts::accounts().upcast()),
        "datetime" => Some(timelang::datetime().upcast()),
        "region" => Some(timelang::region().upcast()),
        "accessibility" => Some(accessibility::accessibility().upcast()),
        _ => None,
    };
    page.unwrap_or_else(|| {
        adw::StatusPage::builder().title("This page couldn't be loaded").description(format!("Unknown page {pid}")).icon_name("dialog-error-symbolic").build().upcast()
    })
}
