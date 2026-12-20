//! Shell settings shared by the shell and the Settings app.
//!
//! Stored as JSON in `~/.config/intide/shell.json`. Both processes watch the
//! file, so a change in Settings shows up in the shell right away. Keys are
//! dotted paths (`"taskbar.alignment"`); missing keys fall back to [`defaults`].

use std::cell::{Cell, RefCell};
use std::collections::BTreeSet;
use std::fs;
use std::path::PathBuf;
use std::rc::Rc;
use std::time::Duration;

use gio::prelude::*;
use serde_json::{Map, Value, json};

use crate::fsutil;
use crate::paths;

pub fn defaults() -> Value {
    json!({
        "taskbar": {
            "alignment": "left",          // left (Windows 10) | center (Windows 11)
            "combine": "always",          // always | when_full | never (show labels)
            "task_view": true,
            "buttons_on": "all",          // all | own: which taskbar shows a window
            "current_workspace_only": true,
            "show_desktop": true,
            "tray_overflow": false,       // true: icons go behind the ^ button (Windows 10)
            "touch_keyboard": "auto",     // auto (touchscreen or pen) | always | never: tray button
            "seconds": false,
        },
        "pinned": [
            "org.gnome.Nautilus.desktop", "thunar.desktop", "firefox.desktop",
            "chromium.desktop", "org.gnome.Console.desktop", "kitty.desktop",
        ],
        "touch_keyboard": {
            "show_on_tap": true,          // tapping a text field (finger or pen) shows it
        },
        "start": {
            "pinned": [
                "firefox.desktop", "chromium.desktop", "thunar.desktop", "org.gnome.Nautilus.desktop",
                "kitty.desktop", "foot.desktop", "org.gnome.TextEditor.desktop", "code.desktop",
                "org.intide.Settings.desktop", "org.gnome.Calculator.desktop",
            ],
            "show_recent": true,
            "folders": ["documents", "downloads", "pictures"],
        },
        "notifications": {
            "enabled": true,
            "dnd": false,
            "sounds": true,
            "banner_seconds": 6,
            "muted_apps": [],
        },
        "power": {
            "lock_after": 300,            // seconds idle, 0 = never
            "screen_off_after": 600,
            "suspend_after": 0,
            "suspend_after_battery": 900,
            "lock_on_suspend": true,
            "caffeine": false,            // keep the screen awake; restored at login
        },
        "night_light": {
            "enabled": false,
            "temperature": 4000,
            "schedule": "manual",         // manual | sunset | hours
            "from": "20:00",
            "to": "07:00",
            "latitude": 0.0,
            "longitude": 0.0,
        },
        "appearance": {
            "wallpaper": "",
            "wallpaper_mode": "fill",     // fill | fit | stretch | center
            "wallpaper_color": "#1c3f6e",
            "wallpaper_solid": false,
            "tides": "off",               // off | lunation | lowrise
            "tides_location": "timezone",  // timezone | manual
            "tides_latitude": 0.0,
            "tides_longitude": 0.0,
            "tides_motion": "auto",        // auto | static
            "transparency": true,
            "dark_shell": true,           // taskbar, Start and flyouts stay dark in light mode
            "qt_light_scheme": "IntideLight", // KDE color scheme ids (.colors file names) for Qt apps
            "qt_dark_scheme": "IntideDark",
            "qt_accent": true,            // recolor selection/focus in Qt apps with the accent color
            "title_font_follow": true,    // title bars use the interface font (labwc)
            "title_font": "",             // Pango font string when not following
            "start_logo": "intide",         // intide | distro (from os-release LOGO=)
        },
        "commands": {
            "terminal": "",
            "file_manager": "",
            "task_manager": "",
            "lock": "intide-lock",
        },
    })
}

/// Deep merge of `over` onto `base`: objects merge, everything else replaces.
pub fn merge(base: &Value, over: &Value) -> Value {
    match (base, over) {
        (Value::Object(b), Value::Object(o)) => {
            let mut out = b.clone();
            for (k, v) in o {
                let merged = match out.get(k) {
                    Some(existing @ Value::Object(_)) if v.is_object() => merge(existing, v),
                    _ => v.clone(),
                };
                out.insert(k.clone(), merged);
            }
            Value::Object(out)
        }
        _ => over.clone(),
    }
}

/// Changed keys between two configurations: second-level dotted keys inside
/// top-level objects, top-level keys otherwise.
pub fn diff(a: &Value, b: &Value) -> Vec<String> {
    fn walk(a: &Value, b: &Value, prefix: &str, out: &mut Vec<String>) {
        let empty = Map::new();
        let am = a.as_object().unwrap_or(&empty);
        let bm = b.as_object().unwrap_or(&empty);
        let keys: BTreeSet<&String> = am.keys().chain(bm.keys()).collect();
        for k in keys {
            let (va, vb) = (am.get(k), bm.get(k));
            if va == vb {
                continue;
            }
            let full = format!("{prefix}{k}");
            match (va, vb) {
                (Some(x @ Value::Object(_)), Some(y @ Value::Object(_))) if prefix.is_empty() => {
                    walk(x, y, &format!("{full}."), out)
                }
                _ => out.push(full),
            }
        }
    }
    let mut out = Vec::new();
    walk(a, b, "", &mut out);
    out
}

/// `value` with object keys sorted recursively (shell.json is written sorted).
fn sorted(value: &Value) -> Value {
    match value {
        Value::Object(map) => {
            let mut keys: Vec<&String> = map.keys().collect();
            keys.sort();
            Value::Object(keys.into_iter().map(|k| (k.clone(), sorted(&map[k]))).collect())
        }
        Value::Array(items) => Value::Array(items.iter().map(sorted).collect()),
        other => other.clone(),
    }
}

fn lookup<'a>(root: &'a Value, key: &str) -> Option<&'a Value> {
    key.split('.').try_fold(root, |node, part| node.as_object()?.get(part))
}

fn insert(root: &mut Value, key: &str, value: Value) {
    let parts: Vec<&str> = key.split('.').collect();
    let mut node = root;
    for part in &parts[..parts.len() - 1] {
        if !node.is_object() {
            *node = Value::Object(Map::new());
        }
        let map = node.as_object_mut().unwrap();
        let child = map.entry(part.to_string()).or_insert_with(|| Value::Object(Map::new()));
        if !child.is_object() {
            *child = Value::Object(Map::new());
        }
        node = child;
    }
    if !node.is_object() {
        *node = Value::Object(Map::new());
    }
    node.as_object_mut().unwrap().insert(parts[parts.len() - 1].to_string(), value);
}

type Handler = Rc<dyn Fn(&str)>;

/// The shared configuration. One per thread (the GTK main thread); obtain it
/// with [`Config::get`].
pub struct Config {
    path: PathBuf,
    user: RefCell<Value>,
    data: RefCell<Value>,
    handlers: RefCell<Vec<(u64, Handler)>>,
    next_handler: Cell<u64>,
    reload_source: RefCell<Option<glib::SourceId>>,
    monitor: RefCell<Option<gio::FileMonitor>>,
}

thread_local! {
    static INSTANCE: RefCell<Option<Rc<Config>>> = const { RefCell::new(None) };
}

/// Handle returned by [`Config::connect_changed`]; disconnects on [`Config::disconnect`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HandlerId(u64);

impl Config {
    pub fn get() -> Rc<Config> {
        INSTANCE.with(|cell| {
            cell.borrow_mut()
                .get_or_insert_with(|| {
                    let config = Rc::new(Config::new(paths::config_dir().join("shell.json")));
                    config.watch();
                    config
                })
                .clone()
        })
    }

    /// A configuration backed by `path`, without a file monitor (tests, tools).
    pub fn new(path: PathBuf) -> Config {
        let config = Config {
            path,
            user: RefCell::new(Value::Object(Map::new())),
            data: RefCell::new(defaults()),
            handlers: RefCell::new(Vec::new()),
            next_handler: Cell::new(1),
            reload_source: RefCell::new(None),
            monitor: RefCell::new(None),
        };
        config.load();
        config
    }

    fn load(&self) {
        // Seed new profiles only. Existing profiles without a Tides key keep their wallpaper.
        let mut user = match fs::read(&self.path) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => json!({"appearance": {"tides": "lowrise"}}),
            Ok(bytes) => serde_json::from_slice::<Value>(&bytes)
                .ok()
                .filter(Value::is_object)
                .unwrap_or_else(|| json!({})),
            Err(_) => json!({}),
        };
        // Keep the dynamic background enabled when upgrading from the retired mode.
        if user["appearance"]["tides"] == "almanac" {
            user["appearance"]["tides"] = json!("lowrise");
        }
        *self.data.borrow_mut() = merge(&defaults(), &user);
        *self.user.borrow_mut() = user;
    }

    fn watch(self: &Rc<Self>) {
        if let Some(parent) = self.path.parent() {
            let _ = fs::create_dir_all(parent);
        }
        let file = gio::File::for_path(&self.path);
        let Ok(monitor) = file.monitor_file(gio::FileMonitorFlags::NONE, gio::Cancellable::NONE) else {
            return;
        };
        let weak = Rc::downgrade(self);
        monitor.connect_changed(move |_, _, _, event| {
            use gio::FileMonitorEvent as E;
            if !matches!(event, E::ChangesDoneHint | E::Created | E::MovedIn | E::Renamed) {
                return;
            }
            let Some(config) = weak.upgrade() else { return };
            if let Some(id) = config.reload_source.borrow_mut().take() {
                id.remove();
            }
            let weak = Rc::downgrade(&config);
            let id = glib::timeout_add_local_once(Duration::from_millis(50), move || {
                if let Some(config) = weak.upgrade() {
                    config.reload_source.borrow_mut().take();
                    config.reload();
                }
            });
            *config.reload_source.borrow_mut() = Some(id);
        });
        *self.monitor.borrow_mut() = Some(monitor);
    }

    /// Re-read the file and notify about every changed key.
    pub fn reload(&self) {
        let old = self.data.borrow().clone();
        self.load();
        let new = self.data.borrow().clone();
        for key in diff(&old, &new) {
            self.emit(&key);
        }
    }

    fn emit(&self, key: &str) {
        let handlers: Vec<Handler> = self.handlers.borrow().iter().map(|(_, h)| h.clone()).collect();
        for handler in handlers {
            handler(key);
        }
    }

    /// Call `f(key)` whenever a setting changes, from this process or another.
    pub fn connect_changed<F: Fn(&str) + 'static>(&self, f: F) -> HandlerId {
        let id = self.next_handler.get();
        self.next_handler.set(id + 1);
        self.handlers.borrow_mut().push((id, Rc::new(f)));
        HandlerId(id)
    }

    pub fn disconnect(&self, id: HandlerId) {
        self.handlers.borrow_mut().retain(|(i, _)| *i != id.0);
    }

    /// The value at a dotted key, `None` if missing.
    pub fn value(&self, key: &str) -> Option<Value> {
        lookup(&self.data.borrow(), key).cloned()
    }

    pub fn bool(&self, key: &str) -> bool {
        self.value(key).and_then(|v| v.as_bool()).unwrap_or(false)
    }

    pub fn string(&self, key: &str) -> String {
        self.value(key).and_then(|v| v.as_str().map(str::to_owned)).unwrap_or_default()
    }

    pub fn int(&self, key: &str) -> i64 {
        self.value(key)
            .and_then(|v| v.as_i64().or_else(|| v.as_f64().map(|f| f as i64)))
            .unwrap_or(0)
    }

    pub fn float(&self, key: &str) -> f64 {
        self.value(key).and_then(|v| v.as_f64()).unwrap_or(0.0)
    }

    pub fn strings(&self, key: &str) -> Vec<String> {
        self.value(key)
            .and_then(|v| v.as_array().cloned())
            .map(|items| items.into_iter().filter_map(|i| i.as_str().map(str::to_owned)).collect())
            .unwrap_or_default()
    }

    /// Store `value` at `key` and notify, unless it is unchanged.
    pub fn set(&self, key: &str, value: impl Into<Value>) {
        let value = value.into();
        if self.value(key).as_ref() == Some(&value) {
            return;
        }
        insert(&mut self.user.borrow_mut(), key, value.clone());
        insert(&mut self.data.borrow_mut(), key, value);
        if let Err(error) = self.save() {
            eprintln!("intide: saving {}: {error}", self.path.display());
        }
        self.emit(key);
    }

    fn save(&self) -> std::io::Result<()> {
        let text = serde_json::to_string_pretty(&sorted(&self.user.borrow()))?;
        fsutil::atomic_write_create(&self.path, text.as_bytes())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn merge_keeps_defaults_and_overrides() {
        let merged = merge(&defaults(), &json!({"taskbar": {"alignment": "center"}, "extra": 1}));
        assert_eq!(merged["taskbar"]["alignment"], "center");
        assert_eq!(merged["taskbar"]["combine"], "always");
        assert_eq!(merged["extra"], 1);
    }

    #[test]
    fn diff_reports_second_level_keys() {
        let a = json!({"taskbar": {"alignment": "left", "seconds": false}, "pinned": ["a"]});
        let b = json!({"taskbar": {"alignment": "center", "seconds": false}, "pinned": ["b"]});
        assert_eq!(diff(&a, &b), vec!["pinned", "taskbar.alignment"]);
    }

    #[test]
    fn existing_wallpaper_does_not_enable_tides() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell.json");
        fs::write(&path, r#"{"appearance":{"wallpaper":"photo.jpg"}}"#).unwrap();
        assert_eq!(Config::new(path).string("appearance.tides"), "off");
    }

    #[test]
    fn retired_tides_mode_becomes_lowrise() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell.json");
        fs::write(&path, r#"{"appearance":{"tides":"almanac"}}"#).unwrap();
        assert_eq!(Config::new(path).string("appearance.tides"), "lowrise");
    }

    #[test]
    fn set_persists_sorted_user_values() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell.json");
        let config = Config::new(path.clone());
        assert_eq!(config.string("appearance.tides"), "lowrise");
        let seen = Rc::new(RefCell::new(Vec::new()));
        let s = seen.clone();
        config.connect_changed(move |k| s.borrow_mut().push(k.to_owned()));
        config.set("taskbar.alignment", "center");
        config.set("taskbar.alignment", "center");
        assert_eq!(*seen.borrow(), vec!["taskbar.alignment"]);
        let saved: Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
        assert_eq!(saved, json!({"appearance": {"tides": "lowrise"}, "taskbar": {"alignment": "center"}}));
        assert_eq!(Config::new(path).string("taskbar.alignment"), "center");
    }
}
