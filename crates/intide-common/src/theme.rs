//! Light/dark mode and accent color, applied the way GNOME does it.
//!
//! - `org.gnome.desktop.interface color-scheme`: GTK4/libadwaita, portals,
//!   Firefox, Chromium/Electron.
//! - `gtk-theme`: GTK3 apps (adw-gtk3 / adw-gtk3-dark when installed).
//! - `icon-theme`: Intide, Papirus and breeze follow the mode if one of them is in use.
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

fn settings_from_source(source: &gio::SettingsSchemaSource, iface: &str) -> Option<gio::Settings> {
    let schema = source.lookup(iface, true)?;
    Some(gio::Settings::new_full(&schema, None::<&gio::SettingsBackend>, None))
}

/// `None` when the GNOME schemas are not installed; callers fall back to defaults.
pub fn settings() -> Option<gio::Settings> {
    settings_from_source(&gio::SettingsSchemaSource::default()?, IFACE)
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
    settings().is_some_and(|s| s.string("color-scheme") == "prefer-dark")
}

/// The variant of the Intide icon theme for the mode, if `current` is one of them.
pub(crate) fn intide_icons(current: &str, dark: bool) -> Option<&'static str> {
    matches!(current, "Intide" | "Intide-Dark").then_some(if dark { "Intide-Dark" } else { "Intide" })
}

pub fn set_dark(dark: bool) -> Result<(), labwc_config::Error> {
    if let Some(s) = settings() {
        let _ = s.set_string("color-scheme", if dark { "prefer-dark" } else { "prefer-light" });
        let gtk = s.string("gtk-theme");
        if gtk.starts_with("adw-gtk3") || matches!(gtk.as_str(), "Adwaita" | "Adwaita-dark" | "Default") {
            let want = if dark { "adw-gtk3-dark" } else { "adw-gtk3" };
            let theme = if theme_exists(want) { want } else if dark { "Adwaita-dark" } else { "Adwaita" };
            let _ = s.set_string("gtk-theme", theme);
        }
        // The default holds in Intide sessions only. Writing it, or its dark
        // variant, would make it the choice for every other desktop too.
        let chosen = || s.user_value("icon-theme").and_then(|v| v.get::<String>());
        let icons = chosen().unwrap_or_default();
        if let Some(variant) = intide_icons(&icons, dark) {
            let _ = s.set_string("icon-theme", variant);
        } else if icons.starts_with("Papirus") {
            let _ = s.set_string("icon-theme", if dark { "Papirus-Dark" } else { "Papirus" });
        } else if icons.starts_with("breeze") {
            let _ = s.set_string("icon-theme", if dark { "breeze-dark" } else { "breeze" });
        }
        sync_settings_ini(&s.string("gtk-theme"), chosen().as_deref());
    }
    sync_labwc(dark, true)
}

/// Update theme names in existing gtk-3.0/4.0 settings.ini files (only lines
/// that are already there; prefer-dark stays as it is).
fn sync_settings_ini(gtk_theme: &str, icon_theme: Option<&str>) {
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
                    "gtk-icon-theme-name" => icon_theme,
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
    settings()
        .and_then(|s| has_key(&s, "accent-color").then(|| s.string("accent-color").into()))
        .unwrap_or_else(|| "blue".into())
}

pub fn set_accent(name: &str) -> Result<(), labwc_config::Error> {
    if !ACCENTS.contains(&name) {
        return Err(labwc_config::Error::Invalid(format!("Unknown accent: {name}")));
    }
    if let Some(s) = settings() {
        if has_key(&s, "accent-color") {
            let _ = s.set_string("accent-color", name);
        }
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
    let font = settings().map(|s| s.string("font-name")).unwrap_or_default();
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
/// Dark outlines are a dark rim with a faint light edge on the window's edge
/// pixel (labwc-intide two-tone borders); below 2x, where each pixel is twice
/// the size, both tones are softer.
pub fn labwc_palette(dark: bool, accent_name: &str) -> Vec<(&'static str, String)> {
    let (active, inactive) = if dark { ("#202020", "#2b2b2b") } else { ("#ffffff", "#f3f3f3") };
    let text = if dark { "#ffffff" } else { "#000000" };
    let accent = accent_hex(accent_name);
    let mut palette = vec![
        ("active_title_color", active.into()),
        ("inactive_title_color", inactive.into()),
        ("active_border_color", if dark { "#000000a8" } else { "#2626265c" }.into()),
        ("inactive_border_color", if dark { "#00000080" } else { "#36363655" }.into()),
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
    ];
    if dark {
        palette.push(("active_border_inner_color", "#ffffff26".into()));
        palette.push(("inactive_border_inner_color", "#ffffff1a".into()));
        palette.push(("active_border_thin_color", "#0000004d".into()));
        palette.push(("inactive_border_thin_color", "#0000003b".into()));
        palette.push(("active_border_inner_thin_color", "#ffffff1a".into()));
        palette.push(("inactive_border_inner_thin_color", "#ffffff12".into()));
    }
    palette
}

/// Theme name, palette and title font for `dark`, `accent` and a Pango
/// title font string, applied to an open profile (not saved).
pub fn apply_theme(config: &mut LabwcConfig, dark: bool, accent: &str, title_font: &str) -> Result<(), labwc_config::Error> {
    config.initialize_preferences()?;
    if matches!(config.get("labwc", "theme_name").as_deref(), Some("Intide" | "Intide-Dark")) {
        config.set("labwc", "theme_name", if dark { "Intide-Dark" } else { "Intide" })?;
        let palette = labwc_palette(dark, accent);
        let pairs: Vec<(&str, &str)> = palette.iter().map(|(k, v)| (*k, v.as_str())).collect();
        config.sync_palette(&pairs)?;
    } else {
        config.sync_palette(&[])?;
    }
    let (family, size, weight, slant) = font_fields(title_font);
    config.set_title_font(&family, size, weight, slant)
}

/// Bring the labwc profile in line with mode, accent and title font.
pub fn sync_labwc(dark: bool, reload_compositor: bool) -> Result<(), labwc_config::Error> {
    let mut config = LabwcConfig::open()?;
    apply_theme(&mut config, dark, &accent(), &title_font())?;
    config.save_with(reload_compositor)
}

pub fn taskbar_gray(dark: bool) -> u8 {
    if dark { 28 } else { 236 }
}

fn apply_overview_backdrop(config: &mut LabwcConfig, dark: bool) -> Result<(), labwc_config::Error> {
    let gray = taskbar_gray(dark);
    let color = format!("#{gray:02x}{gray:02x}{gray:02x}");
    // Managed by the shell, independently of the selected window theme.
    let key = "overview_background_color";
    if config.get("labwc", key).as_deref() != Some(color.as_str()) {
        config.set("labwc", key, color)?;
    }
    Ok(())
}

pub fn sync_overview_backdrop(dark: bool) -> Result<(), labwc_config::Error> {
    let sync = || {
        let mut config = LabwcConfig::open()?;
        apply_overview_backdrop(&mut config, dark)?;
        config.save()
    };
    match sync() {
        Err(labwc_config::Error::Changed) => sync(),
        result => result,
    }
}

/// Read existing GSettings before compositor startup; no GTK or reload signal.
pub fn initialize_labwc_palette() -> Result<(), labwc_config::Error> {
    let dark = is_dark();
    let mut config = LabwcConfig::open()?;
    apply_theme(&mut config, dark, &accent(), &title_font())?;
    let shell = Config::new(paths::config_dir().join("shell.json"));
    apply_overview_backdrop(&mut config, dark || shell.bool("appearance.dark_shell"))?;
    config.save_with(false)
}

/// Runs in the shell: title bars follow the interface font, or the custom one,
/// whichever process changes them.
pub struct TitleFontSync {
    _settings: Option<gio::Settings>,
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
                        eprintln!("intide: cannot update title bar font: {e}");
                    }
                });
            })
        };
        if let Some(settings) = &settings {
            let q = queue.clone();
            settings.connect_changed(Some("font-name"), move |_, _| q());
        }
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

    use std::fs;
    use std::path::Path;

    const USER: &str = "<labwc_config><!-- user comment --><keyboard><keybind key=\"W-x\"><action name=\"Execute\" command=\"user-command\"/></keybind></keyboard><mouse><default/></mouse><windowRules><windowRule identifier=\"custom*\" serverDecoration=\"no\"/></windowRules></labwc_config>";

    fn profile(rc: &str) -> (tempfile::TempDir, std::path::PathBuf) {
        let dir = tempfile::tempdir().unwrap();
        fs::write(dir.path().join("rc.xml"), rc).unwrap();
        let path = dir.path().to_owned();
        (dir, path)
    }

    fn sync(dir: &Path, dark: bool, accent: &str) {
        let mut c = LabwcConfig::open_at(dir, Some(false)).unwrap();
        apply_theme(&mut c, dark, accent, "Segoe UI 9").unwrap();
        c.save_with(false).unwrap();
    }

    fn get(dir: &Path, key: &str) -> Option<String> {
        LabwcConfig::open_at(dir, Some(false)).unwrap().get("labwc", key)
    }

    fn set(dir: &Path, key: &str, value: &str) {
        let mut c = LabwcConfig::open_at(dir, Some(false)).unwrap();
        c.set("labwc", key, value).unwrap();
        c.save_with(false).unwrap();
    }

    #[test]
    fn overview_backdrop_is_independent_of_window_theme() {
        let (_d, dir) = profile(USER);
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        apply_overview_backdrop(&mut c, true).unwrap();
        c.save_with(false).unwrap();
        sync(&dir, false, "blue");
        assert_eq!(get(&dir, "overview_background_color").as_deref(), Some("#1c1c1c"));
        assert_eq!(get(&dir, "osd_background_color").as_deref(), Some("#f3f3f3"));
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        apply_overview_backdrop(&mut c, false).unwrap();
        c.save_with(false).unwrap();
        assert_eq!(get(&dir, "overview_background_color").as_deref(), Some("#ececec"));
        assert_eq!(get(&dir, "theme_name").as_deref(), Some("Intide"));
    }

    #[test]
    fn defaults_and_user_data_survive() {
        let (_d, dir) = profile(USER);
        sync(&dir, false, "blue");
        let c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        let r = &c.root;
        assert_eq!(r.find_text("theme/name").as_deref(), Some("Intide"));
        assert_eq!(r.find_text("theme/dropShadows").as_deref(), Some("yes"));
        assert_eq!(r.find_text("theme/font[@place='OnScreenDisplay']/size").as_deref(), Some("10"));
        assert_eq!(r.find("windowSwitcher/osd").unwrap().attr("style"), Some("thumbnail"));
        assert_eq!(r.find("keyboard/keybind/action").unwrap().attr("command"), Some("user-command"));
        assert!(r.find("mouse/default").is_some());
        assert_eq!(r.find("windowRules/windowRule").unwrap().attr("serverDecoration"), Some("no"));
        assert!(fs::read_to_string(dir.join("rc.xml")).unwrap().contains("user comment"));
        assert_eq!(c.outline_rules().unwrap().len(), labwc_config::DEFAULT_OUTLINE_PATTERNS.len());
        // Removed defaults are never resurrected.
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        c.set_outline_rules(&[]).unwrap();
        c.save_with(false).unwrap();
        sync(&dir, false, "blue");
        assert!(LabwcConfig::open_at(&dir, Some(false)).unwrap().outline_rules().unwrap().is_empty());
    }

    #[test]
    fn custom_theme_switcher_font_and_external_outlines_preserved() {
        let (_d, dir) = profile("<labwc_config><theme><name>Custom</name><dropShadows>no</dropShadows><font><name>My Font</name><size>14</size></font></theme><windowSwitcher preview=\"yes\"><osd style=\"classic\" output=\"all\"/></windowSwitcher><windowRules><windowRule identifier=\"custom*\" outlineFrame=\"yes\"/></windowRules></labwc_config>");
        sync(&dir, true, "red");
        let c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        assert_eq!(c.get("labwc", "theme_name").as_deref(), Some("Custom"));
        assert_eq!(c.get("labwc", "shadows").as_deref(), Some("false"));
        assert_eq!(c.root.find_text("theme/font/name").as_deref(), Some("My Font"));
        assert_eq!(c.root.find("windowSwitcher").unwrap().attr("preview"), Some("yes"));
        assert_eq!(c.get("labwc", "switcher_style").as_deref(), Some("classic"));
        assert_eq!(c.root.find("windowRules/windowRule").unwrap().attrs.len(), 2);
        assert!(c.outline_rules().unwrap().is_empty());
        assert!(!dir.join("themerc-override").exists());
    }

    #[test]
    fn only_intide_icons_are_paired() {
        for name in ["Intide", "Intide-Dark"] {
            assert_eq!(intide_icons(name, true), Some("Intide-Dark"));
            assert_eq!(intide_icons(name, false), Some("Intide"));
        }
        assert_eq!(intide_icons("Papirus", true), None);
    }

    #[test]
    fn missing_schema_falls_back() {
        if std::env::var_os("INTIDE_TEST_MISSING_SCHEMA").is_none() {
            let dir = tempfile::tempdir().unwrap();
            let status = std::process::Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "theme::tests::missing_schema_falls_back", "--nocapture"])
                .env("INTIDE_TEST_MISSING_SCHEMA", "1")
                .env("HOME", dir.path())
                .env("XDG_CONFIG_HOME", dir.path())
                .env("XDG_DATA_HOME", dir.path())
                .env("XDG_DATA_DIRS", dir.path())
                .env("XDG_CACHE_HOME", dir.path())
                .env("GSETTINGS_BACKEND", "memory")
                .env_remove("GSETTINGS_SCHEMA_DIR")
                .status()
                .unwrap();
            assert!(status.success());
            return;
        }
        assert!(settings().is_none());
        assert!(!is_dark());
        assert_eq!(accent(), "blue");
        assert_eq!(title_font(), "Segoe UI 9");
    }

    #[test]
    fn custom_theme_removes_only_owned_palette() {
        let (_d, dir) = profile(USER);
        let user = "# user override\nmenu.border.width:7\nwindow.active.title.bg.color:#abcdef\n";
        let over = dir.join("themerc-override");
        fs::write(&over, user).unwrap();
        sync(&dir, true, "red");
        assert_eq!(get(&dir, "active_title_color").as_deref(), Some("#abcdef"));
        assert!(fs::read_to_string(&over).unwrap().contains("# intide:palette "));
        set(&dir, "theme_name", "Custom");
        // A user-edited owned entry and an unmarked duplicate both survive cleanup.
        let mut text = fs::read_to_string(&over).unwrap().replace("\nosd.bg.color:#2b2b2b\n", "\nosd.bg.color:#123456\n");
        text.push_str("window.inactive.border.color: #112233\n");
        fs::write(&over, text).unwrap();
        sync(&dir, false, "red");
        let expected = format!("{user}osd.bg.color:#123456\nwindow.inactive.border.color: #112233\n");
        assert_eq!(fs::read_to_string(&over).unwrap(), expected);
        assert_eq!(get(&dir, "theme_name").as_deref(), Some("Custom"));
        sync(&dir, true, "red");
        assert_eq!(fs::read_to_string(&over).unwrap(), expected);
    }

    #[test]
    fn unmarked_legacy_palette_is_not_claimed_or_deleted() {
        let (_d, dir) = profile(USER);
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        for (k, v) in labwc_palette(true, "red") {
            c.set("labwc", k, v).unwrap(); // earlier ports wrote these without markers
        }
        c.save_with(false).unwrap();
        let over = dir.join("themerc-override");
        let legacy = fs::read_to_string(&over).unwrap();
        sync(&dir, false, "purple");
        assert_eq!(fs::read_to_string(&over).unwrap(), legacy);
        set(&dir, "theme_name", "Custom");
        sync(&dir, false, "purple");
        assert_eq!(fs::read_to_string(&over).unwrap(), legacy);
        assert_eq!(get(&dir, "theme_name").as_deref(), Some("Custom"));
    }

    #[test]
    fn same_value_override_relinquishes_ownership() {
        let (_d, dir) = profile(USER);
        sync(&dir, true, "red");
        let key = "classic_selection_background_color"; // last generated entry
        let value = get(&dir, key).unwrap();
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        c.set("labwc", key, &value).unwrap();
        c.set("labwc", "theme_name", "Custom").unwrap();
        c.save_with(false).unwrap();
        sync(&dir, false, "red");
        assert_eq!(fs::read_to_string(dir.join("themerc-override")).unwrap(),
            format!("osd.window-switcher.style-classic.item.active.bg.color:{value}\n"));
    }

    #[test]
    fn edited_generated_value_becomes_user_override() {
        let (_d, dir) = profile(USER);
        sync(&dir, true, "red");
        let over = dir.join("themerc-override");
        let text = fs::read_to_string(&over).unwrap().replace("\nwindow.active.title.bg.color:#202020\n", "\nwindow.active.title.bg.color:#123456\n");
        fs::write(&over, text).unwrap();
        sync(&dir, false, "purple");
        assert_eq!(get(&dir, "active_title_color").as_deref(), Some("#123456"));
        assert_eq!(get(&dir, "inactive_title_color").as_deref(), Some("#f3f3f3"));
        assert_eq!(get(&dir, "switcher_selection_color").as_deref(), Some(accent_hex("purple")));
        let text = fs::read_to_string(&over).unwrap();
        assert!(!text.contains("# intide:palette window.active.title.bg.color:"));
        assert_eq!(text.matches("window.active.title.bg.color:").count(), 1);
    }

    #[test]
    fn palette_modes() {
        for (dark, name, bg, inactive, border, fg) in [
            (false, "Intide", "#ffffff", "#f3f3f3", "#2626265c", "#000000"),
            (true, "Intide-Dark", "#202020", "#2b2b2b", "#000000a8", "#ffffff"),
        ] {
            let (_d, dir) = profile(USER);
            sync(&dir, dark, "purple");
            assert_eq!(get(&dir, "theme_name").as_deref(), Some(name));
            assert_eq!(get(&dir, "active_title_color").as_deref(), Some(bg));
            assert_eq!(get(&dir, "inactive_title_color").as_deref(), Some(inactive));
            assert_eq!(get(&dir, "active_border_color").as_deref(), Some(border));
            // Two-tone outlines only in dark mode; light mode removes the inner colour.
            assert_eq!(get(&dir, "active_border_inner_color").is_some(), dark);
            assert_eq!(get(&dir, "active_border_inner_thin_color").is_some(), dark);
            assert_eq!(get(&dir, "active_border_thin_color").is_some(), dark);
            assert_eq!(get(&dir, "inactive_text_color"), Some(format!("{fg}66")));
            assert_eq!(get(&dir, "switcher_selection_color").as_deref(), Some(accent_hex("purple")));
        }
    }

    #[test]
    fn title_font_follows_generic_font_and_is_idempotent() {
        let (_d, dir) = profile("<labwc_config><theme><font name=\"sans\" size=\"9\"/></theme></labwc_config>");
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        c.set_title_font("Roboto", 9.5, "semibold", "italic").unwrap();
        c.save_with(false).unwrap();
        let c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        let fonts = c.root.find_all("theme/font");
        assert_eq!(fonts.len(), 3);
        assert_eq!(fonts[0].attr("place"), None); // the generic attribute font stays first
        assert_eq!(fonts[1].find_text("size").as_deref(), Some("9.5"));
        let mut c = LabwcConfig::open_at(&dir, Some(false)).unwrap();
        c.set_title_font("Roboto", 9.5, "semibold", "italic").unwrap();
        assert!(!c.is_dirty());
        for (family, size, weight, slant) in [("", 9.0, "normal", "normal"), ("A", 0.0, "normal", "normal"), ("A", 9.0, "fat", "normal"), ("A", 9.0, "normal", "upright")] {
            assert!(c.set_title_font(family, size, weight, slant).is_err());
        }
    }

    #[test]
    fn fonts() {
        assert_eq!(font_fields("Inter Bold 10"), ("Inter".into(), 10.0, "bold", "normal"));
        assert_eq!(font_fields("Segoe UI Semi-Bold Italic 9.5"), ("Segoe UI".into(), 9.5, "semibold", "italic"));
        assert_eq!(font_fields(""), ("Sans".into(), 9.0, "normal", "normal"));
    }
}
