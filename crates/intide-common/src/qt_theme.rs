//! Light/dark color schemes for Qt and KDE apps.
//!
//! KDE apps (and Qt apps using Intide's "intide" platform theme) take their palette
//! from `~/.config/kdeglobals`. Plasma's color settings copy the chosen
//! `.colors` file into kdeglobals and broadcast
//! `org.kde.KGlobalSettings.notifyChange(PaletteChanged)`; running apps then
//! reload the palette. Intide does the same whenever light/dark mode, the chosen
//! schemes, the accent color, the icon theme or the window frame colors
//! change, so the dark mode toggle recolors open KDE apps and their toolbar
//! area matches the title bar. The interface and monospace fonts are copied
//! too, as Plasma's font settings would (FontChanged).

use std::cell::Cell;
use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::Duration;

use gio::prelude::*;

use crate::config::Config;
use crate::labwc_config::{self, LabwcConfig};
use crate::{paths, theme};

pub const DEFAULT_LIGHT: &str = "IntideLight";
pub const DEFAULT_DARK: &str = "IntideDark";

// KGlobalSettings::ChangeType
const PALETTE_CHANGED: i32 = 0;
const FONT_CHANGED: i32 = 1;

/// kdeglobals `[General]` font keys, the ones Plasma's font settings write.
const FONT_KEYS: &[&str] = &["font", "menuFont", "toolBarFont", "smallestReadableFont", "fixed"];
const OWNED_PREFIXES: &[&str] = &["Colors:", "ColorEffects:"];
const OWNED_GROUPS: &[&str] = &["WM"];
const PLUGIN_NAME: &str = "libintide-platformtheme.so";
const PLUGIN_DIRS: &[&str] = &[
    "/usr/lib/qt6/plugins", "/usr/lib64/qt6/plugins",
    "/usr/lib/x86_64-linux-gnu/qt6/plugins", "/usr/lib/aarch64-linux-gnu/qt6/plugins",
];
/// Earlier versions generated .colors files for KColorSchemeManager; they carry
/// one of these marks and are removed (files without it belong to the user).
const GENERATED_MARKS: &[&str] = &["X-Intide-Generated=true", "X-WFDE-Generated=true"];

pub type Rgb = (u8, u8, u8);

/// A KConfig file as `[(group or None, raw lines)]`, so unrelated content survives.
pub type Groups = Vec<(Option<String>, Vec<String>)>;

// ---- discovery -------------------------------------------------------------

/// Search order: user data dir first (it overrides), then system dirs, then
/// the copy shipped in Intide's data dir.
pub fn scheme_dirs() -> Vec<PathBuf> {
    let mut dirs = vec![paths::xdg_data_home().join("color-schemes")];
    dirs.extend(glib::system_data_dirs().into_iter().map(|d| d.join("color-schemes")));
    dirs.push(paths::data_path("color-schemes"));
    let mut unique = Vec::new();
    for d in dirs {
        if !unique.contains(&d) {
            unique.push(d);
        }
    }
    unique
}

/// `{scheme id: (display name, path)}` for every .colors file, first match wins.
pub fn schemes(dirs: &[PathBuf]) -> BTreeMap<String, (String, PathBuf)> {
    let mut found = BTreeMap::new();
    for d in dirs {
        let Ok(read) = fs::read_dir(d) else { continue };
        let mut names: Vec<String> = read.filter_map(|e| e.ok()).map(|e| e.file_name().to_string_lossy().into_owned()).collect();
        names.sort();
        for file_name in names {
            let Some(id) = file_name.strip_suffix(".colors") else { continue };
            if found.contains_key(id) {
                continue;
            }
            let path = d.join(&file_name);
            let Ok(text) = fs::read_to_string(&path) else { continue };
            let name = entry(&parse(&text), "General", "Name").filter(|n| !n.is_empty()).unwrap_or_else(|| id.to_owned());
            found.insert(id.to_owned(), (name, path));
        }
    }
    found
}

/// True when Intide's Qt 6 platform theme plugin is installed.
pub fn platform_theme_available() -> bool {
    let env = std::env::var("QT_PLUGIN_PATH").unwrap_or_default();
    env.split(':')
        .filter(|p| !p.is_empty())
        .chain(PLUGIN_DIRS.iter().copied())
        .any(|d| Path::new(d).join("platformthemes").join(PLUGIN_NAME).is_file())
}

pub enum PlatformThemeStatus {
    Ok,
    Missing,
    Other(String),
    Relogin,
}

pub fn platform_theme_status() -> PlatformThemeStatus {
    let current = std::env::var("QT_QPA_PLATFORMTHEME").unwrap_or_default();
    if current == "intide" {
        PlatformThemeStatus::Ok
    } else if !platform_theme_available() {
        PlatformThemeStatus::Missing
    } else if !current.is_empty() {
        PlatformThemeStatus::Other(current)
    } else {
        PlatformThemeStatus::Relogin
    }
}

// ---- KConfig files -----------------------------------------------------------

pub fn parse(text: &str) -> Groups {
    let mut groups: Groups = vec![(None, Vec::new())];
    for line in text.lines() {
        let s = line.trim();
        if s.starts_with('[') && s.ends_with(']') && !s.starts_with("[$") {
            groups.push((Some(s[1..s.len() - 1].to_owned()), Vec::new()));
        } else {
            groups.last_mut().unwrap().1.push(line.to_owned());
        }
    }
    groups
}

pub fn serialize(groups: &Groups) -> String {
    let mut out: Vec<String> = Vec::new();
    for (name, lines) in groups {
        let mut end = lines.len();
        while end > 0 && lines[end - 1].trim().is_empty() {
            end -= 1;
        }
        let lines = &lines[..end];
        match name {
            None => {
                if !lines.is_empty() {
                    out.extend(lines.iter().cloned());
                    out.push(String::new());
                }
            }
            Some(name) => {
                out.push(format!("[{name}]"));
                out.extend(lines.iter().cloned());
                out.push(String::new());
            }
        }
    }
    if out.is_empty() {
        return String::new();
    }
    out.join("\n").trim_end_matches('\n').to_owned() + "\n"
}

/// `[(key, value)]` of a group (keys keep KConfig suffixes like `[$e]`).
pub fn entries(groups: &Groups, name: &str) -> Vec<(String, String)> {
    let mut result = Vec::new();
    for (g, lines) in groups {
        if g.as_deref() != Some(name) {
            continue;
        }
        for line in lines {
            let s = line.trim();
            if s.is_empty() || s.starts_with('#') {
                continue;
            }
            if let Some((k, v)) = s.split_once('=') {
                result.push((k.trim().to_owned(), v.trim().to_owned()));
            }
        }
    }
    result
}

fn entry(groups: &Groups, group: &str, key: &str) -> Option<String> {
    entries(groups, group).into_iter().rev().find(|(k, _)| k == key).map(|(_, v)| v)
}

pub fn set_key(groups: &mut Groups, group: &str, key: &str, value: &str) {
    for (g, lines) in groups.iter_mut() {
        if g.as_deref() != Some(group) {
            continue;
        }
        for line in lines.iter_mut() {
            if line.contains('=') && line.split('=').next().unwrap().trim() == key {
                *line = format!("{key}={value}");
                return;
            }
        }
        while lines.last().is_some_and(|l| l.trim().is_empty()) {
            lines.pop();
        }
        lines.push(format!("{key}={value}"));
        return;
    }
    groups.push((Some(group.to_owned()), vec![format!("{key}={value}")]));
}

fn owned(name: Option<&str>) -> bool {
    name.is_some_and(|n| OWNED_PREFIXES.iter().any(|p| n.starts_with(p)) || OWNED_GROUPS.contains(&n))
}

pub fn rgb(hex: &str) -> Option<Rgb> {
    let h = hex.trim_start_matches('#');
    if h.len() < 6 || !h.is_char_boundary(6) {
        return None;
    }
    let p = |i: usize| u8::from_str_radix(&h[i..i + 2], 16).ok();
    Some((p(0)?, p(2)?, p(4)?))
}

fn darker(c: Rgb, factor: f64) -> Rgb {
    let f = |v: u8| (v as f64 * factor).round().clamp(0.0, 255.0) as u8;
    (f(c.0), f(c.1), f(c.2))
}

fn fmt(c: Rgb) -> String {
    format!("{},{},{}", c.0, c.1, c.2)
}

/// Recolor focus/hover decorations and the selection with the accent, as
/// Plasma's custom accent color does.
pub fn apply_accent(scheme: &Groups, accent_hex: &str) -> Groups {
    let Some(c) = rgb(accent_hex) else { return scheme.clone() };
    scheme
        .iter()
        .map(|(name, lines)| {
            let mut group: Groups = vec![(name.clone(), lines.clone())];
            if let Some(n) = name.as_deref().filter(|n| n.starts_with("Colors:")) {
                set_key(&mut group, n, "DecorationFocus", &fmt(c));
                set_key(&mut group, n, "DecorationHover", &fmt(c));
                if n == "Colors:Selection" {
                    set_key(&mut group, n, "BackgroundNormal", &fmt(c));
                    set_key(&mut group, n, "BackgroundAlternate", &fmt(darker(c, 0.85)));
                }
            }
            group.into_iter().next().unwrap()
        })
        .collect()
}

// ---- fonts --------------------------------------------------------------------

/// A Pango font string as Qt 6's `QFont::toString()`, as kdeglobals stores it.
/// `scale` shrinks the size (smallest readable font).
pub fn qt_font(pango_desc: &str, scale: f64) -> Option<String> {
    if pango_desc.is_empty() {
        return None;
    }
    let d = pango::FontDescription::from_string(pango_desc);
    let family = d.family().map(|f| f.split(',').next().unwrap_or_default().trim().to_owned()).unwrap_or_default();
    if family.is_empty() {
        return None;
    }
    let mut size = d.size() as f64 / pango::SCALE as f64;
    if d.is_size_absolute() {
        size = size * 72.0 / 96.0;
    }
    if size <= 0.0 {
        size = 10.0;
    }
    let size = ((size * scale * 2.0).round() / 2.0).max(1.0);
    let weight = if d.set_fields().contains(pango::FontMask::WEIGHT) {
        glib::translate::IntoGlib::into_glib(d.weight())
    } else {
        400
    };
    // Pango: normal, oblique, italic; Qt: normal, italic, oblique.
    let style = match d.style() {
        pango::Style::Oblique => 2,
        pango::Style::Italic => 1,
        _ => 0,
    };
    let fixed = matches!(family.to_lowercase().as_str(), "monospace" | "mono") as i32;
    Some(format!("{family},{},-1,5,{weight},{style},0,0,{fixed},0,0,0,0,0,0,1", labwc_config::format_g(size)))
}

/// `{[General] key: QFont string}` for the interface and monospace fonts.
pub fn kde_fonts(interface: &str, monospace: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    if let Some(ui) = qt_font(interface, 1.0) {
        for key in ["font", "menuFont", "toolBarFont"] {
            out.push((key.to_owned(), ui.clone()));
        }
        if let Some(small) = qt_font(interface, 0.8) {
            out.push(("smallestReadableFont".to_owned(), small));
        }
    }
    if let Some(mono) = qt_font(monospace, 1.0) {
        out.push(("fixed".to_owned(), mono));
    }
    out
}

// ---- window decoration match --------------------------------------------------
// Breeze paints the toolbar area of KDE apps with the Header colors, right
// below labwc's title bar. Using the title bar colors there makes frame and
// toolbar one surface.

/// (active, inactive) title bar colors of the labwc profile.
pub fn decoration_colors(dark: bool) -> (Rgb, Rgb) {
    let palette = theme::labwc_palette(dark, "blue");
    let default = |key: &str| palette.iter().find(|(k, _)| *k == key).and_then(|(_, v)| rgb(v)).unwrap();
    let mut active = default("active_title_color");
    let mut inactive = default("inactive_title_color");
    if let Ok(config) = LabwcConfig::open() {
        if let Some(c) = config.get("labwc", "active_title_color").and_then(|v| rgb(&v)) {
            active = c;
        }
        if let Some(c) = config.get("labwc", "inactive_title_color").and_then(|v| rgb(&v)) {
            inactive = c;
        }
    }
    (active, inactive)
}

/// Windows' black/white caption text rule.
fn is_dark_bg(c: Rgb) -> bool {
    0.25 * c.0 as f64 + 0.625 * c.1 as f64 + 0.125 * c.2 as f64 <= 128.0
}

fn color(entries: &HashMap<String, String>, key: &str) -> Option<Rgb> {
    let v: Vec<u8> = entries.get(key)?.split(',').take(3).map(|x| x.trim().parse().ok()).collect::<Option<_>>()?;
    (v.len() == 3).then(|| (v[0], v[1], v[2]))
}

fn mix(a: Rgb, b: Rgb, wa: f64) -> Rgb {
    let m = |x: u8, y: u8| (x as f64 * wa + y as f64 * (1.0 - wa)).round() as u8;
    (m(a.0, b.0), m(a.1, b.1), m(a.2, b.2))
}

/// Header and WM colors set to the title bar colors; header text flips to
/// white/black where the scheme's text would not be readable on them.
pub fn apply_decoration(scheme: &Groups, active: Rgb, inactive: Rgb) -> Groups {
    scheme
        .iter()
        .map(|(name, lines)| {
            let mut group: Groups = vec![(name.clone(), lines.clone())];
            let n = name.as_deref().unwrap_or_default();
            let bg = match n {
                "Colors:Header" => Some(active),
                "Colors:Header][Inactive" => Some(inactive),
                _ => None,
            };
            if let Some(bg) = bg {
                let old: HashMap<String, String> = entries(&group, n).into_iter().collect();
                set_key(&mut group, n, "BackgroundNormal", &fmt(bg));
                let fg = color(&old, "ForegroundNormal");
                if fg.is_none_or(|fg| is_dark_bg(fg) == is_dark_bg(bg)) {
                    let caption = if is_dark_bg(bg) { (255, 255, 255) } else { (0, 0, 0) };
                    set_key(&mut group, n, "ForegroundNormal", &fmt(caption));
                    set_key(&mut group, n, "ForegroundInactive", &fmt(mix(caption, bg, 0.6)));
                }
            } else if n == "WM" {
                for (key, bg) in [("active", active), ("inactive", inactive)] {
                    let mut caption = if is_dark_bg(bg) { (255, 255, 255) } else { (0, 0, 0) };
                    if key == "inactive" {
                        caption = mix(caption, bg, 0.4); // drawn at 0x66 alpha
                    }
                    set_key(&mut group, n, &format!("{key}Background"), &fmt(bg));
                    set_key(&mut group, n, &format!("{key}Foreground"), &fmt(caption));
                    set_key(&mut group, n, &format!("{key}Blend"), &fmt(caption));
                }
            }
            group.into_iter().next().unwrap()
        })
        .collect()
}

/// Parsed .colors content with the accent and title bar colors applied.
pub fn compose_scheme(scheme_text: &str, accent_hex: Option<&str>, decoration: Option<(Rgb, Rgb)>) -> Groups {
    let mut scheme = parse(scheme_text);
    if let Some(a) = accent_hex {
        scheme = apply_accent(&scheme, a);
    }
    if let Some((active, inactive)) = decoration {
        scheme = apply_decoration(&scheme, active, inactive);
    }
    scheme
}

pub struct MergeOptions<'a> {
    pub accent_hex: Option<&'a str>,
    pub icon_theme: Option<&'a str>,
    pub decoration: Option<(Rgb, Rgb)>,
    pub fonts: &'a [(String, String)],
}

/// kdeglobals contents with the scheme's colors copied in.
pub fn merge(kdeglobals_text: &str, scheme_id: &str, scheme_text: &str, o: &MergeOptions<'_>) -> String {
    let mut groups: Groups = parse(kdeglobals_text).into_iter().filter(|(g, _)| !owned(g.as_deref())).collect();
    drop_ui_scheme(&mut groups);
    let scheme = compose_scheme(scheme_text, o.accent_hex, o.decoration);
    // Plain keys first, so the color groups always end up last (stable output).
    set_key(&mut groups, "General", "ColorScheme", scheme_id);
    for (key, value) in o.fonts {
        set_key(&mut groups, "General", key, value);
    }
    if let Some(contrast) = entry(&scheme, "KDE", "contrast").filter(|c| !c.is_empty()) {
        set_key(&mut groups, "KDE", "contrast", &contrast);
    }
    if let Some(icons) = o.icon_theme {
        set_key(&mut groups, "Icons", "Theme", icons);
    }
    for (name, lines) in &scheme {
        if owned(name.as_deref()) {
            let kept: Vec<String> = lines.iter().filter(|l| !l.trim().is_empty() && !l.trim().starts_with('#')).cloned().collect();
            groups.push((name.clone(), kept));
        }
    }
    serialize(&groups)
}

/// Removes the `[UiSettings] ColorScheme` earlier versions wrote (always equal
/// to `[General] ColorScheme`). KColorSchemeManager treats that key as the
/// user's own choice and never follows a light/dark switch; Intide's platform
/// theme keeps KDE apps on kdeglobals instead.
fn drop_ui_scheme(groups: &mut Groups) {
    let Some(written) = entry(groups, "General", "ColorScheme").filter(|id| !id.is_empty()) else { return };
    groups.retain_mut(|(name, lines)| {
        if name.as_deref() != Some("UiSettings") {
            return true;
        }
        let before = lines.len();
        lines.retain(|l| !l.split_once('=').is_some_and(|(k, v)| k.trim() == "ColorScheme" && v.trim() == written));
        lines.len() == before || lines.iter().any(|l| !l.trim().is_empty())
    });
}

pub fn kdeglobals_path() -> PathBuf {
    paths::xdg_config_home().join("kdeglobals")
}

/// (scheme id, path) to use, falling back to Intide's own schemes.
pub fn desired(dark: bool, light_id: &str, dark_id: &str) -> Option<(String, PathBuf)> {
    let found = schemes(&scheme_dirs());
    let want = if dark { dark_id } else { light_id };
    let fallback = if dark { DEFAULT_DARK } else { DEFAULT_LIGHT };
    [want, fallback].into_iter().find_map(|id| found.get(id).map(|(_, p)| (id.to_owned(), p.clone())))
}

fn entry_map(text: &str) -> BTreeMap<String, BTreeMap<String, String>> {
    let groups = parse(text);
    let mut out = BTreeMap::new();
    for (g, _) in &groups {
        if let Some(g) = g {
            out.insert(g.clone(), entries(&groups, g).into_iter().collect());
        }
    }
    out
}

/// Groups and keys that differ, for KConfigWatcher's ConfigChanged signal.
/// A missing group maps to an empty key list (all of it changed).
pub fn changed_groups(old: &str, new: &str) -> BTreeMap<String, Vec<String>> {
    let (before, after) = (entry_map(old), entry_map(new));
    let mut changed = BTreeMap::new();
    for (group, entries) in &after {
        let Some(prev) = before.get(group) else {
            changed.insert(group.clone(), Vec::new());
            continue;
        };
        let mut keys: Vec<String> = entries.iter().filter(|(k, v)| prev.get(*k) != Some(*v)).map(|(k, _)| k.clone()).collect();
        keys.extend(prev.keys().filter(|k| !entries.contains_key(*k)).cloned());
        if !keys.is_empty() {
            changed.insert(group.clone(), keys);
        }
    }
    for group in before.keys() {
        if !after.contains_key(group) {
            changed.insert(group.clone(), Vec::new());
        }
    }
    changed
}

fn remove_generated_schemes(dir: &Path) {
    let Ok(read) = fs::read_dir(dir) else { return };
    for e in read.flatten() {
        let path = e.path();
        if path.extension().is_some_and(|x| x == "colors")
            && fs::read_to_string(&path).is_ok_and(|t| t.lines().any(|l| GENERATED_MARKS.contains(&l.trim())))
        {
            let _ = fs::remove_file(path);
        }
    }
}

pub struct Apply<'a> {
    pub dark: bool,
    pub light_id: &'a str,
    pub dark_id: &'a str,
    pub accent_hex: Option<&'a str>,
    pub icon_theme: Option<&'a str>,
    pub decoration: Option<(Rgb, Rgb)>,
    pub fonts: &'a [(String, String)],
}

/// Write kdeglobals and tell running apps. Returns true if anything changed.
pub fn apply(a: &Apply<'_>, path: Option<&Path>, bus: Option<&gio::DBusConnection>) -> std::io::Result<bool> {
    // Before choosing: an old generated file would shadow the bundled scheme.
    remove_generated_schemes(&paths::xdg_data_home().join("color-schemes"));
    let Some((id, scheme_path)) = desired(a.dark, a.light_id, a.dark_id) else { return Ok(false) };
    let path = path.map(Path::to_owned).unwrap_or_else(kdeglobals_path);
    let old = match fs::read_to_string(&path) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(_) => return Ok(false),
    };
    let scheme_text = fs::read_to_string(&scheme_path)?;
    let new = merge(&old, &id, &scheme_text, &MergeOptions {
        accent_hex: a.accent_hex,
        icon_theme: a.icon_theme,
        decoration: a.decoration,
        fonts: a.fonts,
    });
    if new == old {
        return Ok(false);
    }
    crate::fsutil::atomic_write_create(&path, new.as_bytes())?;
    notify(&changed_groups(&old, &new), bus);
    Ok(true)
}

/// Broadcast the signals Plasma sends after changing kdeglobals.
pub fn notify(changed: &BTreeMap<String, Vec<String>>, bus: Option<&gio::DBusConnection>) {
    let owned_bus;
    let bus = match bus {
        Some(b) => b,
        None => match gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE) {
            Ok(b) => {
                owned_bus = b;
                &owned_bus
            }
            Err(_) => return,
        },
    };
    let changed: BTreeMap<String, Vec<Vec<u8>>> = changed
        .iter()
        .map(|(g, keys)| (g.replace("][", "\x1d"), keys.iter().map(|k| k.as_bytes().to_vec()).collect()))
        .collect();
    let fonts_changed = changed.get("General").is_some_and(|keys| keys.iter().any(|k| FONT_KEYS.iter().any(|f| f.as_bytes() == k)));
    let palette_changed = changed.keys().any(|g| g.starts_with("Colors:") || g.starts_with("ColorEffects:") || g == "WM" || g == "KDE");
    let icons_changed = changed.contains_key("Icons");
    let mut signals: Vec<(&str, &str, &str, glib::Variant)> = Vec::new();
    if !changed.is_empty() {
        let dict: HashMap<String, Vec<Vec<u8>>> = changed.clone().into_iter().collect();
        signals.push(("/kdeglobals", "org.kde.kconfig.notify", "ConfigChanged", (dict,).to_variant()));
    }
    if palette_changed || fonts_changed {
        signals.push(("/KGlobalSettings", "org.kde.KGlobalSettings", "notifyChange", (PALETTE_CHANGED, 0i32).to_variant()));
    }
    if fonts_changed {
        signals.push(("/KGlobalSettings", "org.kde.KGlobalSettings", "notifyChange", (FONT_CHANGED, 0i32).to_variant()));
    }
    if icons_changed {
        signals.push(("/KIconLoader", "org.kde.KIconLoader", "iconChanged", (0i32,).to_variant()));
    }
    for (path, iface, name, args) in signals {
        let _ = bus.emit_signal(None, path, iface, name, Some(&args));
    }
}

/// Keeps kdeglobals in step with Intide's mode, schemes, accent, icon theme,
/// fonts and frame colors. Runs in the shell.
pub struct Sync {
    _settings: Option<gio::Settings>,
    _monitor: Option<gio::FileMonitor>,
}

fn sync_now(settings: Option<&gio::Settings>) {
    let config = Config::get();
    let accent = config.bool("appearance.qt_accent").then(|| theme::accent_hex(&theme::accent()));
    let dark = theme::is_dark();
    let icons = settings.map(|s| s.string("icon-theme")).unwrap_or_default();
    // GSettings keeps the name of the default in dark mode (see theme::set_dark).
    let icons = theme::intide_icons(&icons, dark).unwrap_or(&icons);
    let fonts = settings
        .map(|s| kde_fonts(&s.string("font-name"), &s.string("monospace-font-name")))
        .unwrap_or_default();
    let light_id = config.string("appearance.qt_light_scheme");
    let dark_id = config.string("appearance.qt_dark_scheme");
    let result = apply(
        &Apply {
            dark,
            light_id: &light_id,
            dark_id: &dark_id,
            accent_hex: accent,
            icon_theme: Some(icons).filter(|i| !i.is_empty()),
            decoration: Some(decoration_colors(dark)),
            fonts: &fonts,
        },
        None,
        None,
    );
    if let Err(e) = result {
        eprintln!("intide: cannot update kdeglobals: {e}");
    }
}

impl Sync {
    pub fn new() -> Sync {
        let settings = theme::settings();
        let pending = Rc::new(Cell::new(false));
        let queue: Rc<dyn Fn()> = {
            let settings = settings.clone();
            let pending = pending.clone();
            Rc::new(move || {
                // set_dark changes several keys in a row: write once.
                if pending.replace(true) {
                    return;
                }
                let (settings, pending) = (settings.clone(), pending.clone());
                glib::timeout_add_local_once(Duration::from_millis(150), move || {
                    pending.set(false);
                    sync_now(settings.as_ref());
                });
            })
        };
        if let Some(settings) = &settings {
            let schema = settings.settings_schema();
            for key in ["color-scheme", "icon-theme", "accent-color", "font-name", "monospace-font-name"] {
                if schema.as_ref().is_some_and(|s| s.has_key(key)) {
                    let q = queue.clone();
                    settings.connect_changed(Some(key), move |_, _| q());
                }
            }
        }
        let q = queue.clone();
        Config::get().connect_changed(move |k| {
            if k.starts_with("appearance.qt_") {
                q();
            }
        });
        // Frame colors live in the labwc profile's themerc-override.
        let monitor = gio::File::for_path(labwc_config::config_dir().join("themerc-override"))
            .monitor_file(gio::FileMonitorFlags::NONE, gio::Cancellable::NONE)
            .ok();
        if let Some(m) = &monitor {
            let q = queue.clone();
            m.connect_changed(move |_, _, _, _| q());
        }
        sync_now(settings.as_ref());
        Sync { _settings: settings, _monitor: monitor }
    }
}

impl Default for Sync {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SCHEME: &str = "[General]\nName=Test\n\n[Colors:Selection]\nBackgroundNormal=1,2,3\n\n[Colors:Header]\nForegroundNormal=0,0,0\n\n[WM]\nactiveBackground=1,1,1\n\n[KDE]\ncontrast=4\n";

    #[test]
    fn merge_keeps_user_groups() {
        let old = "[General]\nfoo=bar\n\n[Colors:View]\nBackgroundNormal=9,9,9\n";
        let fonts = kde_fonts("Inter 10", "JetBrains Mono 11");
        let out = merge(old, "Test", SCHEME, &MergeOptions {
            accent_hex: Some("#3584e4"),
            icon_theme: Some("Papirus"),
            decoration: Some(((32, 32, 32), (43, 43, 43))),
            fonts: &fonts,
        });
        assert!(out.contains("foo=bar"));
        assert!(!out.contains("9,9,9"));
        assert!(out.contains("ColorScheme=Test"));
        assert!(out.contains("BackgroundNormal=53,132,228"));
        assert!(out.contains("[Colors:Header]\nForegroundNormal=255,255,255\n"));
        assert!(out.contains("BackgroundNormal=32,32,32\nForegroundInactive=166,166,166"));
        assert!(out.contains("font=Inter,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"));
        assert!(out.contains("smallestReadableFont=Inter,8,"));
        assert!(out.contains("[Icons]\nTheme=Papirus"));
        assert!(out.contains("contrast=4"));
        let changed = changed_groups(old, &out);
        assert!(changed["Colors:View"].is_empty());
        assert!(changed["General"].contains(&"ColorScheme".to_owned()));
    }

    fn merge_plain(old: &str) -> String {
        merge(old, "IntideDark", SCHEME, &MergeOptions { accent_hex: None, icon_theme: None, decoration: None, fonts: &[] })
    }

    #[test]
    fn merge_does_not_pin_kde_apps_to_a_scheme() {
        assert!(!merge_plain("").contains("[UiSettings]"));
        // The key an earlier version wrote goes, other keys of the group stay.
        let old = "[General]\nColorScheme=IntideLight\n\n[UiSettings]\nColorScheme=IntideLight\n";
        assert!(!merge_plain(old).contains("UiSettings"));
        let out = merge_plain(&format!("{old}foo=bar\n"));
        assert!(out.contains("[UiSettings]\nfoo=bar\n"));
        assert!(!out.contains("IntideLight"));
        // A scheme the user chose is kept.
        let out = merge_plain("[General]\nColorScheme=IntideLight\n\n[UiSettings]\nColorScheme=Mine\n");
        assert!(out.contains("[UiSettings]\nColorScheme=Mine\n"));
    }

    #[test]
    fn removes_only_generated_schemes() {
        let dir = std::env::temp_dir().join(format!("intide-qt-theme-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        for (name, text) in [
            ("IntideDark.colors", "[General]\nX-Intide-Generated=true\n"),
            ("WFDEDark.colors", "[General]\nX-WFDE-Generated=true\n"),
            ("Mine.colors", "[General]\nName=Mine\n"),
            ("notes.txt", "X-Intide-Generated=true\n"),
        ] {
            fs::write(dir.join(name), text).unwrap();
        }
        remove_generated_schemes(&dir);
        let mut left: Vec<_> = fs::read_dir(&dir).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
        left.sort();
        fs::remove_dir_all(&dir).unwrap();
        assert_eq!(left, ["Mine.colors", "notes.txt"]);
    }

    #[test]
    fn qt_fonts() {
        assert_eq!(qt_font("Noto Sans Semi-Bold Italic 10", 1.0).unwrap(), "Noto Sans,10,-1,5,600,1,0,0,0,0,0,0,0,0,0,1");
        assert_eq!(qt_font("Monospace 11", 1.0).unwrap(), "Monospace,11,-1,5,400,0,0,0,1,0,0,0,0,0,0,1");
        assert!(qt_font("", 1.0).is_none());
    }
}
