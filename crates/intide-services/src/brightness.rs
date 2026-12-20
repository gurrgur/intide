//! Display backlight through sysfs (read) and logind (write, no root needed).

use std::fs;
use std::path::Path;
use std::rc::Rc;
use std::cell::Cell;
use std::time::Duration;

use gio::prelude::*;
use intide_common::signal::Signal;

const SYSFS: &str = "/sys/class/backlight";

pub struct Brightness {
    pub device: Option<String>,
    max: u64,
    last: Cell<f64>,
    pub changed: Signal,
}

crate::singleton!(Brightness);

impl Brightness {
    fn new() -> Rc<Brightness> {
        let device = pick();
        let max = device.as_deref().and_then(|d| read(d, "max_brightness")).and_then(|v| v.parse().ok()).filter(|m| *m > 0).unwrap_or(1);
        let b = Rc::new(Brightness { device, max, last: Cell::new(1.0), changed: Signal::new() });
        b.last.set(b.value());
        if b.device.is_some() {
            // sysfs files don't send inotify events reliably; poll lightly instead.
            let weak = Rc::downgrade(&b);
            glib::timeout_add_local(Duration::from_secs(2), move || {
                let Some(b) = weak.upgrade() else { return glib::ControlFlow::Break };
                let v = b.value();
                if (v - b.last.get()).abs() > 0.001 {
                    b.last.set(v);
                    b.changed.notify();
                }
                glib::ControlFlow::Continue
            });
        }
        b
    }

    pub fn available(&self) -> bool {
        self.device.is_some()
    }

    /// 0.0 ..= 1.0
    pub fn value(&self) -> f64 {
        let Some(d) = &self.device else { return 1.0 };
        let cur: u64 = read(d, "brightness").and_then(|v| v.parse().ok()).unwrap_or(0);
        cur as f64 / self.max as f64
    }

    pub fn set(&self, fraction: f64) {
        let Some(device) = &self.device else { return };
        let fraction = fraction.clamp(0.01, 1.0);
        let raw = ((fraction * self.max as f64).round() as u32).max(1);
        if let Some(bus) = crate::dbus::system() {
            crate::dbus::call_simple(&bus, "org.freedesktop.login1", "/org/freedesktop/login1/session/auto",
                "org.freedesktop.login1.Session", "SetBrightness", Some(("backlight", device.as_str(), raw).to_variant()));
        }
        self.last.set(fraction);
        self.changed.notify();
    }

    pub fn step(&self, delta: f64) {
        self.set(self.value() + delta);
    }
}

fn read(device: &str, name: &str) -> Option<String> {
    fs::read_to_string(Path::new(SYSFS).join(device).join(name)).ok().map(|s| s.trim().to_owned())
}

/// Prefer firmware/platform interfaces over raw ones, like GNOME.
fn pick() -> Option<String> {
    let mut devs: Vec<String> = fs::read_dir(SYSFS).ok()?.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    devs.sort();
    let rank = |d: &String| match read(d, "type").as_deref() {
        Some("firmware") => 0,
        Some("platform") => 1,
        Some("raw") => 2,
        _ => 3,
    };
    devs.into_iter().min_by_key(rank)
}
