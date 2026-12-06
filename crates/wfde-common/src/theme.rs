//! Light/dark mode and accent color, applied the way GNOME does it.
//!
//! - `org.gnome.desktop.interface color-scheme`: GTK4/libadwaita, portals,
//!   Firefox, Chromium/Electron.
//! - `gtk-theme`: GTK3 apps (adw-gtk3 / adw-gtk3-dark when installed).
//! - `icon-theme`: Papirus / breeze follow the mode if one of them is in use.
//! - gtk-3.0/4.0 settings.ini: if they name a theme, it follows too.
//! - labwc: theme name, decoration palette and title bar font.
//!
//! Light mode is written as "prefer-light", not "default": the portal turns
//! "default" into "no preference", which apps may resolve from other hints.

use std::cell::Cell;
use std::fs;
use std::path::PathBuf;
use std::rc::Rc;
use std::time::Duration;

use gio::prelude::*;

use crate::config::Config;
use crate::labwc_config::{self, LabwcConfig};
use crate::paths;

pub const IFACE: &str = "org.gnome.desktop.interface";

pub const ACCENTS: &[&str] = &["blue", "teal", "green", "yellow", "orange", "red", "pink", "purple", "slate"];
pub const ACCENT_HEX: &[(&str, &str)] = &[
    ("blue", "#3584e4"), ("teal", "#2190a4"), ("green", "#3a944a"), ("yellow", "#c88800"),
    ("orange", "#ed5b00"), ("red", "#e62d42"), ("pink", "#d56199"), ("purple", "#9141ac"),
    ("slate", "#6f8396"),
];

pub fn accent_hex(name: &str) -> &'static str {
    ACCENT_HEX.iter().find(|(n, _)| *n == name).map(|(_, h)| *h).unwrap_or("#3584e4")
}

pub fn settings() -> gio::Settings {
    gio::Settings::new(IFACE)
}

fn has_key(settings: &gio::Settings, key: &str) -> bool {
    settings.settings_schema().is_some_and(|s| s.has_key(key))
}

fn theme_exists(name: &str) -> bool {
    let mut dirs = vec![paths::home().join(".themes"), paths::xdg_data_home().join("themes")];
    dirs.extend(glib::system_data_dirs().into_iter().map(|d| d.join("themes")));
    dirs.iter().any(|d| d.join(name).is_dir())
}

pub fn is_dark() -> bool {
    settings().string("color-scheme") == "prefer-dark"
}

pub fn set_dark(dark: bool) -> Result<(), labwc_config::Error> {
    let s = settings();
    let _ = s.set_string("color-scheme", if dark { "prefer-dark" } else { "prefer-light" });
    let gtk = s.string("gtk-theme");
    if gtk.starts_with("adw-gtk3") || matches!(gtk.as_str(), "Adwaita" | "Adwaita-dark" | "Default") {
        let want = if dark { "adw-gtk3-dark" } else { "adw-gtk3" };
        let theme = if theme_exists(want) { want } else if dark { "Adwaita-dark" } else { "Adwaita" };
        let _ = s.set_string("gtk-theme", theme);
    }
    let icons = s.string("icon-theme");
    if icons.starts_with("Papirus") {
        let _ = s.set_string("icon-theme", if dark { "Papirus-Dark" } else { "Papirus" });
    } else if icons.starts_with("breeze") {
        let _ = s.set_string("icon-theme", if dark { "breeze-dark" } else { "breeze" });
    }
    sync_settings_ini(&s.string("gtk-theme"), &s.string("icon-theme"));
    sync_labwc(dark, true)
}

/// Update theme names in existing gtk-3.0/4.0 settings.ini files (only lines
/// that are already there; prefer-dark stays as it is).
fn sync_settings_ini(gtk_theme: &str, icon_theme: &str) {
    for sub in ["gtk-3.0", "gtk-4.0"] {
        let path: PathBuf = paths::xdg_config_home().join(sub).join("settings.ini");
        let Ok(text) = fs::read_to_string(&path) else { continue };
        let mut changed = false;
        let lines: Vec<String> = text
            .lines()
            .map(|line| {
                let key = line.split('=').next().unwrap_or_default().trim();
                let new = match key {
                    "gtk-theme-name" => Some(gtk_theme),
                    "gtk-icon-theme-name" => Some(icon_theme),
                    _ => None,
                };
                match new {
                    Some(v) if line != format!("{key}={v}") => {
                        changed = true;
                        format!("{key}={v}")
                    }
                    _ => line.to_owned(),
                }
            })
            .collect();
        if changed {
            let _ = fs::write(&path, lines.join("\n") + "\n");
        }
    }
}

pub fn accent() -> String {
    let s = settings();
    if has_key(&s, "accent-color") { s.string("accent-color").into() } else { "blue".into() }
}

pub fn set_accent(name: &str) -> Result<(), labwc_config::Error> {
    if !ACCENTS.contains(&name) {
        return Err(labwc_config::Error::Invalid(format!("Unknown accent: {name}")));
    }
    let s = settings();
    if has_key(&s, "accent-color") {
        let _ = s.set_string("accent-color", name);
    }
    sync_labwc(is_dark(), true)
}

/// Pango font string for title bars: the interface font unless the user chose
/// a custom one (Settings → Themes & fonts → Window frames).
pub fn title_font() -> String {
    let config = Config::get();
    let custom = config.string("appearance.title_font");
    let follow = config.value("appearance.title_font_follow").and_then(|v| v.as_bool()).unwrap_or(true);
    if !follow && !custom.is_empty() {
        return custom;
    }
    let font = settings().string("font-name");
    if font.is_empty() { "Segoe UI 9".into() } else { font.into() }
}

const PANGO_WEIGHTS: &[(i32, &str)] = &[
    (100, "thin"), (200, "ultralight"), (300, "light"), (350, "semilight"), (380, "book"),
    (400, "normal"), (500, "medium"), (600, "semibold"), (700, "bold"), (800, "ultrabold"),
    (900, "heavy"), (1000, "ultraheavy"),
];

/// (family, size in points, labwc weight, labwc slant) of a Pango font string.
pub fn font_fields(description: &str) -> (String, f64, &'static str, &'static str) {
    let desc = pango::FontDescription::from_string(description);
    let family = desc.family().map(|f| f.to_string()).filter(|f| !f.is_empty()).unwrap_or_else(|| "Sans".into());
    let mut size = if desc.size() != 0 { desc.size() as f64 / pango::SCALE as f64 } else { 9.0 };
    if desc.is_size_absolute() {
        size = size * 72.0 / 96.0; // device pixels at 96 dpi to points
    }
    let weight = desc.weight().into_glib();
    let name = PANGO_WEIGHTS.iter().min_by_key(|(w, _)| (w - weight).abs()).map(|(_, n)| *n).unwrap_or("normal");
    let slant = match desc.style() {
        pango::Style::Italic => "italic",
        pango::Style::Oblique => "oblique",
        _ => "normal",
    };
    let size = ((size * 10.0).round() / 10.0).clamp(1.0, 72.0);
    (family, size, name, slant)
}

/// Windeco Win11 colors; accent highlights native Alt+Tab, not every caption.
pub fn labwc_palette(dark: bool, accent_name: &str) -> Vec<(&'static str, String)> {
    let (active, inactive) = if dark { ("#202020", "#2b2b2b") } else { ("#ffffff", "#f3f3f3") };
    let text = if dark { "#ffffff" } else { "#000000" };
    let accent = accent_hex(accent_name);
    vec![
        ("active_title_color", active.into()),
        ("inactive_title_color", inactive.into()),
        ("active_border_color", if dark { "#5a5a5ac0" } else { "#2626265c" }.into()),
        ("inactive_border_color", if dark { "#545454b4" } else { "#36363655" }.into()),
        ("active_text_color", text.into()),
        ("inactive_text_color", format!("{text}66")),
        ("active_button_color", text.into()),
        ("inactive_button_color", format!("{text}66")),
        ("osd_background_color", inactive.into()),
        ("osd_text_color", text.into()),
        ("osd_border_color", if dark { "#545454" } else { "#d0d0d0" }.into()),
        ("switcher_selection_color", accent.into()),
        ("switcher_selection_background_color", format!("{text}1a")),
        ("classic_selection_color", accent.into()),
        ("classic_selection_background_color", format!("{text}1a")),
    ]
}

/// Bring the labwc profile in line with mode, accent and title font.
pub fn sync_labwc(dark: bool, reload_compositor: bool) -> Result<(), labwc_config::Error> {
    let mut config = LabwcConfig::open()?;
    config.initialize_preferences()?;
    if matches!(config.get("labwc", "theme_name").as_deref(), Some("WFDE" | "WFDE-Dark")) {
        config.set("labwc", "theme_name", if dark { "WFDE-Dark" } else { "WFDE" })?;
        let palette = labwc_palette(dark, &accent());
        let pairs: Vec<(&str, &str)> = palette.iter().map(|(k, v)| (*k, v.as_str())).collect();
        config.sync_palette(&pairs)?;
    } else {
        config.sync_palette(&[])?;
    }
    let (family, size, weight, slant) = font_fields(&title_font());
    config.set_title_font(&family, size, weight, slant)?;
    config.save_with(reload_compositor)
}

/// Read existing GSettings before compositor startup; no GTK or reload signal.
pub fn initialize_labwc_palette() -> Result<(), labwc_config::Error> {
    sync_labwc(is_dark(), false)
}

/// Runs in the shell: title bars follow the interface font, or the custom one,
/// whichever process changes them.
pub struct TitleFontSync {
    _settings: gio::Settings,
}

impl TitleFontSync {
    pub fn new() -> TitleFontSync {
        let settings = settings();
        let pending = Rc::new(Cell::new(false));
        let queue = {
            let pending = pending.clone();
            Rc::new(move || {
                if pending.replace(true) {
                    return;
                }
                let pending = pending.clone();
                glib::timeout_add_local_once(Duration::from_millis(150), move || {
                    pending.set(false);
                    if let Err(e) = sync_labwc(is_dark(), true) {
                        eprintln!("wfde: cannot update title bar font: {e}");
                    }
                });
            })
        };
        let q = queue.clone();
        settings.connect_changed(Some("font-name"), move |_, _| q());
        Config::get().connect_changed(move |key| {
            if key.starts_with("appearance.title_font") {
                queue();
            }
        });
        TitleFontSync { _settings: settings }
    }
}

impl Default for TitleFontSync {
    fn default() -> Self {
        Self::new()
    }
}

use glib::translate::IntoGlib;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fonts() {
        assert_eq!(font_fields("Inter Bold 10"), ("Inter".into(), 10.0, "bold", "normal"));
        assert_eq!(font_fields("Segoe UI Semi-Bold Italic 9.5"), ("Segoe UI".into(), 9.5, "semibold", "italic"));
        assert_eq!(font_fields(""), ("Sans".into(), 9.0, "normal", "normal"));
    }
}
