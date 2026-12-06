//! Night light via gammastep (wlr-gamma-control). Runs while enabled.

use std::cell::Cell;
use std::rc::Rc;

use wfde_common::config::Config;
use wfde_common::signal::Signal;
use wfde_common::paths;

pub struct NightLight {
    pid: Cell<Option<glib::Pid>>,
    pub available: bool,
    pub changed: Signal,
}

crate::singleton!(NightLight);

impl NightLight {
    fn new() -> Rc<NightLight> {
        let n = Rc::new(NightLight { pid: Cell::new(None), available: paths::which("gammastep").is_some(), changed: Signal::new() });
        let weak = Rc::downgrade(&n);
        Config::get().connect_changed(move |key| {
            if let Some(n) = weak.upgrade() {
                if key.starts_with("night_light") {
                    n.apply();
                    n.changed.notify();
                }
            }
        });
        n
    }

    pub fn enabled(&self) -> bool {
        Config::get().bool("night_light.enabled")
    }

    pub fn set_enabled(&self, on: bool) {
        Config::get().set("night_light.enabled", on);
    }

    pub fn apply(self: &Rc<Self>) {
        self.stop();
        if !self.enabled() || !self.available {
            return;
        }
        let c = Config::get();
        let temp = c.value("night_light.temperature").and_then(|v| v.as_i64()).unwrap_or(4000);
        let mode = c.value("night_light.schedule").and_then(|v| v.as_str().map(str::to_owned)).unwrap_or_else(|| "manual".into());
        let argv: Vec<String> = if mode == "manual" {
            ["gammastep", "-m", "wayland", "-P", "-O", &temp.to_string()].map(String::from).to_vec()
        } else {
            let conf = paths::config_dir().join("gammastep.ini");
            let mut lines = vec!["[general]".to_owned(), "temp-day=6500".into(), format!("temp-night={temp}"), "fade=1".into(), "adjustment-method=wayland".into()];
            if mode == "hours" {
                let from = c.value("night_light.from").and_then(|v| v.as_str().map(str::to_owned)).unwrap_or_else(|| "20:00".into());
                let to = c.value("night_light.to").and_then(|v| v.as_str().map(str::to_owned)).unwrap_or_else(|| "07:00".into());
                lines.push(format!("dusk-time={from}-{}", shift(&from, 30)));
                lines.push(format!("dawn-time={}-{to}", shift(&to, -30)));
            } else {
                lines.push("location-provider=manual".into());
                lines.push("[manual]".into());
                lines.push(format!("lat={}", c.value("night_light.latitude").and_then(|v| v.as_f64()).unwrap_or(0.0)));
                lines.push(format!("lon={}", c.value("night_light.longitude").and_then(|v| v.as_f64()).unwrap_or(0.0)));
            }
            let _ = std::fs::create_dir_all(paths::config_dir());
            if let Err(e) = std::fs::write(&conf, lines.join("\n") + "\n") {
                eprintln!("wfde: gammastep: {e}");
                return;
            }
            vec!["gammastep".into(), "-c".into(), conf.to_string_lossy().into_owned()]
        };
        let argv: Vec<&std::path::Path> = argv.iter().map(std::path::Path::new).collect();
        match glib::spawn_async(None::<&std::path::Path>, &argv, &[] as &[&std::path::Path],
                glib::SpawnFlags::SEARCH_PATH | glib::SpawnFlags::DO_NOT_REAP_CHILD, None) {
            Ok(pid) => {
                self.pid.set(Some(pid));
                let weak = Rc::downgrade(self);
                glib::child_watch_add_local(pid, move |pid, _| {
                    if let Some(n) = weak.upgrade() {
                        if n.pid.get() == Some(pid) {
                            n.pid.set(None);
                        }
                    }
                });
            }
            Err(e) => eprintln!("wfde: gammastep: {}", e.message()),
        }
    }

    fn stop(&self) {
        if let Some(pid) = self.pid.take() {
            unsafe { libc::kill(pid.0, libc::SIGTERM) };
        }
    }
}

fn shift(hhmm: &str, minutes: i32) -> String {
    let (h, m) = hhmm.split_once(':').unwrap_or(("0", "0"));
    let t = (h.parse::<i32>().unwrap_or(0) * 60 + m.parse::<i32>().unwrap_or(0) + minutes).rem_euclid(24 * 60);
    format!("{:02}:{:02}", t / 60, t % 60)
}

#[cfg(test)]
mod tests {
    #[test]
    fn shifts() {
        assert_eq!(super::shift("23:45", 30), "00:15");
        assert_eq!(super::shift("00:10", -30), "23:40");
    }
}
