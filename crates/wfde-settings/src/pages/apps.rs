//! Apps: default apps and startup apps.

use std::collections::BTreeMap;
use std::path::PathBuf;

use adw::prelude::*;
use gio_unix::prelude::*;
use gtk::{gio, glib};

use crate::widgets as w;

/// (title, main type, extra types, icon)
const ROLES: &[(&str, &str, &[&str], &str)] = &[
    ("Web browser", "x-scheme-handler/https", &["x-scheme-handler/http", "text/html"], "web-browser-symbolic"),
    ("Email", "x-scheme-handler/mailto", &[], "mail-unread-symbolic"),
    ("File manager", "inode/directory", &[], "system-file-manager-symbolic"),
    ("Music player", "audio/mpeg", &["audio/flac", "audio/x-vorbis+ogg", "audio/ogg", "audio/x-wav"], "audio-x-generic-symbolic"),
    ("Video player", "video/mp4", &["video/x-matroska", "video/webm", "video/x-msvideo"], "video-x-generic-symbolic"),
    ("Photo viewer", "image/jpeg", &["image/png", "image/webp", "image/gif"], "image-x-generic-symbolic"),
    ("Text editor", "text/plain", &[], "text-x-generic-symbolic"),
    ("PDF reader", "application/pdf", &[], "x-office-document-symbolic"),
];

pub fn default_apps() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, Some("Set defaults for applications"), None);
    for (title, main, extra, icon) in ROLES {
        let apps = gio::AppInfo::all_for_type(main);
        if apps.is_empty() {
            continue;
        }
        let r = adw::ComboRow::new();
        r.set_use_markup(false);
        r.set_title(title);
        r.add_prefix(&gtk::Image::from_icon_name(icon));
        let names: Vec<String> = apps.iter().map(|a| a.display_name().to_string()).collect();
        let refs: Vec<&str> = names.iter().map(String::as_str).collect();
        r.set_model(Some(&gtk::StringList::new(&refs)));
        if let Some(cur) = gio::AppInfo::default_for_type(main, false) {
            if let Some(i) = apps.iter().position(|a| a.id() == cur.id()) {
                r.set_selected(i as u32);
            }
        }
        let types: Vec<String> = std::iter::once(main.to_string()).chain(extra.iter().map(|e| e.to_string())).collect();
        r.connect_selected_notify(move |row| {
            if let Some(a) = apps.get(row.selected() as usize) {
                for t in &types {
                    let _ = a.set_as_default_for_type(t);
                }
            }
        });
        g.add(&r);
    }
    let g2 = w::group(&p, Some("Terminal and tools"), Some("Commands used by Start, the Win+X menu and keyboard shortcuts"));
    w::entry_row(&g2, "Terminal command (empty: automatic)", w::config_string("commands.terminal"));
    w::entry_row(&g2, "Task manager command (empty: automatic)", w::config_string("commands.task_manager"));
    w::entry_row(&g2, "Lock screen command", w::config_string("commands.lock"));
    p
}

fn autostart_entries() -> BTreeMap<String, PathBuf> {
    let mut seen = BTreeMap::new();
    let mut dirs: Vec<PathBuf> = glib::system_config_dirs().into_iter().rev().map(|d| d.join("autostart")).collect();
    dirs.push(glib::user_config_dir().join("autostart"));
    for d in dirs {
        let Ok(read) = std::fs::read_dir(&d) else { continue };
        for e in read.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            if name.ends_with(".desktop") {
                seen.insert(name, e.path());
            }
        }
    }
    seen
}

/// (enabled, note when not started in this desktop)
fn enabled(path: &PathBuf) -> (bool, Option<&'static str>) {
    let kf = glib::KeyFile::new();
    if kf.load_from_file(path, glib::KeyFileFlags::NONE).is_err() {
        return (false, None);
    }
    let hidden = kf.boolean("Desktop Entry", "Hidden").ok();
    let gnome = kf.boolean("Desktop Entry", "X-GNOME-Autostart-enabled").ok();
    let on = hidden != Some(true) && gnome != Some(false);
    let desktops: Vec<String> = std::env::var("XDG_CURRENT_DESKTOP").unwrap_or_else(|_| "wfde".into()).split(':').map(str::to_owned).collect();
    if let Ok(only) = kf.string_list("Desktop Entry", "OnlyShowIn") {
        if !only.is_empty() && !only.iter().any(|o| desktops.iter().any(|d| d == o.as_str())) {
            return (on, Some("Not started in this desktop"));
        }
    }
    (on, None)
}

pub fn startup() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, Some("Startup apps"), Some("Apps that start when you sign in"));
    let user_dir = glib::user_config_dir().join("autostart");
    for (name, path) in autostart_entries() {
        let Some(info) = gio_unix::DesktopAppInfo::from_filename(&path) else { continue };
        let (on, note) = enabled(&path);
        let r = adw::SwitchRow::new();
        r.set_use_markup(false);
        r.set_title(&info.display_name());
        let subtitle = note.map(str::to_owned).or_else(|| info.description().map(|d| d.to_string())).unwrap_or_default();
        r.set_subtitle(&subtitle);
        r.set_active(on);
        let icon = gtk::Image::from_gicon(&info.icon().unwrap_or_else(|| gio::ThemedIcon::new("application-x-executable").upcast()));
        icon.set_pixel_size(24);
        r.add_prefix(&icon);
        if note.is_some() {
            r.set_sensitive(false);
        }
        let user_dir = user_dir.clone();
        r.connect_active_notify(move |row| {
            let _ = std::fs::create_dir_all(&user_dir);
            let kf = glib::KeyFile::new();
            if kf.load_from_file(&path, glib::KeyFileFlags::KEEP_COMMENTS | glib::KeyFileFlags::KEEP_TRANSLATIONS).is_err() {
                return;
            }
            kf.set_boolean("Desktop Entry", "Hidden", !row.is_active());
            kf.set_boolean("Desktop Entry", "X-GNOME-Autostart-enabled", row.is_active());
            if let Err(e) = kf.save_to_file(user_dir.join(&name)) {
                w::toast(row, &e.to_string());
            }
        });
        g.add(&r);
    }
    p
}
