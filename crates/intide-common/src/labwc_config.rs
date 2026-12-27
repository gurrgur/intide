//! Editor for the Intide labwc profile (rc.xml, environment, themerc-override).
//!
//! Writes preferences, not device acknowledgements. Unmapped options fail
//! explicitly. Existing XML bindings, rules and unrelated theme/environment
//! keys stay untouched.

use std::collections::{BTreeSet, HashMap, HashSet};
use std::env;
use std::fmt;
use std::path::{Path, PathBuf};

use regex::Regex;

use crate::fsutil::{atomic_write, read_no_symlink};
use crate::paths;
use crate::view_rules::validate_labwc_glob;
use crate::xml::{Element, Node};

const PALETTE_ENTRY: &str = "# intide:palette ";
const OUTLINE_START: &str = "intide:outline:start";
const OUTLINE_END: &str = "intide:outline:end";
const OVERVIEW_MARKER: &str = "intide:overview-defaults-v1";
const APP_WINDOWS_MARKER: &str = "intide:app-windows-binding-v1";
const TOUCH_KEYBOARD_MARKER: &str = "intide:touch-keyboard-binding-v1";
const STYLUS3_MARKER: &str = "intide:stylus3-map-v1";
/// Comment opening a custom shortcut's keybind, followed by its name.
const CUSTOM_SHORTCUT_MARKER: &str = "intide:custom-shortcut";

/// Window switcher actions whose filters the switcher settings set.
const SWITCHER_ACTIONS: &[&str] = &["NextWindow", "PreviousWindow", "NextWindowImmediate", "PreviousWindowImmediate"];

/// Switcher filters: setting key -> (action attribute, labwc default, allowed values).
/// Alt+Tab lists the windows of this workspace or all, of every display or
/// only the focused window's (labwc's keyboard focus, where the OSD shows).
const SWITCHER_FILTERS: &[(&str, (&str, &str, &[&str]))] = &[
    ("switcher_workspace", ("workspace", "current", &["current", "all"])),
    ("switcher_output", ("output", "all", &["all", "focused"])),
];

/// Shortcuts Settings edits: (id, action name, action attributes, keys
/// data/labwc/rc.xml or the editor binds). A keybind belongs to one when it
/// holds nothing but that action; switcher filters may be added to it.
pub const SHORTCUTS: &[(&str, &str, &[(&str, &str)], &[&str])] = &[
    ("start_menu", "Execute", &[("command", "intide-ctl start-menu")], &["Super_L", "Super_R"]),
    ("search", "Execute", &[("command", "intide-ctl search")], &["W-s"]),
    ("quick_settings", "Execute", &[("command", "intide-ctl quick-settings")], &["W-a"]),
    ("notification_center", "Execute", &[("command", "intide-ctl notification-center")], &["W-n"]),
    ("settings", "Execute", &[("command", "intide-ctl settings")], &["W-i"]),
    ("run", "Execute", &[("command", "intide-ctl run")], &["W-r"]),
    ("power_menu", "Execute", &[("command", "intide-ctl power-menu")], &["C-A-Delete"]),
    ("lock", "Execute", &[("command", "intide-ctl lock")], &["W-l"]),
    ("task_manager", "Execute", &[("command", "intide-ctl task-manager")], &["C-S-Escape"]),
    ("touch_keyboard", "Execute", &[("command", "intide-ctl touch-keyboard")], &["W-C-o"]),
    ("file_manager", "Execute", &[("command", "intide-ctl file-manager")], &["W-e"]),
    ("terminal", "Execute", &[("command", "intide-ctl terminal")], &["C-A-t"]),
    ("screenshot", "Execute", &[("command", "intide-ctl screenshot")], &["Print"]),
    ("snip", "Execute", &[("command", "intide-ctl screenshot area")], &["W-S-s"]),
    ("close", "Close", &[], &["A-F4"]),
    ("toggle_maximize", "ToggleMaximize", &[], &[]),
    ("toggle_fullscreen", "ToggleFullscreen", &[], &[]),
    ("always_on_top", "ToggleAlwaysOnTop", &[], &[]),
    ("show_desktop", "ToggleShowDesktop", &[], &["W-d"]),
    ("task_view", "ToggleOverview", &[], &["W-w", "W-Tab"]),
    ("next_window", "NextWindow", &[], &["A-Tab"]),
    ("previous_window", "PreviousWindow", &[], &["A-S-Tab"]),
    ("next_app_window", "NextWindow", &[("identifier", "current")], &["A-grave"]),
    ("previous_app_window", "PreviousWindow", &[("identifier", "current")], &["A-S-grave"]),
    ("snap_left", "SnapToEdge", &[("direction", "left")], &["W-Left"]),
    ("snap_right", "SnapToEdge", &[("direction", "right")], &["W-Right"]),
    ("maximize", "Maximize", &[], &["W-Up"]),
    ("restore", "UnMaximize", &[], &["W-Down"]),
    ("snap_up_left", "SnapToEdge", &[("direction", "up-left")], &[]),
    ("snap_up", "SnapToEdge", &[("direction", "up")], &[]),
    ("snap_up_right", "SnapToEdge", &[("direction", "up-right")], &[]),
    ("snap_down_left", "SnapToEdge", &[("direction", "down-left")], &[]),
    ("snap_down", "SnapToEdge", &[("direction", "down")], &[]),
    ("snap_down_right", "SnapToEdge", &[("direction", "down-right")], &[]),
    ("previous_desktop", "GoToDesktop", &[("to", "left"), ("wrap", "yes")], &["W-C-Left"]),
    ("next_desktop", "GoToDesktop", &[("to", "right"), ("wrap", "yes")], &["W-C-Right"]),
    ("send_previous_desktop", "SendToDesktop", &[("to", "left")], &[]),
    ("send_next_desktop", "SendToDesktop", &[("to", "right")], &[]),
    ("previous_display", "MoveToOutput", &[("direction", "left")], &[]),
    ("next_display", "MoveToOutput", &[("direction", "right")], &[]),
];

/// labwc's own keybinds, loaded where `<keyboard>` holds `<default/>`
/// (labwc/include/config/default-bindings.h): (key, action, attributes).
const LABWC_DEFAULT_KEYBINDS: &[(&str, &str, &[(&str, &str)])] = &[
    ("A-Tab", "NextWindow", &[]),
    ("A-S-Tab", "PreviousWindow", &[]),
    ("W-Return", "Execute", &[("command", "lab-sensible-terminal")]),
    ("A-F4", "Close", &[]),
    ("W-a", "ToggleMaximize", &[]),
    ("W-d", "ToggleShowDesktop", &[]),
    ("W-Left", "SnapToEdge", &[("direction", "left"), ("combine", "yes")]),
    ("W-Right", "SnapToEdge", &[("direction", "right"), ("combine", "yes")]),
    ("W-Up", "SnapToEdge", &[("direction", "up"), ("combine", "yes")]),
    ("W-Down", "SnapToEdge", &[("direction", "down"), ("combine", "yes")]),
    ("A-Space", "ShowMenu", &[("menu", "client-menu"), ("atCursor", "no")]),
    ("XF86AudioLowerVolume", "Execute", &[("command", "pactl set-sink-volume @DEFAULT_SINK@ -5%")]),
    ("XF86AudioRaiseVolume", "Execute", &[("command", "pactl set-sink-volume @DEFAULT_SINK@ +5%")]),
    ("XF86AudioMute", "Execute", &[("command", "pactl set-sink-mute @DEFAULT_SINK@ toggle")]),
    ("XF86MonBrightnessUp", "Execute", &[("command", "brightnessctl set +10%")]),
    ("XF86MonBrightnessDown", "Execute", &[("command", "brightnessctl set 10%-")]),
];

/// labwc reads at most 255 bytes of a key; real ones are far shorter.
const KEY_MAX: usize = 64;
const CUSTOM_NAME_MAX: usize = 256;
const CUSTOM_COMMAND_MAX: usize = 4096;

/// Modifier keys bound alone, which fire on release (like Start on Super).
const MODIFIER_KEYSYMS: &[&str] = &[
    "Super_L", "Super_R", "Alt_L", "Alt_R", "Control_L", "Control_R", "Shift_L", "Shift_R",
    "Meta_L", "Meta_R", "Hyper_L", "Hyper_R",
];

pub const DEFAULT_OUTLINE_PATTERNS: &[&str] = &[
    "chromium", "google-chrome", "google-chrome-beta", "google-chrome-unstable",
    "code", "com.microsoft.VSCode", "obsidian", "md.obsidian.Obsidian", "Zotero",
    "*chrome-*", "*msedge-*", "*brave-*",
    // Intty's app ID, and that of windows opened through `intty --server`.
    "intty", "inttyclient",
];

const ENV: &[(&str, &str)] = &[
    ("xkb_layout", "XKB_DEFAULT_LAYOUT"),
    ("xkb_variant", "XKB_DEFAULT_VARIANT"),
    ("xkb_options", "XKB_DEFAULT_OPTIONS"),
    ("cursor_theme", "XCURSOR_THEME"),
    ("cursor_size", "XCURSOR_SIZE"),
];

pub const OVERVIEW_FIELDS: &[(&str, &str)] = &[
    ("enabled", "enabled"),
    ("include_minimized", "includeMinimized"),
    ("middle_click_close", "middleClickClose"),
    ("fingers", "fingers"),
    ("invert", "invert"),
    ("workspace_swipe", "workspaceSwipe"),
];

pub const OVERVIEW_DEFAULTS: &[(&str, &str)] = &[
    ("enabled", "true"),
    ("include_minimized", "true"),
    ("middle_click_close", "true"),
    ("fingers", "3"),
    ("invert", "false"),
    ("workspace_swipe", "true"),
];

const XML: &[((&str, &str), &str)] = &[
    (("input", "kb_repeat_rate"), "keyboard/repeatRate"),
    (("input", "kb_repeat_delay"), "keyboard/repeatDelay"),
    (("input", "kb_numlock_default_state"), "keyboard/numlock"),
    (("labwc", "shadows"), "theme/dropShadows"),
    (("labwc", "corner_radius"), "theme/cornerRadius"),
    (("labwc", "theme_name"), "theme/name"),
    (("labwc", "switcher_style"), "windowSwitcher/osd/@style"),
    (("display", "vrr_mode"), "core/adaptiveSync"),
    (("input", "return_pointer"), "core/returnPointer"),
    (("display", "tearing_mode"), "core/allowTearing"),
];

const DEVICE: &[(&str, (&str, &str))] = &[
    ("left_handed_mode", ("non-touch", "leftHanded")),
    ("middle_emulation", ("non-touch", "middleEmulation")),
    ("mouse_cursor_speed", ("non-touch", "pointerSpeed")),
    ("mouse_accel_profile", ("non-touch", "accelProfile")),
    ("mouse_scroll_speed", ("non-touch", "scrollFactor")),
    ("mouse_natural_scroll", ("non-touch", "naturalScroll")),
    ("touchpad_cursor_speed", ("touchpad", "pointerSpeed")),
    ("touchpad_accel_profile", ("touchpad", "accelProfile")),
    ("touchpad_scroll_speed", ("touchpad", "scrollFactor")),
    ("natural_scroll", ("touchpad", "naturalScroll")),
    ("disable_touchpad_while_typing", ("touchpad", "disableWhileTyping")),
    ("disable_touchpad_while_mouse", ("touchpad", "sendEventsMode")),
    ("tap_to_click", ("touchpad", "tap")),
    ("tap_and_drag", ("touchpad", "tapAndDrag")),
    ("drag_lock", ("touchpad", "dragLock")),
    ("click_method", ("touchpad", "clickMethod")),
    ("scroll_method", ("touchpad", "scrollMethod")),
    ("3fg_drag", ("touchpad", "threeFingerDrag")),
];

/// Setting value → native value; `None` removes the element (compositor default).
const ENUM: &[(&str, &[(&str, Option<&str>)])] = &[
    ("mouse_accel_profile", &[("default", None), ("adaptive", Some("adaptive")), ("flat", Some("flat"))]),
    ("touchpad_accel_profile", &[("default", None), ("adaptive", Some("adaptive")), ("flat", Some("flat"))]),
    ("click_method", &[("default", None), ("button-areas", Some("buttonAreas")), ("clickfinger", Some("clickfinger"))]),
    ("scroll_method", &[("default", None), ("two-finger", Some("twofinger")), ("edge", Some("edge")), ("none", Some("none"))]),
    // labwc-intide defaults to fullscreen; "always" keeps VRR on where a display allows it.
    ("vrr_mode", &[("fullscreen", None), ("always", Some("yes"))]),
    // labwc's own <core><allowTearing> values; "no" is labwc's default.
    ("tearing_mode", &[
        ("no", None),
        ("yes", Some("yes")),
        ("fullscreen", Some("fullscreen")),
        ("fullscreenForced", Some("fullscreenForced")),
    ]),
    ("3fg_drag", &[
        ("default", None),
        ("3fg-drag-enabled-3fg", Some("3")),
        ("3fg-drag-enabled-4fg", Some("4")),
        ("3fg-drag-disabled", Some("no")),
    ]),
];

const BOOL: &[&str] = &[
    "left_handed_mode", "middle_emulation", "mouse_natural_scroll", "natural_scroll",
    "disable_touchpad_while_typing", "disable_touchpad_while_mouse", "tap_to_click",
    "tap_and_drag", "drag_lock", "kb_numlock_default_state", "shadows",
    "enabled", "include_minimized", "middle_click_close", "invert", "workspace_swipe",
    "return_pointer",
];

pub const THEME: &[(&str, &str)] = &[
    ("border_width", "border.width"),
    ("active_border_color", "window.active.border.color"),
    ("inactive_border_color", "window.inactive.border.color"),
    ("active_border_inner_color", "window.active.border.inner.color"),
    ("inactive_border_inner_color", "window.inactive.border.inner.color"),
    ("active_border_thin_color", "window.active.border.thin.color"),
    ("inactive_border_thin_color", "window.inactive.border.thin.color"),
    ("active_border_inner_thin_color", "window.active.border.inner.thin.color"),
    ("inactive_border_inner_thin_color", "window.inactive.border.inner.thin.color"),
    ("active_title_color", "window.active.title.bg.color"),
    ("inactive_title_color", "window.inactive.title.bg.color"),
    ("active_text_color", "window.active.label.text.color"),
    ("inactive_text_color", "window.inactive.label.text.color"),
    ("active_button_color", "window.active.button.unpressed.image.color"),
    ("inactive_button_color", "window.inactive.button.unpressed.image.color"),
    ("osd_background_color", "osd.bg.color"),
    ("overview_background_color", "overview.bg.color"),
    ("osd_text_color", "osd.label.text.color"),
    ("osd_border_color", "osd.border.color"),
    ("switcher_selection_color", "osd.window-switcher.style-thumbnail.item.active.border.color"),
    ("switcher_selection_background_color", "osd.window-switcher.style-thumbnail.item.active.bg.color"),
    ("classic_selection_color", "osd.window-switcher.style-classic.item.active.border.color"),
    ("classic_selection_background_color", "osd.window-switcher.style-classic.item.active.bg.color"),
];

/// Per-app rules in the Intide block: each setting's values and the windowRule
/// attributes they write. "default" writes nothing, so other rules apply.
pub const APP_RULE_FIELDS: &[(&str, &[(&str, &[(&str, &str)])])] = &[
    ("frame", &[
        ("default", &[]),
        ("outline", &[("outlineFrame", "yes")]),
        // The app draws no titlebar (labwc says it decorates) and labwc only an outline.
        ("no-titlebar", &[("serverDecoration", "no"), ("outlineFrame", "yes")]),
        ("normal", &[("outlineFrame", "no")]),
    ]),
    ("titlebar", &[("default", &[]), ("light", &[("titlebarTheme", "light")]), ("dark", &[("titlebarTheme", "dark")])]),
    ("vrr", &[("default", &[]), ("never", &[("adaptiveSync", "no")])]),
    ("tearing", &[
        ("default", &[]),
        ("no", &[("allowTearing", "no")]),
        ("fullscreen", &[("allowTearing", "fullscreen")]),
        ("always", &[("allowTearing", "always")]),
    ]),
];

/// Window rule attribute for [`AppRule::touchpad_scroll`].
pub const TOUCHPAD_SCROLL_ATTR: &str = "touchpadScrollFactor";
/// Largest touchpad scroll factor labwc-intide accepts (and greater than 0).
pub const TOUCHPAD_SCROLL_MAX: f64 = 10.0;
/// Smallest touchpad scroll factor: factors are saved in hundredths, so
/// anything smaller would be written as 0, which labwc-intide rejects.
pub const TOUCHPAD_SCROLL_MIN: f64 = 0.01;
/// Window rule attribute for [`AppRule::outline_radius`].
pub const OUTLINE_RADIUS_ATTR: &str = "outlineRadius";
/// Largest outline radius labwc-intide accepts.
pub const OUTLINE_RADIUS_MAX: u32 = 32;

/// One rule of the Intide block: an app ID or glob, a value per
/// [`APP_RULE_FIELDS`] field, a touchpad scroll factor and an outline radius.
#[derive(Clone, Debug, PartialEq)]
pub struct AppRule {
    pub identifier: String,
    /// (field, value) for every field, in [`APP_RULE_FIELDS`] order.
    pub values: Vec<(String, String)>,
    /// Scales touchpad scrolling over the app's windows; 1.0 writes nothing.
    pub touchpad_scroll: f64,
    /// Corner radius of an outline-only frame; `None` (the theme's) writes nothing.
    pub outline_radius: Option<u32>,
}

impl AppRule {
    /// A rule with every setting at "default".
    pub fn new(identifier: &str) -> AppRule {
        AppRule {
            identifier: identifier.to_owned(),
            values: APP_RULE_FIELDS.iter().map(|(f, _)| (f.to_string(), "default".to_owned())).collect(),
            touchpad_scroll: 1.0,
            outline_radius: None,
        }
    }

    pub fn get(&self, field: &str) -> &str {
        self.values.iter().find(|(f, _)| f == field).map(|(_, v)| v.as_str()).unwrap_or("default")
    }

    pub fn set(&mut self, field: &str, value: &str) {
        match self.values.iter_mut().find(|(f, _)| f == field) {
            Some(slot) => slot.1 = value.to_owned(),
            None => self.values.push((field.to_owned(), value.to_owned())),
        }
    }

    fn is_empty(&self) -> bool {
        self.values.iter().all(|(_, v)| v == "default") && self.touchpad_scroll == 1.0
            && self.outline_radius.is_none()
    }

    fn attributes(&self) -> Vec<(String, String)> {
        let mut out = Vec::new();
        for (field, values) in APP_RULE_FIELDS {
            if let Some((_, attrs)) = values.iter().find(|(v, _)| *v == self.get(field)) {
                out.extend(attrs.iter().map(|(k, v)| (k.to_string(), v.to_string())));
            }
        }
        if self.touchpad_scroll != 1.0 {
            out.push((TOUCHPAD_SCROLL_ATTR.to_owned(), format_factor(self.touchpad_scroll)));
        }
        if let Some(radius) = self.outline_radius {
            out.push((OUTLINE_RADIUS_ATTR.to_owned(), radius.to_string()));
        }
        out
    }

    /// Parse a block node; `None` for anything Intide did not write.
    fn from_element(e: &Element) -> Option<AppRule> {
        let whitespace = e.children.iter().all(|n| matches!(n, Node::Text(t) if t.trim().is_empty()));
        if e.name != "windowRule" || !whitespace {
            return None;
        }
        let identifier = e.attr("identifier")?;
        let known: HashSet<&str> = APP_RULE_FIELDS.iter().flat_map(|(_, vs)| vs.iter().flat_map(|(_, a)| a.iter().map(|(n, _)| *n))).collect();
        if e.attrs.iter().any(|(k, _)| {
            !matches!(k.as_str(), "identifier" | TOUCHPAD_SCROLL_ATTR | OUTLINE_RADIUS_ATTR) && !known.contains(k.as_str())
        }) {
            return None;
        }
        let mut rule = AppRule::new(identifier);
        if let Some(raw) = e.attr(TOUCHPAD_SCROLL_ATTR) {
            rule.touchpad_scroll = raw.trim().parse().ok().filter(|f| valid_factor(*f))?;
        }
        if let Some(raw) = e.attr(OUTLINE_RADIUS_ATTR) {
            rule.outline_radius = Some(raw.trim().parse().ok().filter(|r| *r <= OUTLINE_RADIUS_MAX)?);
        }
        for (field, values) in APP_RULE_FIELDS {
            let names: HashSet<&str> = values.iter().flat_map(|(_, a)| a.iter().map(|(n, _)| *n)).collect();
            let mut mine: Vec<(&str, &str)> = e.attrs.iter().filter(|(k, _)| names.contains(k.as_str()))
                // allowTearing="yes" was written before "fullscreen"; labwc reads it so too.
                .map(|(k, v)| (k.as_str(), if k == "allowTearing" && v.eq_ignore_ascii_case("yes") { "fullscreen" } else { v.as_str() }))
                .collect();
            mine.sort_unstable();
            let value = values.iter().find(|(_, attrs)| {
                let mut a: Vec<(&str, &str)> = attrs.to_vec();
                a.sort_unstable();
                a == mine
            })?;
            rule.set(field, value.0);
        }
        Some(rule)
    }
}

pub fn valid_factor(factor: f64) -> bool {
    factor.is_finite() && factor >= TOUCHPAD_SCROLL_MIN - 1e-9 && factor <= TOUCHPAD_SCROLL_MAX
}

/// Shortest decimal for a factor, rounded to hundredths ("0.5", "2").
fn format_factor(factor: f64) -> String {
    let text = format!("{:.2}", factor);
    text.trim_end_matches('0').trim_end_matches('.').to_owned()
}

pub const TABLET_ROTATIONS: &[u16] = &[0, 90, 180, 270];
pub const TABLET_SENSITIVITY_MAX: f64 = 10.0;

/// One `<tablet><device name="...">` entry of the labwc fork: settings for a
/// single graphics tablet or pen display, matched by its libinput name.
#[derive(Clone, Debug, PartialEq)]
pub struct TabletDevice {
    pub name: String,
    /// Output name or "make model serial"; empty spans every display.
    pub output: String,
    pub rotate: u16,
    pub mouse_emulation: bool,
    /// Relative (mouse-like) pen motion instead of absolute.
    pub relative: bool,
    /// Relative motion speed.
    pub sensitivity: f64,
    pub min_pressure: f64,
    pub max_pressure: f64,
}

impl TabletDevice {
    /// A device entry with labwc's defaults.
    pub fn new(name: &str) -> TabletDevice {
        TabletDevice {
            name: name.to_owned(),
            output: String::new(),
            rotate: 0,
            mouse_emulation: false,
            relative: false,
            sensitivity: 1.0,
            min_pressure: 0.0,
            max_pressure: 1.0,
        }
    }

    fn from_element(e: &Element) -> Option<TabletDevice> {
        let name = setting(e, "name")?;
        let mut d = TabletDevice::new(name.trim());
        if let Some(v) = setting(e, "mapToOutput") {
            d.output = v.trim().to_owned();
        }
        if let Some(v) = setting(e, "rotate").and_then(|v| v.trim().parse().ok()) {
            d.rotate = v;
        }
        if let Some(v) = setting(e, "mouseEmulation") {
            d.mouse_emulation = matches!(v.trim().to_lowercase().as_str(), "yes" | "true" | "on");
        }
        if let Some(v) = setting(e, "motion") {
            d.relative = v.trim().eq_ignore_ascii_case("relative");
        }
        let number = |key: &str| setting(e, key).and_then(|v| v.trim().parse::<f64>().ok());
        if let Some(v) = number("relativeMotionSensitivity") {
            d.sensitivity = v;
        }
        if let Some(v) = number("minPressure") {
            d.min_pressure = v;
        }
        if let Some(v) = number("maxPressure") {
            d.max_pressure = v;
        }
        Some(d)
    }

    fn validate(&self) -> Result<()> {
        if self.name.trim().is_empty() {
            return invalid("Every tablet needs a device name");
        }
        if !TABLET_ROTATIONS.contains(&self.rotate) {
            return invalid(format!("Rotation for {} must be 0, 90, 180 or 270", self.name));
        }
        if !(self.sensitivity.is_finite() && self.sensitivity > 0.0 && self.sensitivity <= TABLET_SENSITIVITY_MAX) {
            return invalid(format!("Pen speed for {} must be above 0 and at most {TABLET_SENSITIVITY_MAX}", self.name));
        }
        let pressure = |p: f64| p.is_finite() && (0.0..=1.0).contains(&p);
        if !pressure(self.min_pressure) || !pressure(self.max_pressure) || self.min_pressure >= self.max_pressure {
            return invalid(format!("Pressure range for {} must satisfy 0 <= minimum < maximum <= 1", self.name));
        }
        Ok(())
    }

    /// (attribute, value or None to drop it) for every setting.
    fn attributes(&self) -> Vec<(&'static str, Option<String>)> {
        let unless = |default: bool, value: String| (!default).then_some(value);
        vec![
            ("mapToOutput", unless(self.output.is_empty(), self.output.clone())),
            ("rotate", unless(self.rotate == 0, self.rotate.to_string())),
            ("mouseEmulation", unless(!self.mouse_emulation, "yes".into())),
            ("motion", unless(!self.relative, "relative".into())),
            ("relativeMotionSensitivity", unless(self.sensitivity == 1.0, format_factor(self.sensitivity))),
            ("minPressure", unless(self.min_pressure == 0.0, format_factor(self.min_pressure))),
            ("maxPressure", unless(self.max_pressure == 1.0, format_factor(self.max_pressure))),
        ]
    }
}

/// A labwc setting given either as attribute or as child element.
fn setting(e: &Element, key: &str) -> Option<String> {
    let lower = key.to_lowercase();
    e.attrs
        .iter()
        .find(|(k, _)| k.to_lowercase() == lower)
        .map(|(_, v)| v.clone())
        .or_else(|| e.elements().find(|c| c.name.to_lowercase() == lower).map(|c| c.text().unwrap_or_default()))
}

/// Write a setting as attribute, dropping any child-element spelling of it.
fn put_setting(e: &mut Element, key: &str, value: Option<&str>) {
    let lower = key.to_lowercase();
    e.remove_where(|c| c.name.to_lowercase() == lower);
    let spelled: Vec<String> = e.attrs.iter().filter(|(k, _)| k.to_lowercase() == lower).map(|(k, _)| k.clone()).collect();
    for k in spelled {
        e.remove_attr(&k);
    }
    if let Some(value) = value {
        e.set_attr(key, value);
    }
}

fn same_name(a: &str, b: &str) -> bool {
    a.trim().eq_ignore_ascii_case(b.trim())
}

/// Whether a labwc identifier is a pattern (unescaped `*` or `?`).
pub fn is_glob(pattern: &str) -> bool {
    let mut escaped = false;
    for c in pattern.chars() {
        if escaped {
            escaped = false;
        } else if c == '\\' {
            escaped = true;
        } else if c == '*' || c == '?' {
            return true;
        }
    }
    false
}

/// What a keybind does, for Settings: a [`SHORTCUTS`] id, the n-th custom
/// shortcut, one of labwc's own keybinds, or anything else (a user binding);
/// the last two are described by their command or action.
#[derive(Clone, Debug, PartialEq)]
pub enum KeybindOwner {
    Shortcut(&'static str),
    Custom(usize),
    LabwcDefault(String),
    Other(String),
}

/// A command run by a key, written by Settings and marked as such. A custom
/// shortcut without a key is kept but bound to nothing.
#[derive(Clone, Debug, PartialEq)]
pub struct CustomShortcut {
    pub name: String,
    pub command: String,
    pub key: Option<String>,
}

impl CustomShortcut {
    fn validate(&self) -> Result<()> {
        let name = self.name.trim();
        // The name lives in an XML comment, which cannot hold "--".
        if name.is_empty() || name.len() > CUSTOM_NAME_MAX || name.chars().any(char::is_control) || name.contains("--") {
            return invalid(format!("Custom shortcut names must be single-line text without \"--\", at most {CUSTOM_NAME_MAX} bytes"));
        }
        let command = self.command.trim();
        if command.is_empty() || command.len() > CUSTOM_COMMAND_MAX || command.chars().any(char::is_control) {
            return invalid(format!("The command for {name} must be single-line text, at most {CUSTOM_COMMAND_MAX} bytes"));
        }
        if let Some(key) = &self.key {
            validate_key(key)?;
        }
        Ok(())
    }

    /// Parse a keybind; `None` for anything Settings did not write.
    fn from_element(bind: &Element) -> Option<CustomShortcut> {
        let mut nodes = significant(bind);
        let (Some(Node::Comment(marker)), Some(Node::Element(action)), None) = (nodes.next(), nodes.next(), nodes.next()) else {
            return None;
        };
        let name = marker.trim().strip_prefix(CUSTOM_SHORTCUT_MARKER)?.strip_prefix(' ')?.trim();
        let execute = action.name == "action" && significant(action).next().is_none()
            && action.attr("name").is_some_and(|n| n.eq_ignore_ascii_case("Execute"))
            && action.attrs.iter().all(|(k, _)| k == "name" || k == "command");
        if name.is_empty() || !execute {
            return None;
        }
        Some(CustomShortcut { name: name.to_owned(), command: action.attr("command")?.to_owned(), key: bind.attr("key").map(str::to_owned) })
    }

    /// Write into a keybind, keeping its other attributes.
    fn write(&self, bind: &mut Element) {
        match &self.key {
            Some(key) => set_key(bind, key),
            None => {
                if bind.attr("key").is_some_and(|k| MODIFIER_KEYSYMS.contains(&k)) {
                    bind.remove_attr("onRelease");
                }
                bind.remove_attr("key");
            }
        }
        bind.children = vec![
            Node::Comment(format!(" {CUSTOM_SHORTCUT_MARKER} {} ", self.name.trim())),
            Node::Element(Element::with_attrs("action", &[("name", "Execute"), ("command", self.command.trim())])),
        ];
    }
}

/// Set a keybind's key: a modifier alone fires on release (else every
/// combination with it would fire too), anything else on press.
fn set_key(bind: &mut Element, key: &str) {
    let was_modifier = bind.attr("key").is_some_and(|k| MODIFIER_KEYSYMS.contains(&k));
    bind.set_attr("key", key);
    if MODIFIER_KEYSYMS.contains(&key) {
        bind.set_attr("onRelease", "yes");
    } else if was_modifier {
        bind.remove_attr("onRelease");
    }
}

/// `<action name=... attrs/>`.
fn default_action(name: &str, attrs: &[(&str, &str)]) -> Element {
    let mut action = Element::with_attrs("action", &[("name", name)]);
    for (k, v) in attrs {
        action.set_attr(k, v);
    }
    action
}

/// Child nodes other than whitespace.
fn significant(e: &Element) -> impl Iterator<Item = &Node> {
    e.children.iter().filter(|n| !matches!(n, Node::Text(t) if t.trim().is_empty()))
}

/// The [`SHORTCUTS`] id of a keybind holding only that shortcut's action.
fn shortcut_of(bind: &Element) -> Option<&'static str> {
    let mut nodes = significant(bind);
    let (Some(Node::Element(action)), None) = (nodes.next(), nodes.next()) else { return None };
    shortcut_of_action(action)
}

fn shortcut_of_action(action: &Element) -> Option<&'static str> {
    let name = action.attr("name")?;
    if action.name != "action" || significant(action).next().is_some() {
        return None;
    }
    let switcher = SWITCHER_ACTIONS.iter().any(|s| s.eq_ignore_ascii_case(name));
    SHORTCUTS.iter().find(|(_, wanted, attrs, _)| {
        name.eq_ignore_ascii_case(wanted)
            && attrs.iter().all(|(k, v)| action.attr(k) == Some(*v))
            && action.attrs.iter().all(|(k, _)| {
                k == "name" || attrs.iter().any(|(a, _)| a == k)
                    || (switcher && SWITCHER_FILTERS.iter().any(|(_, (f, _, _))| f == k))
                    // labwc's own snapping keybinds combine directions into corners.
                    || (k == "combine" && name.eq_ignore_ascii_case("SnapToEdge"))
            })
    }).map(|s| s.0)
}

/// The parts of a labwc key, split as labwc does: "-" separates them, and
/// an empty part is the minus key ("W--" is Super and minus).
fn key_parts(key: &str) -> Vec<&str> {
    if key.is_empty() {
        return Vec::new(); // g_strsplit("") has no parts.
    }
    let parts: Vec<&str> = key.split('-').collect();
    parts.iter().enumerate().filter_map(|(i, part)| match *part {
        "" if parts.get(i + 1).is_some_and(|next| next.is_empty()) => None,
        "" => Some("-"),
        part => Some(part),
    }).collect()
}

fn is_modifier(part: &str) -> bool {
    matches!(part, "S" | "C" | "A" | "W" | "H" | "M" | "Mod1" | "Mod3" | "Mod4" | "Mod5")
}

/// A labwc key: modifiers (S, C, A, W, H, M or Mod1/3/4/5) and one keysym
/// name or character, like "W-S-s", "XF86AudioMute" or "W--". Keysyms are
/// checked as labwc reads them where libxkbcommon is available.
pub fn validate_key(key: &str) -> Result<()> {
    let parts = key_parts(key);
    let (keysym, mods) = parts.split_last().unwrap_or((&"", &[]));
    let keysym_ok = !keysym.is_empty() && !is_modifier(keysym)
        && !keysym.chars().any(|c| c.is_whitespace() || c.is_control() || matches!(c, '<' | '>' | '&' | '"' | '\''));
    if key.len() > KEY_MAX || !keysym_ok || !mods.iter().all(|m| is_modifier(m)) {
        return invalid(format!("Invalid key combination: {key}"));
    }
    if xkb().is_some() && keysym_value(keysym).is_none() {
        return invalid(format!("Unknown key in {key}: {keysym}"));
    }
    Ok(())
}

type KeysymFromName = unsafe extern "C" fn(*const libc::c_char, libc::c_int) -> u32;
type KeysymMap = unsafe extern "C" fn(u32) -> u32;

/// libxkbcommon, which labwc itself resolves keys with, opened at run time
/// (no build dependency): xkb_keysym_from_name, xkb_keysym_to_lower and
/// xkb_utf32_to_keysym.
fn xkb() -> Option<(KeysymFromName, KeysymMap, KeysymMap)> {
    static XKB: std::sync::OnceLock<Option<(KeysymFromName, KeysymMap, KeysymMap)>> = std::sync::OnceLock::new();
    *XKB.get_or_init(|| unsafe {
        let lib = libc::dlopen(c"libxkbcommon.so.0".as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL);
        if lib.is_null() {
            eprintln!("intide: libxkbcommon.so.0 unavailable; keys are compared by name and unknown keys accepted");
            return None;
        }
        let from_name = libc::dlsym(lib, c"xkb_keysym_from_name".as_ptr());
        let to_lower = libc::dlsym(lib, c"xkb_keysym_to_lower".as_ptr());
        let from_utf32 = libc::dlsym(lib, c"xkb_utf32_to_keysym".as_ptr());
        if from_name.is_null() || to_lower.is_null() || from_utf32.is_null() {
            return None;
        }
        Some((
            std::mem::transmute::<*mut libc::c_void, KeysymFromName>(from_name),
            std::mem::transmute::<*mut libc::c_void, KeysymMap>(to_lower),
            std::mem::transmute::<*mut libc::c_void, KeysymMap>(from_utf32),
        ))
    })
}

/// The keysym labwc binds for a name (keybind_create: case-insensitive,
/// single characters by code point, lowered); `None` when unknown or
/// libxkbcommon is unavailable.
fn keysym_value(name: &str) -> Option<u32> {
    const CASE_INSENSITIVE: libc::c_int = 1;
    let (from_name, to_lower, from_utf32) = xkb()?;
    let text = std::ffi::CString::new(name).ok()?;
    let mut sym = unsafe { from_name(text.as_ptr(), CASE_INSENSITIVE) };
    let mut chars = name.chars();
    if let (0, Some(c), None) = (sym, chars.next(), chars.next()) {
        sym = unsafe { from_utf32(c as u32) };
    }
    let sym = unsafe { to_lower(sym) };
    (sym != 0).then_some(sym)
}

pub const TITLE_FONT_PLACES: &[&str] = &["ActiveWindow", "InactiveWindow"];
pub const FONT_WEIGHTS: &[&str] = &[
    "thin", "ultralight", "light", "semilight", "book", "normal", "medium",
    "semibold", "bold", "ultrabold", "heavy", "ultraheavy",
];
pub const FONT_SLANTS: &[&str] = &["normal", "italic", "oblique"];

const FILES: &[&str] = &["rc.xml", "environment", "themerc-override"];

fn lookup<'a, V: Copy>(table: &'a [(&'a str, V)], key: &str) -> Option<V> {
    table.iter().find(|(k, _)| *k == key).map(|(_, v)| *v)
}

fn xml_path(section: &str, key: &str) -> Option<String> {
    if section == "overview" {
        return lookup(OVERVIEW_FIELDS, key).map(|field| format!("core/overview/{field}"));
    }
    XML.iter().find(|((s, k), _)| *s == section && *k == key).map(|(_, p)| p.to_string())
}

fn is_color(value: &str) -> bool {
    static RE: std::sync::OnceLock<Regex> = std::sync::OnceLock::new();
    RE.get_or_init(|| Regex::new(r"^#[0-9a-fA-F]{6}(?:[0-9a-fA-F]{2})?$").unwrap()).is_match(value)
}

/// A key as labwc compares keybinds, without rewriting user bindings:
/// modifiers (case-sensitive and anywhere, like labwc's) sorted with their
/// aliases resolved, then the keysyms labwc resolves the names to ("Prior" and
/// "Page_Up" are one key). Without libxkbcommon, names compare
/// case-insensitively and aliases differ.
pub fn canonical_binding(key: &str) -> String {
    let (mods, keysyms): (Vec<&str>, Vec<&str>) = key_parts(key).into_iter().partition(|p| is_modifier(p));
    // labwc's modifier aliases name the same key: Mod1 is A, Mod3 H, Mod4 W, Mod5 M.
    let mut parts: Vec<String> = mods.into_iter().map(|part| match part {
        "Mod1" => "A",
        "Mod3" => "H",
        "Mod4" => "W",
        "Mod5" => "M",
        other => other,
    }.to_owned()).collect();
    parts.sort_unstable();
    parts.dedup();
    parts.extend(keysyms.into_iter().map(|k| keysym_value(k).map(|sym| format!("{sym:#x}")).unwrap_or_else(|| k.to_lowercase())));
    parts.join("-")
}

pub fn config_dir() -> PathBuf {
    env::var_os("INTIDE_LABWC_CONFIG")
        .map(PathBuf::from)
        .unwrap_or_else(|| paths::config_dir().join("labwc"))
}

#[derive(Debug)]
pub enum Error {
    /// Invalid value or document, with a user-facing message.
    Invalid(String),
    /// The option does not exist with labwc.
    Unsupported(String),
    /// The profile has not been created (no rc.xml).
    Missing(String),
    Changed,
    Io(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Invalid(m) | Error::Unsupported(m) | Error::Missing(m) | Error::Io(m) => f.write_str(m),
            Error::Changed => f.write_str("Labwc configuration changed; reopen Settings and retry"),
        }
    }
}

impl std::error::Error for Error {}

pub type Result<T> = std::result::Result<T, Error>;

fn invalid<T>(message: impl Into<String>) -> Result<T> {
    Err(Error::Invalid(message.into()))
}

fn read_error(e: std::io::Error) -> Error {
    // Symlinked files belong to another tool: an invalid profile, not an I/O failure.
    if e.kind() == std::io::ErrorKind::Other && e.to_string().contains("symlink") {
        Error::Invalid(e.to_string())
    } else {
        Error::Io(e.to_string())
    }
}

/// Never signal every compositor or report hardware acceptance.
pub fn reconfigure() -> Result<()> {
    let pid = env::var("LABWC_PID").unwrap_or_default();
    let pid: i32 = match pid.parse() {
        Ok(p) if p > 1 && pid.bytes().all(|b| b.is_ascii_digit()) => p,
        _ => {
            return Err(Error::Io(
                "Preferences saved, but labwc was not reconfigured: LABWC_PID is unavailable".into(),
            ))
        }
    };
    if unsafe { libc::kill(pid, libc::SIGHUP) } != 0 {
        let error = std::io::Error::last_os_error();
        return Err(Error::Io(format!("Preferences saved, but labwc reconfigure failed: {error}")));
    }
    Ok(())
}

pub struct LabwcConfig {
    pub directory: PathBuf,
    overview_available: Option<bool>,
    original: HashMap<&'static str, Option<Vec<u8>>>,
    pub root: Element,
    lines: HashMap<&'static str, Vec<String>>,
    dirty: BTreeSet<&'static str>,
}

impl LabwcConfig {
    /// Open the session's profile.
    pub fn open() -> Result<LabwcConfig> {
        LabwcConfig::open_at(&config_dir(), None)
    }

    /// Open a profile directory; `overview_available` overrides runtime negotiation.
    pub fn open_at(directory: &Path, overview_available: Option<bool>) -> Result<LabwcConfig> {
        let mut config = LabwcConfig {
            directory: directory.to_owned(),
            overview_available,
            original: HashMap::new(),
            root: Element::new("labwc_config"),
            lines: HashMap::new(),
            dirty: BTreeSet::new(),
        };
        config.reload()?;
        Ok(config)
    }

    pub fn path(&self) -> PathBuf {
        self.directory.join("rc.xml")
    }

    pub fn reload(&mut self) -> Result<()> {
        let mut original = HashMap::new();
        for name in FILES {
            let data = read_no_symlink(&self.directory.join(name)).map_err(read_error)?;
            original.insert(*name, data);
        }
        let Some(rc) = original["rc.xml"].clone() else {
            return Err(Error::Missing(format!("Labwc profile not initialized: {}", self.path().display())));
        };
        let root = Element::parse(&rc).map_err(|e| Error::Invalid(format!("Invalid labwc rc.xml: {e}")))?;
        if root.name != "labwc_config" {
            return invalid("Expected labwc_config root in rc.xml");
        }
        let mut lines = HashMap::new();
        for name in ["environment", "themerc-override"] {
            let text = String::from_utf8_lossy(original[name].as_deref().unwrap_or_default()).into_owned();
            lines.insert(name, text.lines().map(str::to_owned).collect());
        }
        self.original = original;
        self.root = root;
        self.lines = lines;
        self.dirty.clear();
        Ok(())
    }

    /// Every option this editor knows, as (section, key), whether or not it is
    /// supported right now (overview options depend on the compositor).
    pub fn option_keys() -> Vec<(&'static str, &'static str)> {
        let mut keys: Vec<(&'static str, &'static str)> = XML.iter().map(|(sk, _)| *sk).collect();
        keys.extend(OVERVIEW_FIELDS.iter().map(|(k, _)| ("overview", *k)));
        keys.extend(ENV.iter().map(|(k, _)| ("input", *k)));
        keys.extend(DEVICE.iter().map(|(k, _)| ("input", *k)));
        keys.extend(THEME.iter().map(|(k, _)| ("labwc", *k)));
        keys.extend(SWITCHER_FILTERS.iter().map(|(k, _)| ("labwc", *k)));
        keys
    }

    /// Fingerprint of the profile as read; changes when any file changes.
    pub fn revision(&self) -> String {
        use sha2::{Digest, Sha256};
        let mut h = Sha256::new();
        for name in FILES {
            match &self.original[name] {
                Some(data) => {
                    h.update([1u8]);
                    h.update((data.len() as u64).to_le_bytes());
                    h.update(data);
                }
                None => h.update([0u8]),
            }
        }
        h.finalize().iter().map(|b| format!("{b:02x}")).collect()
    }

    pub fn is_dirty(&self) -> bool {
        !self.dirty.is_empty()
    }

    pub fn supports(&self, section: &str, key: &str) -> bool {
        if section == "overview" {
            let available = self.overview_available.unwrap_or_else(crate::overview::available);
            return available && lookup(OVERVIEW_FIELDS, key).is_some();
        }
        xml_path(section, key).is_some()
            || (section == "input" && (lookup(ENV, key).is_some() || lookup(DEVICE, key).is_some()))
            || (section == "labwc" && (lookup(THEME, key).is_some() || lookup(SWITCHER_FILTERS, key).is_some()))
    }

    // ---- window switcher filters ---------------------------------------

    /// Every window switcher action bound in <keyboard>.
    fn switcher_actions(&mut self) -> Vec<&mut Element> {
        let mut out = Vec::new();
        for keyboard in self.root.elements_mut().filter(|e| e.name == "keyboard") {
            for bind in keyboard.elements_mut().filter(|e| e.name == "keybind") {
                out.extend(bind.elements_mut().filter(|a| a.name == "action"
                    && a.attr("name").is_some_and(|n| SWITCHER_ACTIONS.iter().any(|s| s.eq_ignore_ascii_case(n)))));
            }
        }
        out
    }

    /// The filter as the first switcher action has it; `None` is labwc's default.
    fn switcher_filter(&self, attribute: &str) -> Option<String> {
        self.root.find_all("keyboard/keybind/action").into_iter()
            .find(|a| a.attr("name").is_some_and(|n| SWITCHER_ACTIONS.iter().any(|s| s.eq_ignore_ascii_case(n))))
            .and_then(|a| a.attr(attribute))
            .map(str::to_lowercase)
    }

    /// Set a filter on every switcher action; labwc's default removes it.
    fn set_switcher_filter(&mut self, key: &str, value: Option<&str>) -> Result<()> {
        let (attribute, default, allowed) = lookup(SWITCHER_FILTERS, key).expect("switcher filter");
        if let Some(value) = value {
            if !allowed.contains(&value) {
                return invalid(format!("Invalid value for labwc/{key}: {value}"));
            }
        }
        // Alt+Tab from labwc's <default/> bindings carries no filter: bind it
        // here. Without defaults, a missing Alt+Tab was cleared on purpose.
        let defaults = self.root.find("keyboard/default").is_some() || self.root.find("keyboard/keybind").is_none();
        if defaults && value.is_some_and(|v| v != default) {
            let occupied: HashSet<String> = self.root.find_all("keyboard/keybind").iter()
                .map(|b| canonical_binding(b.attr("key").unwrap_or_default())).collect();
            let keyboard = self.root.child_or_insert("keyboard");
            for (key, action) in [("A-Tab", "NextWindow"), ("A-S-Tab", "PreviousWindow")] {
                if !occupied.contains(&canonical_binding(key)) {
                    keyboard.sub("keybind", &[("key", key)]).sub("action", &[("name", action)]);
                }
            }
        }
        for action in self.switcher_actions() {
            match value {
                Some(v) if v != default => action.set_attr(attribute, v),
                _ => {
                    action.remove_attr(attribute);
                }
            }
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    /// (attribute, value) of every switcher filter set, for new switcher actions.
    fn switcher_filters(&self) -> Vec<(&'static str, String)> {
        SWITCHER_FILTERS.iter()
            .filter_map(|(_, (attribute, _, _))| self.switcher_filter(attribute).map(|v| (*attribute, v)))
            .collect()
    }

    // ---- keyboard shortcuts --------------------------------------------

    /// (index among root children of its keyboard, index in it) of the last
    /// `<default/>`, after which keybinds replace labwc's own.
    fn last_default(&self) -> Option<(usize, usize)> {
        self.root.children.iter().enumerate().rev().find_map(|(ki, n)| match n {
            Node::Element(k) if k.name == "keyboard" => {
                k.children.iter().rposition(|c| matches!(c, Node::Element(d) if d.name == "default")).map(|di| (ki, di))
            }
            _ => None,
        })
    }

    /// labwc loads its own keybinds when the file binds no key at all:
    /// spell that out as `<default/>` before writing the first one.
    fn materialize_defaults(&mut self) {
        let binds_any = self.root.find_all("keyboard/keybind").iter().any(|b| b.attr("key").is_some());
        if !binds_any && self.last_default().is_none() {
            let keyboard = self.root.child_or_insert("keyboard");
            keyboard.children.insert(0, Node::Element(Element::new("default")));
            self.dirty.insert("rc.xml");
        }
    }

    /// The keys labwc binds, as it reads rc.xml: keybinds in document order,
    /// its own at each `<default/>` (or all of them when the file binds no
    /// key), the last keybind per key wins and an action-less one unbinds
    /// it. (key, owner, whether it is one of labwc's own), in file order.
    /// Keybinds of shortcuts labwc cannot run now count as other bindings.
    fn effective_keybinds(&self) -> Vec<(String, KeybindOwner, bool)> {
        let describe = |action: Option<&Element>| {
            action.and_then(|a| a.attr("command").or(a.attr("name"))).unwrap_or_default().to_owned()
        };
        let shortcut = |action: &Element| shortcut_of_action(action).filter(|id| self.supports_shortcut(id));
        let labwc = |entries: &mut Vec<(String, Option<KeybindOwner>, bool)>| {
            for (key, name, attrs) in LABWC_DEFAULT_KEYBINDS {
                let action = default_action(name, attrs);
                let owner = match shortcut(&action) {
                    Some(id) => KeybindOwner::Shortcut(id),
                    None => KeybindOwner::LabwcDefault(describe(Some(&action))),
                };
                entries.push((key.to_string(), Some(owner), true));
            }
        };
        let mut entries = Vec::new();
        let mut custom = 0;
        for keyboard in self.root.elements().filter(|e| e.name == "keyboard") {
            for e in keyboard.elements() {
                if e.name == "default" {
                    labwc(&mut entries);
                    continue;
                }
                if e.name != "keybind" {
                    continue;
                }
                let is_custom = CustomShortcut::from_element(e).is_some();
                custom += is_custom as usize;
                let Some(key) = e.attr("key") else { continue };
                let action = e.find("action");
                let owner = if is_custom {
                    Some(KeybindOwner::Custom(custom - 1))
                } else if let Some(id) = shortcut_of(e).and_then(|_| action).and_then(shortcut) {
                    Some(KeybindOwner::Shortcut(id))
                } else {
                    action.map(|a| KeybindOwner::Other(describe(Some(a))))
                };
                entries.push((key.to_owned(), owner, false));
            }
        }
        if entries.is_empty() {
            labwc(&mut entries);
        }
        let last: HashMap<String, usize> = entries.iter().enumerate().map(|(i, (k, _, _))| (canonical_binding(k), i)).collect();
        entries.into_iter().enumerate()
            .filter(|(i, (k, _, _))| last[&canonical_binding(k)] == *i)
            .filter_map(|(_, (k, owner, labwc))| Some((k, owner?, labwc)))
            .collect()
    }

    /// Every key labwc binds (see `effective_keybinds`) and what it does.
    pub fn keybinds(&self) -> Vec<(String, KeybindOwner)> {
        self.effective_keybinds().into_iter().map(|(k, owner, _)| (k, owner)).collect()
    }

    /// The keybind (key as written, owner) binding `key` as labwc compares
    /// keys, other than `exclude`'s.
    pub fn conflict(&self, key: &str, exclude: Option<&KeybindOwner>) -> Option<(String, KeybindOwner)> {
        let wanted = canonical_binding(key);
        self.keybinds().into_iter().find(|(k, owner)| Some(owner) != exclude && canonical_binding(k) == wanted)
    }

    /// A shortcut's keys as written, and whether they are its defaults.
    pub fn shortcut_keys(&self, id: &str) -> (Vec<String>, bool) {
        let keys: Vec<String> = self.keybinds().into_iter()
            .filter(|(_, o)| matches!(o, KeybindOwner::Shortcut(s) if *s == id))
            .map(|(k, _)| k)
            .collect();
        let defaults = SHORTCUTS.iter().find(|s| s.0 == id).map(|s| s.3).unwrap_or_default();
        let set = |keys: &mut dyn Iterator<Item = &str>| keys.map(canonical_binding).collect::<BTreeSet<_>>();
        let is_default = set(&mut keys.iter().map(String::as_str)) == set(&mut defaults.iter().copied());
        (keys, is_default)
    }

    /// Whether a [`SHORTCUTS`] id can be bound now (Task view needs the overview).
    pub fn supports_shortcut(&self, id: &str) -> bool {
        SHORTCUTS.iter().any(|s| s.0 == id && (s.1 != "ToggleOverview" || self.supports("overview", "enabled")))
    }

    /// Unbind a key with an action-less keybind after the last `<default/>`.
    fn unbind_after_defaults(&mut self, key: &str) {
        self.materialize_defaults();
        let (ki, _) = self.last_default().expect("defaults");
        let Node::Element(keyboard) = &mut self.root.children[ki] else { unreachable!() };
        keyboard.sub("keybind", &[("key", key)]);
        self.dirty.insert("rc.xml");
    }

    /// Unbind one of labwc's own keybinds (not a shortcut's), so another
    /// shortcut can have its key.
    pub fn unbind_labwc_default(&mut self, key: &str) -> Result<()> {
        validate_key(key)?;
        let wanted = canonical_binding(key);
        let own = self.effective_keybinds().into_iter()
            .any(|(k, owner, labwc)| labwc && matches!(owner, KeybindOwner::LabwcDefault(_)) && canonical_binding(&k) == wanted);
        if !own {
            return invalid(format!("{key} is not one of labwc's own key bindings"));
        }
        self.unbind_after_defaults(key);
        Ok(())
    }

    /// Make Settings' keybinds for these keys (canonical) win as labwc
    /// reads them: drop action-less keybinds for them, and move those a
    /// later `<default/>` would replace right behind the last one.
    fn settle_keybinds(&mut self, keys: &HashSet<String>) {
        let default_keys: HashSet<String> = LABWC_DEFAULT_KEYBINDS.iter().map(|d| canonical_binding(d.0)).collect();
        let last = self.last_default();
        let mut moved = Vec::new();
        for (ki, node) in self.root.children.iter_mut().enumerate() {
            let Node::Element(keyboard) = node else { continue };
            if keyboard.name != "keyboard" {
                continue;
            }
            let mut ci = 0;
            keyboard.children.retain(|n| {
                let before = last.is_some_and(|(dki, di)| ki < dki || (ki == dki && ci < di));
                ci += 1;
                let Node::Element(b) = n else { return true };
                let Some(key) = b.attr("key").map(canonical_binding).filter(|k| b.name == "keybind" && keys.contains(k)) else {
                    return true;
                };
                if b.find("action").is_none() {
                    return false;
                }
                let mine = shortcut_of(b).is_some() || CustomShortcut::from_element(b).is_some();
                if before && mine && default_keys.contains(&key) {
                    moved.push(Node::Element(b.clone()));
                    return false;
                }
                true
            });
        }
        if let (false, Some((ki, di))) = (moved.is_empty(), self.last_default()) {
            let Node::Element(keyboard) = &mut self.root.children[ki] else { unreachable!() };
            keyboard.children.splice(di + 1..di + 1, moved);
        }
    }

    /// Bind a shortcut to these keys; none disables it. Its last keybind for
    /// a key that stays is kept as it is; new keys copy the first keybind's
    /// attributes and place. labwc's own keybinds of the shortcut are
    /// unbound with an action-less keybind, and its keybinds go where labwc
    /// keeps them.
    pub fn set_shortcut(&mut self, id: &str, keys: &[String]) -> Result<()> {
        let Some(&(id, action, attrs, _)) = SHORTCUTS.iter().find(|s| s.0 == id) else {
            return invalid(format!("Unknown shortcut: {id}"));
        };
        if !self.supports_shortcut(id) {
            return Err(Error::Unsupported(format!("The {id} shortcut is unavailable with labwc")));
        }
        let mut wanted: Vec<(&str, String)> = Vec::new();
        for key in keys {
            validate_key(key)?;
            let canonical = canonical_binding(key);
            if !wanted.iter().any(|(_, c)| *c == canonical) {
                wanted.push((key, canonical));
            }
        }
        let wanted_keys: HashSet<String> = wanted.iter().map(|(_, c)| c.clone()).collect();
        self.materialize_defaults();
        let effective = self.effective_keybinds();
        // The last of the shortcut's keybinds per key is the one labwc keeps.
        let mut last = HashMap::new();
        for (ki, node) in self.root.children.iter().enumerate() {
            let Node::Element(keyboard) = node else { continue };
            for (ci, child) in keyboard.children.iter().enumerate() {
                if let Node::Element(b) = child {
                    if keyboard.name == "keyboard" && b.name == "keybind" && shortcut_of(b) == Some(id) {
                        last.insert(canonical_binding(b.attr("key").unwrap_or_default()), (ki, ci));
                    }
                }
            }
        }
        let filters = self.switcher_filters();
        let mut first = None;
        let mut kept = HashSet::new();
        let mut removed = Vec::new();
        for (ki, node) in self.root.children.iter_mut().enumerate() {
            let Node::Element(keyboard) = node else { continue };
            if keyboard.name != "keyboard" {
                continue;
            }
            let (mut ci, mut index) = (0, 0);
            keyboard.children.retain(|n| {
                let here = (ki, ci);
                ci += 1;
                let keep = match n {
                    Node::Element(b) if b.name == "keybind" && shortcut_of(b) == Some(id) => {
                        let key = b.attr("key").map(canonical_binding);
                        let keep = key.as_ref().is_some_and(|k| wanted_keys.contains(k) && last.get(k) == Some(&here));
                        if keep {
                            kept.insert(key.unwrap());
                        } else if let Some(key) = b.attr("key") {
                            removed.push(key.to_owned());
                        }
                        first.get_or_insert_with(|| (ki, index + keep as usize, b.clone()));
                        keep
                    }
                    _ => true,
                };
                index += keep as usize;
                keep
            });
        }
        let (ki, mut at, template) = match first {
            Some(found) => found,
            None => {
                let mut bind = Element::new("keybind");
                let element = bind.push(default_action(action, attrs));
                if SWITCHER_ACTIONS.contains(&action) {
                    for (k, v) in &filters {
                        element.set_attr(k, v);
                    }
                }
                let len = self.root.child_or_insert("keyboard").children.len();
                (self.root.position("keyboard").expect("keyboard"), len, bind)
            }
        };
        let Node::Element(keyboard) = &mut self.root.children[ki] else { unreachable!() };
        for (key, _) in wanted.iter().filter(|(_, c)| !kept.contains(c)) {
            let mut bind = template.clone();
            set_key(&mut bind, key);
            keyboard.children.insert(at, Node::Element(bind));
            at += 1;
        }
        for (key, owner, labwc) in effective {
            if labwc && owner == KeybindOwner::Shortcut(id) && !wanted_keys.contains(&canonical_binding(&key)) {
                self.unbind_after_defaults(&key);
            }
        }
        self.settle_keybinds(&wanted_keys);
        // Without any key bound, labwc would load its own keybinds again.
        let binds_any = self.root.find_all("keyboard/keybind").iter().any(|b| b.attr("key").is_some());
        if let (false, None, Some(key)) = (binds_any, self.last_default(), removed.first()) {
            self.root.child_or_insert("keyboard").sub("keybind", &[("key", key)]);
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    /// Custom shortcuts in file order.
    pub fn custom_shortcuts(&self) -> Vec<CustomShortcut> {
        self.root.find_all("keyboard/keybind").into_iter().filter_map(CustomShortcut::from_element).collect()
    }

    /// Replace the custom shortcuts: the n-th is written over the n-th
    /// existing one (keeping its place and other attributes), extra ones are
    /// removed, new ones appended; one a `<default/>` would replace moves
    /// behind it. Other keybinds are never touched.
    pub fn set_custom_shortcuts(&mut self, shortcuts: &[CustomShortcut]) -> Result<()> {
        for s in shortcuts {
            s.validate()?;
        }
        self.materialize_defaults();
        let mut n = 0;
        for keyboard in self.root.elements_mut().filter(|e| e.name == "keyboard") {
            keyboard.children.retain_mut(|node| {
                let Node::Element(bind) = node else { return true };
                if bind.name != "keybind" || CustomShortcut::from_element(bind).is_none() {
                    return true;
                }
                n += 1;
                shortcuts.get(n - 1).map(|s| s.write(bind)).is_some()
            });
        }
        if shortcuts.len() > n {
            let keyboard = self.root.child_or_insert("keyboard");
            for s in &shortcuts[n..] {
                s.write(keyboard.sub("keybind", &[]));
            }
        }
        self.settle_keybinds(&shortcuts.iter().filter_map(|s| s.key.as_deref()).map(canonical_binding).collect());
        self.dirty.insert("rc.xml");
        Ok(())
    }

    // ---- outline rules -------------------------------------------------

    /// (index of the windowRules element among root children, start, end) child indexes.
    fn outline_block(&self) -> Result<Option<(usize, usize, usize)>> {
        for (pi, parent) in self.root.children.iter().enumerate() {
            let Node::Element(parent) = parent else { continue };
            if parent.name != "windowRules" {
                continue;
            }
            let (mut start, mut end) = (None, None);
            for (i, node) in parent.children.iter().enumerate() {
                if let Node::Comment(text) = node {
                    let text = text.trim();
                    let slot = if text == OUTLINE_START {
                        &mut start
                    } else if text == OUTLINE_END {
                        &mut end
                    } else {
                        continue;
                    };
                    if slot.is_some() {
                        return invalid("Duplicate Intide outline rule markers; repair rc.xml before editing");
                    }
                    *slot = Some(i);
                }
            }
            if start.is_none() && end.is_none() {
                continue;
            }
            let (Some(s), Some(e)) = (start, end) else {
                return invalid("Invalid Intide outline rule markers; repair rc.xml before editing");
            };
            if e <= s {
                return invalid("Invalid Intide outline rule markers; repair rc.xml before editing");
            }
            for node in &parent.children[s + 1..e] {
                match node {
                    Node::Text(t) if t.trim().is_empty() => {}
                    Node::Element(rule) if AppRule::from_element(rule).is_some() => {}
                    _ => {
                        return invalid(
                            "Custom content inside Intide outline block; move it outside before editing",
                        )
                    }
                }
            }
            return Ok(Some((pi, s, e)));
        }
        Ok(None)
    }

    fn root_child_mut(&mut self, index: usize) -> &mut Element {
        match &mut self.root.children[index] {
            Node::Element(e) => e,
            _ => unreachable!(),
        }
    }

    /// Ordered per-app rules of the Intide block; unrelated user rules are never edited.
    pub fn app_rules(&self) -> Result<Vec<AppRule>> {
        let Some((pi, s, e)) = self.outline_block()? else { return Ok(Vec::new()) };
        let Node::Element(parent) = &self.root.children[pi] else { unreachable!() };
        Ok(parent.children[s + 1..e]
            .iter()
            .filter_map(|n| match n {
                Node::Element(rule) => AppRule::from_element(rule),
                _ => None,
            })
            .collect())
    }

    pub fn set_app_rules(&mut self, rules: &[AppRule]) -> Result<()> {
        let mut seen = HashSet::new();
        for rule in rules {
            validate_labwc_glob(&rule.identifier).map_err(Error::Invalid)?;
            if !seen.insert(rule.identifier.to_lowercase()) {
                return invalid("App rules need unique app IDs or patterns");
            }
            for (field, value) in &rule.values {
                let Some((_, values)) = APP_RULE_FIELDS.iter().find(|(f, _)| f == field) else {
                    return invalid(format!("Unknown app rule setting: {field}"));
                };
                if !values.iter().any(|(v, _)| v == value) {
                    return invalid(format!("Invalid {field} for {}: {value}", rule.identifier));
                }
            }
            if !valid_factor(rule.touchpad_scroll) {
                return invalid(format!(
                    "Touchpad scroll speed for {} must be from {TOUCHPAD_SCROLL_MIN} to {TOUCHPAD_SCROLL_MAX}",
                    rule.identifier
                ));
            }
            if rule.outline_radius.is_some_and(|r| r > OUTLINE_RADIUS_MAX) {
                return invalid(format!("Outline radius for {} must be from 0 to {OUTLINE_RADIUS_MAX}", rule.identifier));
            }
        }
        // Later rules win in labwc: specific app IDs follow broad patterns.
        let mut ordered: Vec<&AppRule> = rules.iter().collect();
        ordered.sort_by_key(|r| !is_glob(&r.identifier));
        let nodes: Vec<Node> = ordered
            .into_iter()
            .map(|r| {
                let owned = r.attributes();
                let mut attrs: Vec<(&str, &str)> = vec![("identifier", r.identifier.as_str())];
                attrs.extend(owned.iter().map(|(k, v)| (k.as_str(), v.as_str())));
                Node::Element(Element::with_attrs("windowRule", &attrs))
            })
            .collect();
        self.replace_rule_block(nodes)
    }

    /// (native glob, outlined) for rules choosing a frame.
    pub fn outline_rules(&self) -> Result<Vec<(String, bool)>> {
        Ok(self
            .app_rules()?
            .into_iter()
            .filter(|r| r.get("frame") != "default")
            .map(|r| {
                let outlined = matches!(r.get("frame"), "outline" | "no-titlebar");
                (r.identifier, outlined)
            })
            .collect())
    }

    /// Set frames from (glob, outlined) pairs, keeping each rule's other
    /// settings. A rule whose frame is dropped keeps its other settings; it
    /// goes away only when nothing is left in it.
    pub fn set_outline_rules(&mut self, rules: &[(String, bool)]) -> Result<()> {
        let mut seen = HashSet::new();
        for (pattern, _) in rules {
            validate_labwc_glob(pattern).map_err(Error::Invalid)?;
            if !seen.insert(pattern.to_lowercase()) {
                return invalid("Outline rules need unique patterns and boolean enabled values");
            }
        }
        let existing = self.app_rules()?;
        let mut result: Vec<AppRule> = Vec::new();
        for (pattern, enabled) in rules {
            let mut rule = existing.iter().find(|r| &r.identifier == pattern).cloned().unwrap_or_else(|| AppRule::new(pattern));
            rule.set("frame", if *enabled { "outline" } else { "normal" });
            result.push(rule);
        }
        for rule in existing {
            if rules.iter().any(|(p, _)| *p == rule.identifier) {
                continue;
            }
            let mut rule = rule;
            rule.set("frame", "default");
            if !rule.is_empty() {
                result.push(rule);
            }
        }
        self.set_app_rules(&result)
    }

    /// Per-device tablet settings (`<tablet><device>`), in file order.
    pub fn tablets(&self) -> Vec<TabletDevice> {
        self.root.find_all("tablet/device").into_iter().filter_map(TabletDevice::from_element).collect()
    }

    /// Replace the per-device tablet entries. Existing entries keep what Intide
    /// does not edit (an `<area>`); entries not listed are removed.
    pub fn set_tablets(&mut self, devices: &[TabletDevice]) -> Result<()> {
        let mut seen = HashSet::new();
        for d in devices {
            d.validate()?;
            if !seen.insert(d.name.trim().to_lowercase()) {
                return invalid(format!("{} is listed twice", d.name));
            }
        }
        if devices.is_empty() && self.root.find("tablet/device").is_none() {
            return Ok(());
        }
        let tablet = self.root.child_or_insert("tablet");
        tablet.remove_where(|e| {
            e.name == "device" && !setting(e, "name").is_some_and(|n| devices.iter().any(|d| same_name(&d.name, &n)))
        });
        for d in devices {
            let existing = tablet.children.iter().position(|n| {
                matches!(n, Node::Element(e) if e.name == "device" && setting(e, "name").is_some_and(|n| same_name(&n, &d.name)))
            });
            let entry = match existing {
                Some(i) => match &mut tablet.children[i] {
                    Node::Element(e) => e,
                    _ => unreachable!(),
                },
                None => tablet.push(Element::new("device")),
            };
            put_setting(entry, "name", Some(d.name.trim()));
            for (key, value) in d.attributes() {
                put_setting(entry, key, value.as_deref());
            }
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    /// (touch device name, output) for `<touch deviceName mapToOutput>` entries.
    pub fn touch_outputs(&self) -> Vec<(String, String)> {
        self.root
            .find_all("touch")
            .into_iter()
            .filter_map(|e| Some((setting(e, "deviceName")?.trim().to_owned(), setting(e, "mapToOutput")?.trim().to_owned())))
            .filter(|(d, o)| !d.is_empty() && !o.is_empty())
            .collect()
    }

    /// Map one touchscreen to an output; an empty output spans every display.
    /// An entry left with nothing but its device name is removed.
    pub fn set_touch_output(&mut self, device: &str, output: &str) -> Result<()> {
        if device.trim().is_empty() {
            return invalid("A touch device needs a name");
        }
        let matches = |e: &Element| e.name == "touch" && setting(e, "deviceName").is_some_and(|n| same_name(&n, device));
        let index = self.root.children.iter().rposition(|n| matches!(n, Node::Element(e) if matches(e)));
        let output = output.trim();
        let index = match index {
            Some(i) => i,
            None if output.is_empty() => return Ok(()),
            None => {
                self.root.push(Element::with_attrs("touch", &[("deviceName", device.trim())]));
                self.root.children.len() - 1
            }
        };
        let Node::Element(entry) = &mut self.root.children[index] else { unreachable!() };
        put_setting(entry, "mapToOutput", (!output.is_empty()).then_some(output));
        let bare = entry.elements().next().is_none() && entry.attrs.iter().all(|(k, _)| k.eq_ignore_ascii_case("deviceName"));
        if bare {
            self.root.children.remove(index);
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    fn replace_rule_block(&mut self, rules: Vec<Node>) -> Result<()> {
        let (pi, start) = match self.outline_block()? {
            Some((pi, s, e)) => {
                self.root_child_mut(pi).children.drain(s..=e);
                (pi, s)
            }
            None => {
                let pi = match self.root.position("windowRules") {
                    Some(pi) => pi,
                    None => {
                        self.root.push(Element::new("windowRules"));
                        self.root.children.len() - 1
                    }
                };
                let len = self.root_child_mut(pi).children.len();
                (pi, len)
            }
        };
        let mut nodes = vec![Node::Comment(OUTLINE_START.into())];
        nodes.extend(rules);
        nodes.push(Node::Comment(OUTLINE_END.into()));
        self.root_child_mut(pi).children.splice(start..start, nodes);
        self.dirty.insert("rc.xml");
        Ok(())
    }

    // ---- defaults ------------------------------------------------------

    /// Fill Intide defaults and retire obsolete defaults, preserving custom configuration.
    pub fn initialize_preferences(&mut self) -> Result<()> {
        let mut removed = 0;
        for keyboard in self.root.elements_mut().filter(|e| e.name == "keyboard") {
            removed += keyboard.remove_where(|b| {
                b.name == "keybind"
                    && b.attrs == [("key".to_owned(), "C-S-i".to_owned())]
                    && {
                        let nodes: Vec<&Node> = b
                            .children
                            .iter()
                            .filter(|n| !matches!(n, Node::Text(t) if t.trim().is_empty()))
                            .collect();
                        matches!(nodes.as_slice(), [Node::Element(a)]
                            if a.name == "action"
                                && a.attrs == [("name".to_owned(), "PerformanceInspector".to_owned())]
                                && a.elements().next().is_none())
                    }
            });
        }
        if removed > 0 {
            self.dirty.insert("rc.xml");
        }
        for (section, key, value) in [("labwc", "theme_name", "Intide"), ("labwc", "shadows", "true")] {
            if self.get(section, key).is_none() {
                self.set(section, key, value)?;
            }
        }
        let theme = self.root.child_or_insert("theme");
        let generic_font = theme.elements().any(|f| f.name == "font" && f.attr("place").is_none());
        let mut added = false;
        if !generic_font {
            for (place, size) in [("ActiveWindow", 9), ("InactiveWindow", 9), ("OnScreenDisplay", 10)] {
                if theme.find(&format!("font[@place='{place}']")).is_none() {
                    let font = theme.sub("font", &[("place", place)]);
                    font.sub("name", &[]).set_text("Segoe UI");
                    font.sub("size", &[]).set_text(&size.to_string());
                    added = true;
                }
            }
        }
        if added {
            self.dirty.insert("rc.xml");
        }
        self.initialize_app_windows_binding();
        self.initialize_touch_keyboard_binding();
        self.initialize_stylus3_map();
        if self.root.find("windowSwitcher").is_none() {
            let switcher = Element::parse(
                br#"<windowSwitcher preview="no" outlines="no"><osd show="yes" style="thumbnail" output="focused" thumbnailLabelFormat="%T"/></windowSwitcher>"#,
            )
            .expect("static XML");
            self.root.push(switcher);
            self.dirty.insert("rc.xml");
        }
        if self.outline_block()?.is_none() {
            let external = !self.root.find_all("windowRules/windowRule[@outlineFrame]").is_empty();
            let rules: Vec<(String, bool)> = if external {
                Vec::new()
            } else {
                DEFAULT_OUTLINE_PATTERNS.iter().map(|p| (p.to_string(), true)).collect()
            };
            self.set_outline_rules(&rules)?;
        }
        Ok(())
    }

    /// Alt+` and Alt+Shift+` switch between the windows of the focused app,
    /// added once (later removal sticks) where the keys are free, with the
    /// same filters as Alt+Tab.
    fn initialize_app_windows_binding(&mut self) {
        if self.root.has_comment(APP_WINDOWS_MARKER) {
            return;
        }
        let filters = self.switcher_filters();
        let occupied: HashSet<String> = self.root.find_all("keyboard/keybind").iter()
            .map(|b| canonical_binding(b.attr("key").unwrap_or_default())).collect();
        let keyboard = self.root.child_or_insert("keyboard");
        for (key, action) in [("A-grave", "NextWindow"), ("A-S-grave", "PreviousWindow")] {
            if occupied.contains(&canonical_binding(key)) {
                continue;
            }
            let element = keyboard.sub("keybind", &[("key", key)]).sub("action", &[("name", action), ("identifier", "current")]);
            for (attribute, value) in &filters {
                element.set_attr(attribute, value);
            }
        }
        keyboard.children.push(Node::Comment(APP_WINDOWS_MARKER.into()));
        self.dirty.insert("rc.xml");
    }

    /// Win+Ctrl+O shows or hides the touch keyboard (Windows' On-Screen
    /// Keyboard shortcut), added once where the key is free.
    fn initialize_touch_keyboard_binding(&mut self) {
        if self.root.has_comment(TOUCH_KEYBOARD_MARKER) {
            return;
        }
        let taken = self.root.find_all("keyboard/keybind").iter()
            .any(|b| canonical_binding(b.attr("key").unwrap_or_default()) == canonical_binding("W-C-o"));
        let keyboard = self.root.child_or_insert("keyboard");
        if !taken {
            keyboard.sub("keybind", &[("key", "W-C-o")])
                .sub("action", &[("name", "Execute"), ("command", "intide-ctl touch-keyboard")]);
        }
        keyboard.children.push(Node::Comment(TOUCH_KEYBOARD_MARKER.into()));
        self.dirty.insert("rc.xml");
    }

    /// A pen's third button clicks as Side (labwc maps none by default),
    /// added once unless the profile maps Stylus3 already.
    fn initialize_stylus3_map(&mut self) {
        if self.root.has_comment(STYLUS3_MARKER) {
            return;
        }
        let mapped = self.root.find_all("tablet/map").iter()
            .any(|m| m.attr("button").is_some_and(|b| b.eq_ignore_ascii_case("Stylus3")));
        let tablet = self.root.child_or_insert("tablet");
        if !mapped {
            tablet.sub("map", &[("button", "Stylus3"), ("to", "Side")]);
        }
        tablet.children.push(Node::Comment(STYLUS3_MARKER.into()));
        self.dirty.insert("rc.xml");
    }

    /// Install overview shortcuts once after runtime negotiation, preserving later user edits.
    pub fn initialize_overview(&mut self) {
        if !self.supports("overview", "enabled") || self.root.has_comment(OVERVIEW_MARKER) {
            return;
        }
        // Behavior defaults belong to the compositor. Writing them here would
        // turn implicit defaults into user preferences and block opt-in imports.
        let existing: Vec<Element> = self.root.find_all("keyboard/keybind").into_iter().cloned().collect();
        let keyboard = self.root.child_or_insert("keyboard");
        // An existing overview shortcut is deliberate: do not add competing defaults.
        if !existing.iter().any(|b| b.find("action[@name='ToggleOverview']").is_some()) {
            let occupied: HashSet<String> =
                existing.iter().map(|b| canonical_binding(b.attr("key").unwrap_or_default())).collect();
            for key in ["W-w", "W-Tab"] {
                if !occupied.contains(&canonical_binding(key)) {
                    keyboard.children.push(Node::Comment(format!("intide:overview-binding:{key}")));
                    keyboard.sub("keybind", &[("key", key)]).sub("action", &[("name", "ToggleOverview")]);
                }
            }
        }
        keyboard.children.push(Node::Comment(OVERVIEW_MARKER.into()));
        self.dirty.insert("rc.xml");
    }

    // ---- options -------------------------------------------------------

    /// Path of the device element for `key`, creating it (and copying the
    /// fallback device's preferences) when `create`.
    fn device_parent(&mut self, category: &str, create: bool) -> Option<&mut Element> {
        let explicit = format!("libinput/device[@category='{category}']");
        if self.root.find(&explicit).is_some() {
            return self.root.find_mut(&explicit);
        }
        let fallback_index = |libinput: &Element| {
            libinput.children.iter().position(|n| {
                matches!(n, Node::Element(d) if d.name == "device"
                    && d.attr("category").unwrap_or("default") == "default")
            })
        };
        if create {
            let fallback = self
                .root
                .find("libinput")
                .and_then(|l| fallback_index(l).map(|i| l.children[i].clone()));
            let mut device = match fallback {
                Some(Node::Element(e)) => e,
                _ => Element::new("device"),
            };
            // Explicit categories stop matching fallback; retain its other preferences.
            device.set_attr("category", category);
            let libinput = self.root.child_or_insert("libinput");
            return Some(libinput.push(device));
        }
        let libinput = self.root.find_mut("libinput")?;
        let index = fallback_index(libinput)?;
        match &mut libinput.children[index] {
            Node::Element(e) => Some(e),
            _ => None,
        }
    }

    fn node(&mut self, section: &str, key: &str, create: bool) -> Option<&mut Element> {
        if section == "input" {
            if let Some((category, child)) = lookup(DEVICE, key) {
                let parent = self.device_parent(category, create)?;
                if parent.find(child).is_none() {
                    if !create {
                        return None;
                    }
                    parent.sub(child, &[]);
                }
                return parent.find_mut(child);
            }
        }
        let path = xml_path(section, key)?;
        let mut node = &mut self.root;
        for tag in path.split('/').filter(|t| !t.starts_with('@')) {
            if node.find(tag).is_none() {
                if !create {
                    return None;
                }
                node.sub(tag, &[]);
            }
            node = node.find_mut(tag)?;
        }
        Some(node)
    }

    fn node_ref(&self, section: &str, key: &str) -> Option<&Element> {
        if section == "input" {
            if let Some((category, child)) = lookup(DEVICE, key) {
                let parent = self.root.find(&format!("libinput/device[@category='{category}']")).or_else(|| {
                    self.root
                        .find_all("libinput/device")
                        .into_iter()
                        .find(|d| d.attr("category").unwrap_or("default") == "default")
                })?;
                return parent.find(child);
            }
        }
        let path = xml_path(section, key)?;
        let tags: Vec<&str> = path.split('/').filter(|t| !t.starts_with('@')).collect();
        self.root.find(&tags.join("/"))
    }

    fn attribute(section: &str, key: &str) -> Option<String> {
        let path = xml_path(section, key)?;
        let last = path.rsplit('/').next()?;
        last.strip_prefix('@').map(str::to_owned)
    }

    fn line_key(section: &str, key: &str) -> Option<(&'static str, &'static str, char)> {
        if section == "input" {
            if let Some(field) = lookup(ENV, key) {
                return Some(("environment", field, '='));
            }
        }
        if section == "labwc" {
            if let Some(field) = lookup(THEME, key) {
                return Some(("themerc-override", field, ':'));
            }
        }
        None
    }

    fn line_field(line: &str, delimiter: char) -> Option<(&str, &str)> {
        line.split_once(delimiter).map(|(k, v)| (k.trim(), v.trim()))
    }

    /// The setting's value in Intide's vocabulary, `None` when unset or unsupported.
    pub fn get(&self, section: &str, key: &str) -> Option<String> {
        if !self.supports(section, key) {
            return None;
        }
        if let Some((attribute, _, _)) = lookup(SWITCHER_FILTERS, key) {
            return self.switcher_filter(attribute);
        }
        if let Some((name, field, delimiter)) = Self::line_key(section, key) {
            return self.lines[name]
                .iter()
                .filter_map(|l| Self::line_field(l, delimiter))
                .filter(|(k, _)| *k == field)
                .map(|(_, v)| v.to_owned())
                .last();
        }
        let node = self.node_ref(section, key);
        if let Some(attribute) = Self::attribute(section, key) {
            return node.and_then(|n| n.attr(&attribute)).map(str::to_owned);
        }
        let raw = node?.text()?;
        let raw = raw.trim();
        if key == "tearing_mode" {
            // labwc reads any true boolean as "yes" and everything unknown as "no".
            let lower = raw.to_lowercase();
            return Some(match lower.as_str() {
                "fullscreen" => "fullscreen",
                "fullscreenforced" => "fullscreenForced",
                "yes" | "true" | "on" => "yes",
                _ => "no",
            }.into());
        }
        if key == "vrr_mode" {
            // "no" leaves VRR on wherever a display allows it, like "yes".
            return Some(if raw.eq_ignore_ascii_case("fullscreen") { "fullscreen" } else { "always" }.into());
        }
        if key == "3fg_drag" && raw.eq_ignore_ascii_case("yes") {
            return Some("3fg-drag-enabled-3fg".into());
        }
        if let Some(values) = lookup(ENUM, key) {
            return values.iter().find(|(_, v)| *v == Some(raw)).map(|(k, _)| k.to_string());
        }
        if key == "disable_touchpad_while_mouse" {
            return Some(if raw == "disabledOnExternalMouse" { "true" } else { "false" }.into());
        }
        if BOOL.contains(&key) {
            let lower = raw.to_lowercase();
            if lower == "timeout" {
                return None; // Not equivalent to persistent drag lock.
            }
            return Some(if matches!(lower.as_str(), "true" | "yes" | "on" | "1") { "true" } else { "false" }.into());
        }
        Some(raw.to_owned())
    }

    pub fn get_or(&self, section: &str, key: &str, default: &str) -> String {
        self.get(section, key).unwrap_or_else(|| default.to_owned())
    }

    pub fn set(&mut self, section: &str, key: &str, value: impl ToString) -> Result<()> {
        if !self.supports(section, key) {
            return Err(Error::Unsupported(format!("{section}/{key} is unavailable with labwc")));
        }
        if lookup(SWITCHER_FILTERS, key).is_some() {
            return self.set_switcher_filter(key, Some(&value.to_string()));
        }
        let mut value = value.to_string();
        if value.contains(['\n', '\r', '\0']) {
            return invalid("Configuration values must be single-line text");
        }
        if BOOL.contains(&key) {
            let lower = value.to_lowercase();
            if !matches!(lower.as_str(), "true" | "false" | "yes" | "no" | "on" | "off" | "1" | "0") {
                return invalid(format!("Invalid boolean for {section}/{key}"));
            }
            let enabled = matches!(lower.as_str(), "true" | "yes" | "on" | "1");
            value = match key {
                "disable_touchpad_while_mouse" => if enabled { "disabledOnExternalMouse" } else { "yes" },
                "kb_numlock_default_state" => if enabled { "on" } else { "off" },
                _ => if enabled { "yes" } else { "no" },
            }
            .to_owned();
        } else if section == "overview" && key == "fingers" {
            match value.parse::<u32>() {
                Ok(n) if (2..=5).contains(&n) && value.bytes().all(|b| b.is_ascii_digit()) => value = n.to_string(),
                _ => return invalid("Overview fingers must be an integer from 2 to 5"),
            }
        } else if key == "switcher_style" {
            if value != "classic" && value != "thumbnail" {
                return invalid("Switcher style must be classic or thumbnail");
            }
        } else if let Some(values) = lookup(ENUM, key) {
            match values.iter().find(|(k, _)| *k == value) {
                None => return invalid(format!("Invalid value for {section}/{key}: {value}")),
                Some((_, None)) => return self.remove(section, key),
                Some((_, Some(native))) => value = native.to_string(),
            }
        } else if matches!(key, "mouse_cursor_speed" | "touchpad_cursor_speed" | "mouse_scroll_speed" | "touchpad_scroll_speed") {
            let number: f64 = value.trim().parse().map_err(|_| Error::Invalid(format!("Invalid speed for {section}/{key}")))?;
            let in_range = if key.contains("cursor") { (-1.0..=1.0).contains(&number) } else { number > 0.0 };
            if !number.is_finite() || !in_range {
                return invalid(format!("Invalid speed for {section}/{key}"));
            }
        } else if matches!(key, "cursor_size" | "kb_repeat_rate" | "kb_repeat_delay" | "corner_radius" | "border_width") {
            let number: i64 = value.trim().parse().map_err(|_| Error::Invalid(format!("Invalid size/rate for {section}/{key}")))?;
            if number < 0 || (key == "cursor_size" && number == 0) {
                return invalid(format!("Invalid size/rate for {section}/{key}"));
            }
            value = number.to_string();
            if key == "cursor_size" && self.get("input", "cursor_theme").is_none_or(|t| t.is_empty()) {
                let theme = env::var("XCURSOR_THEME").ok().filter(|t| !t.is_empty()).unwrap_or_else(|| "default".into());
                self.set("input", "cursor_theme", theme)?;
            }
        } else if section == "labwc" && key.ends_with("_color") && !is_color(&value) {
            return invalid("Expected #rrggbb or #rrggbbaa color");
        }
        if let Some((name, field, delimiter)) = Self::line_key(section, key) {
            let lines = self.lines.get_mut(name).unwrap();
            if name == "themerc-override" {
                let marker = format!("{PALETTE_ENTRY}{field}:");
                lines.retain(|l| !l.starts_with(&marker));
            }
            lines.retain(|l| l.split(delimiter).next().map(str::trim) != Some(field));
            lines.push(format!("{field}{delimiter}{value}"));
            self.dirty.insert(name);
        } else {
            let attribute = Self::attribute(section, key);
            let node = self.node(section, key, true).expect("created");
            match attribute {
                Some(attribute) => node.set_attr(&attribute, &value),
                None => node.set_text(&value),
            }
            self.dirty.insert("rc.xml");
        }
        Ok(())
    }

    pub fn remove(&mut self, section: &str, key: &str) -> Result<()> {
        if !self.supports(section, key) {
            return Err(Error::Unsupported(format!("{section}/{key} is unavailable with labwc")));
        }
        if lookup(SWITCHER_FILTERS, key).is_some() {
            return self.set_switcher_filter(key, None);
        }
        if let Some((name, field, delimiter)) = Self::line_key(section, key) {
            let lines = self.lines.get_mut(name).unwrap();
            if name == "themerc-override" {
                let marker = format!("{PALETTE_ENTRY}{field}:");
                lines.retain(|l| !l.starts_with(&marker));
            }
lines.retain(|l| l.split(delimiter).next().map(str::trim) != Some(field));
            self.dirty.insert(name);
            return Ok(());
        }
        if self.node_ref(section, key).is_none() {
            return Ok(());
        }
        if let Some(attribute) = Self::attribute(section, key) {
            if let Some(node) = self.node(section, key, false) {
                node.remove_attr(&attribute);
            }
            self.dirty.insert("rc.xml");
            return Ok(());
        }
        // Remove the element from its parent.
        if section == "input" {
            if let Some((category, child)) = lookup(DEVICE, key) {
                if let Some(parent) = self.device_parent(category, true) {
                    parent.remove_where(|e| e.name == child);
                }
                self.dirty.insert("rc.xml");
                return Ok(());
            }
        }
        let path = xml_path(section, key).unwrap();
        let (parent_path, leaf) = path.rsplit_once('/').unwrap_or(("", path.as_str()));
        let parent = if parent_path.is_empty() { Some(&mut self.root) } else { self.root.find_mut(parent_path) };
        if let Some(parent) = parent {
            if let Some(i) = parent.position(leaf) {
                parent.children.remove(i);
            }
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    // ---- fonts and palette ---------------------------------------------

    /// Current title font: (family, size, weight, slant) when both places agree.
    pub fn title_font(&self) -> Option<(String, String, String, String)> {
        let theme = self.root.find("theme")?;
        let font = theme.find("font[@place='ActiveWindow']")?;
        Some((
            font.find_text("name")?,
            font.find_text("size").unwrap_or_default(),
            font.find_text("weight").unwrap_or_else(|| "normal".into()),
            font.find_text("slant").unwrap_or_else(|| "normal".into()),
        ))
    }

    /// Title bar font for both active states. Written after any generic
    /// `<font>` so it wins: labwc applies font elements in document order.
    pub fn set_title_font(&mut self, family: &str, size: f64, weight: &str, slant: &str) -> Result<()> {
        let family = family.trim();
        if family.is_empty() || family.contains(['\n', '\r', '\0']) {
            return invalid("Invalid font family");
        }
        if !(1.0..=72.0).contains(&size) {
            return invalid("Invalid font size");
        }
        if !FONT_WEIGHTS.contains(&weight) || !FONT_SLANTS.contains(&slant) {
            return invalid("Invalid font weight or slant");
        }
        let size_text = format_g(size);
        let theme = self.root.child_or_insert("theme");
        let wanted: Vec<(String, String, String, String, String)> = TITLE_FONT_PLACES
            .iter()
            .map(|p| (p.to_string(), family.to_owned(), size_text.clone(), weight.to_owned(), slant.to_owned()))
            .collect();
        let fonts: Vec<&Element> = theme.elements().filter(|e| e.name == "font").collect();
        let current: Vec<_> = fonts
            .iter()
            .filter(|f| f.attr("place").is_some_and(|p| TITLE_FONT_PLACES.contains(&p)))
            .map(|f| {
                (
                    f.attr("place").unwrap_or_default().to_owned(),
                    f.find_text("name").unwrap_or_default(),
                    f.find_text("size").unwrap_or_default(),
                    f.find_text("weight").unwrap_or_else(|| "normal".into()),
                    f.find_text("slant").unwrap_or_else(|| "normal".into()),
                )
            })
            .collect();
        let n = TITLE_FONT_PLACES.len();
        let in_place = fonts.len() >= n
            && fonts[fonts.len() - n..].iter().map(|f| f.attr("place").unwrap_or_default()).eq(TITLE_FONT_PLACES.iter().copied());
        if current == wanted && in_place {
            return Ok(());
        }
        theme.remove_where(|e| e.name == "font" && e.attr("place").is_some_and(|p| TITLE_FONT_PLACES.contains(&p)));
        for place in TITLE_FONT_PLACES {
            let font = theme.sub("font", &[("place", place)]);
            for (tag, text) in [("name", family), ("size", &size_text), ("weight", weight), ("slant", slant)] {
                font.sub(tag, &[]).set_text(text);
            }
        }
        self.dirty.insert("rc.xml");
        Ok(())
    }

    /// Replace only marked, unchanged Intide colors; unmarked overrides belong to users.
    pub fn sync_palette(&mut self, palette: &[(&str, &str)]) -> Result<()> {
        let mut desired: Vec<(&str, &str)> = Vec::new();
        for (key, value) in palette {
            match lookup(THEME, key) {
                Some(field) if key.ends_with("_color") && is_color(value) => desired.push((field, value)),
                _ => return invalid(format!("Invalid palette entry: {key}")),
            }
        }
        let original = &self.lines["themerc-override"];
        let mut lines = Vec::new();
        let mut index = 0;
        while index < original.len() {
            let line = &original[index];
            if let Some(expected) = line.strip_prefix(PALETTE_ENTRY) {
                index += 1;
                if original.get(index).map(String::as_str) == Some(expected) {
                    index += 1;
                }
                // An edited value loses ownership; its line is retained on the next pass.
                continue;
            }
            lines.push(line.clone());
            index += 1;
        }
        let user_fields: HashSet<String> = lines
            .iter()
            .filter(|l| !l.trim_start().starts_with('#'))
            .filter_map(|l| l.split_once(':').map(|(k, _)| k.trim().to_owned()))
            .collect();
        // Pre-marker generated colors are indistinguishable from user overrides: never guess.
        for (field, value) in desired {
            if !user_fields.contains(field) {
                let line = format!("{field}:{value}");
                lines.push(format!("{PALETTE_ENTRY}{line}"));
                lines.push(line);
            }
        }
        if &lines != original {
            self.lines.insert("themerc-override", lines);
            self.dirty.insert("themerc-override");
        }
        Ok(())
    }

    /// Write changed files and (optionally) ask labwc to reload them.
    pub fn save(&mut self) -> Result<()> {
        self.save_with(true)
    }

    pub fn save_with(&mut self, reload_compositor: bool) -> Result<()> {
        if self.dirty.is_empty() {
            return Ok(());
        }
        // Check every source before writing, avoiding stale editors clobbering settings.
        for name in FILES {
            let current = read_no_symlink(&self.directory.join(name)).map_err(read_error)?;
            if current != self.original[name] {
                return Err(Error::Changed);
            }
        }
        for name in self.dirty.clone() {
            let data = if name == "rc.xml" {
                self.root.to_document()
            } else {
                let mut text = self.lines[name].join("\n");
                text.push('\n');
                text.into_bytes()
            };
            atomic_write(&self.directory.join(name), &data).map_err(|e| {
                Error::Io(format!("Could not save all labwc preferences; reopen Settings: {e}"))
            })?;
        }
        self.reload()?;
        if reload_compositor {
            reconfigure()?;
        }
        Ok(())
    }
}

/// Python's `f"{x:g}"` for the font sizes used here (no exponent forms).
pub fn format_g(value: f64) -> String {
    let mut s = format!("{value:.6}");
    if s.contains('.') {
        s = s.trim_end_matches('0').trim_end_matches('.').to_owned();
    }
    s
}

/// Set several `"section/key"` values in one write and reconfigure labwc.
pub fn set_options(options: &[(&str, String)]) -> Result<()> {
    let mut config = LabwcConfig::open()?;
    for (full, value) in options {
        let (section, key) = full.split_once('/').unwrap_or(("", full));
        config.set(section, key, value)?;
    }
    config.save()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn profile(rc: &str) -> (tempfile::TempDir, LabwcConfig) {
        let dir = tempfile::tempdir().unwrap();
        fs::write(dir.path().join("rc.xml"), rc).unwrap();
        let config = LabwcConfig::open_at(dir.path(), Some(true)).unwrap();
        (dir, config)
    }

    #[test]
    fn xml_options_roundtrip() {
        let (dir, mut c) = profile("<labwc_config><!-- mine --><theme><cornerRadius>4</cornerRadius></theme></labwc_config>");
        assert_eq!(c.get("labwc", "corner_radius").as_deref(), Some("4"));
        c.set("labwc", "corner_radius", 8).unwrap();
        c.set("labwc", "shadows", "true").unwrap();
        c.set("labwc", "switcher_style", "classic").unwrap();
        c.set("input", "kb_numlock_default_state", "true").unwrap();
        c.set("input", "return_pointer", false).unwrap();
        assert!(c.set("labwc", "switcher_style", "bogus").is_err());
        assert!(c.set("core", "nope", 1).is_err());
        c.save_with(false).unwrap();
        let text = fs::read_to_string(dir.path().join("rc.xml")).unwrap();
        assert!(text.contains("<!-- mine -->"));
        assert!(text.contains("<cornerRadius>8</cornerRadius>"));
        assert!(text.contains("<dropShadows>yes</dropShadows>"));
        assert!(text.contains("<osd style=\"classic\" />"));
        assert!(text.contains("<numlock>on</numlock>"));
        assert!(text.contains("<returnPointer>no</returnPointer>"));
        assert_eq!(c.get("input", "return_pointer").as_deref(), Some("false"));
        assert_eq!(c.get("labwc", "shadows").as_deref(), Some("true"));
        c.remove("labwc", "switcher_style").unwrap();
        assert_eq!(c.get("labwc", "switcher_style"), None);
    }

    #[test]
    fn device_options_copy_fallback() {
        let (_d, mut c) = profile(
            "<labwc_config><libinput><device><naturalScroll>yes</naturalScroll><tap>no</tap></device></libinput></labwc_config>",
        );
        assert_eq!(c.get("input", "tap_to_click").as_deref(), Some("false"));
        c.set("input", "tap_to_click", "true").unwrap();
        let touchpad = c.root.find("libinput/device[@category='touchpad']").unwrap();
        assert_eq!(touchpad.find_text("tap").as_deref(), Some("yes"));
        assert_eq!(touchpad.find_text("naturalScroll").as_deref(), Some("yes"));
        c.set("input", "click_method", "clickfinger").unwrap();
        assert_eq!(c.get("input", "click_method").as_deref(), Some("clickfinger"));
        c.set("input", "click_method", "default").unwrap();
        assert_eq!(c.get("input", "click_method"), None);
        assert_eq!(c.get("input", "natural_scroll").as_deref(), Some("true"));
    }

    #[test]
    fn line_options_and_palette() {
        let (dir, mut c) = profile("<labwc_config/>");
        fs::write(dir.path().join("themerc-override"), "osd.bg.color:#000000\n").unwrap();
        c.reload().unwrap();
        c.set("input", "xkb_layout", "us,de").unwrap();
        c.set("input", "cursor_size", 32).unwrap();
        assert_eq!(c.get("input", "xkb_layout").as_deref(), Some("us,de"));
        assert!(c.get("input", "cursor_theme").is_some());
        c.sync_palette(&[("osd_background_color", "#111111"), ("osd_text_color", "#eeeeee")]).unwrap();
        c.save_with(false).unwrap();
        let theme = fs::read_to_string(dir.path().join("themerc-override")).unwrap();
        assert_eq!(theme, "osd.bg.color:#000000\n# intide:palette osd.label.text.color:#eeeeee\nosd.label.text.color:#eeeeee\n");
        c.sync_palette(&[("osd_text_color", "#dddddd")]).unwrap();
        assert!(c.lines["themerc-override"].contains(&"osd.label.text.color:#dddddd".to_owned()));
        assert!(!c.lines["themerc-override"].contains(&"osd.label.text.color:#eeeeee".to_owned()));
        let env = fs::read_to_string(dir.path().join("environment")).unwrap();
        assert!(env.contains("XKB_DEFAULT_LAYOUT=us,de\n"));
    }

    #[test]
    fn defaults_outline_and_overview() {
        let (_d, mut c) = profile(
            "<labwc_config><theme/><keyboard><keybind key=\"C-S-i\"><action name=\"PerformanceInspector\"/></keybind><keybind key=\"w-W\"><action name=\"Close\"/></keybind></keyboard></labwc_config>",
        );
        c.initialize_preferences().unwrap();
        assert!(c.root.find("keyboard/keybind[@key='C-S-i']").is_none());
        assert_eq!(c.get("labwc", "theme_name").as_deref(), Some("Intide"));
        assert_eq!(c.root.find_all("theme/font").len(), 3);
        assert!(c.root.find("windowSwitcher/osd[@style='thumbnail']").is_some());
        assert_eq!(c.outline_rules().unwrap().len(), DEFAULT_OUTLINE_PATTERNS.len());
        c.set_outline_rules(&[("foo".into(), false), ("bar*".into(), true)]).unwrap();
        assert_eq!(c.outline_rules().unwrap(), vec![("bar*".into(), true), ("foo".into(), false)]);
        assert!(c.set_outline_rules(&[("a".into(), true), ("A".into(), false)]).is_err());
        c.initialize_overview();
        // W-w is taken (as w-W), only W-Tab is added.
        assert!(c.root.find("keyboard/keybind[@key='W-Tab']/action[@name='ToggleOverview']").is_some());
        assert!(c.root.find("keyboard/keybind[@key='W-w']").is_none());
        let before = c.root.clone();
        c.initialize_overview();
        assert_eq!(before, c.root);
    }

    #[test]
    fn overview_defaults_need_negotiation_and_respect_edits() {
        let rc = "<labwc_config><keyboard><keybind key=\"A-Tab\"><action name=\"NextWindow\"/></keybind></keyboard><windowSwitcher preview=\"yes\"/></labwc_config>";
        let dir = tempfile::tempdir().unwrap();
        fs::write(dir.path().join("rc.xml"), rc).unwrap();
        // Not negotiated: nothing is written.
        let mut c = LabwcConfig::open_at(dir.path(), Some(false)).unwrap();
        c.initialize_overview();
        assert!(!c.is_dirty());
        let mut c = LabwcConfig::open_at(dir.path(), Some(true)).unwrap();
        c.initialize_overview();
        c.save_with(false).unwrap();
        let keys: Vec<&str> = c.root.find_all("keyboard/keybind").iter().map(|b| b.attr("key").unwrap()).collect();
        assert_eq!(keys, ["A-Tab", "W-w", "W-Tab"]);
        assert_eq!(c.root.find("windowSwitcher").unwrap().attr("preview"), Some("yes"));
        // Behavior defaults belong to the compositor.
        assert!(c.root.find("core/overview").is_none());
        // A binding removed after initialization stays removed.
        let text = fs::read_to_string(dir.path().join("rc.xml")).unwrap().replace("<keybind key=\"W-w\"><action name=\"ToggleOverview\" /></keybind>", "");
        fs::write(dir.path().join("rc.xml"), &text).unwrap();
        let mut c = LabwcConfig::open_at(dir.path(), Some(true)).unwrap();
        c.initialize_overview();
        assert!(!c.is_dirty());
        // An existing overview shortcut is deliberate: no competing defaults.
        fs::write(dir.path().join("rc.xml"), "<labwc_config><core><overview><fingers>5</fingers></overview></core><keyboard><keybind key=\"C-o\"><action name=\"ToggleOverview\"/></keybind></keyboard></labwc_config>").unwrap();
        let mut c = LabwcConfig::open_at(dir.path(), Some(true)).unwrap();
        c.initialize_overview();
        assert_eq!(c.root.find_all("keyboard/keybind").len(), 1);
        assert_eq!(c.get("overview", "fingers").as_deref(), Some("5"));
    }

    fn rule(id: &str, values: &[(&str, &str)]) -> AppRule {
        let mut r = AppRule::new(id);
        for (f, v) in values {
            r.set(f, v);
        }
        r
    }

    #[test]
    fn app_rules_round_trip_and_keep_settings() {
        let (_d, mut c) = profile("<labwc_config><windowRules><windowRule identifier=\"custom*\" serverDecoration=\"no\"/></windowRules></labwc_config>");
        c.set_app_rules(&[
            rule("foot", &[("frame", "no-titlebar"), ("titlebar", "dark")]),
            rule("*chrome-*", &[("frame", "outline"), ("vrr", "never")]),
            AppRule::new("code"),
        ]).unwrap();
        c.save_with(false).unwrap();
        let rules = c.root.find_all("windowRules/windowRule");
        let attrs = |i: usize| rules[i].attrs.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" ");
        assert_eq!(attrs(1), "identifier=*chrome-* outlineFrame=yes adaptiveSync=no");
        assert_eq!(attrs(2), "identifier=foot serverDecoration=no outlineFrame=yes titlebarTheme=dark");
        assert_eq!(attrs(3), "identifier=code");
        let ids: Vec<String> = c.app_rules().unwrap().into_iter().map(|r| r.identifier).collect();
        assert_eq!(ids, ["*chrome-*", "foot", "code"]);
        assert_eq!(c.app_rules().unwrap()[1], rule("foot", &[("frame", "no-titlebar"), ("titlebar", "dark")]));
        // The outline editor keeps a rule's other settings, also when its frame goes.
        c.set_outline_rules(&[("foot".into(), false)]).unwrap();
        assert_eq!(c.app_rules().unwrap(), vec![rule("*chrome-*", &[("vrr", "never")]), rule("foot", &[("frame", "normal"), ("titlebar", "dark")])]);
        c.set_outline_rules(&[]).unwrap();
        assert_eq!(c.app_rules().unwrap(), vec![rule("*chrome-*", &[("vrr", "never")]), rule("foot", &[("titlebar", "dark")])]);
        for bad in [rule("x", &[("titlebar", "blue")]), rule("x", &[("frame", "none")]), rule("x", &[("color", "red")])] {
            assert!(c.set_app_rules(&[bad]).is_err());
        }
        assert!(c.set_app_rules(&[AppRule::new("x"), AppRule::new("X")]).is_err());
        // Foreign attributes in the block are custom content.
        let text = c.root.to_string_fragment().replace("titlebarTheme=\"dark\"", "titlebarTheme=\"dark\" title=\"x\"");
        c.root = Element::parse(text.as_bytes()).unwrap();
        assert!(c.app_rules().is_err());
    }

    #[test]
    fn touchpad_scroll_factor() {
        let (_d, mut c) = profile("<labwc_config/>");
        let mut foot = rule("foot", &[("titlebar", "dark")]);
        foot.touchpad_scroll = 0.5;
        let mut fast = AppRule::new("fast");
        fast.touchpad_scroll = 2.0;
        c.set_app_rules(&[foot.clone(), fast.clone(), AppRule::new("plain")]).unwrap();
        let rules = c.root.find_all("windowRules/windowRule");
        assert_eq!(rules[0].attr(TOUCHPAD_SCROLL_ATTR), Some("0.5"));
        assert_eq!(rules[1].attr(TOUCHPAD_SCROLL_ATTR), Some("2"));
        assert_eq!(rules[2].attr(TOUCHPAD_SCROLL_ATTR), None); // 1.0 writes nothing
        assert_eq!(c.app_rules().unwrap(), vec![foot.clone(), fast, AppRule::new("plain")]);
        // Hundredths below 0.1 are kept.
        let mut slow = AppRule::new("slow");
        slow.touchpad_scroll = 0.05;
        c.set_app_rules(&[slow.clone()]).unwrap();
        assert_eq!(c.root.find_all("windowRules/windowRule")[0].attr(TOUCHPAD_SCROLL_ATTR), Some("0.05"));
        assert_eq!(c.app_rules().unwrap(), vec![slow]);
        // A rule with only a scroll factor survives losing its frame.
        let mut only = AppRule::new("only");
        only.touchpad_scroll = 0.25;
        only.set("frame", "outline");
        c.set_app_rules(&[only]).unwrap();
        c.set_outline_rules(&[]).unwrap();
        assert_eq!(c.app_rules().unwrap()[0].touchpad_scroll, 0.25);
        for bad in [0.0, 0.004, -1.0, 10.5, f64::NAN] {
            foot.touchpad_scroll = bad;
            assert!(c.set_app_rules(&[foot.clone()]).is_err());
        }
        // An unparsable factor in the block is custom content.
        let text = c.root.to_string_fragment().replace("0.25", "fast");
        c.root = Element::parse(text.as_bytes()).unwrap();
        assert!(c.app_rules().is_err());
    }

    #[test]
    fn outline_radius() {
        let (_d, mut c) = profile("<labwc_config/>");
        let mut foot = rule("foot", &[("frame", "outline")]);
        foot.outline_radius = Some(12);
        let mut square = AppRule::new("square");
        square.outline_radius = Some(0);
        c.set_app_rules(&[foot.clone(), square.clone(), AppRule::new("plain")]).unwrap();
        let rules = c.root.find_all("windowRules/windowRule");
        assert_eq!(rules[0].attr(OUTLINE_RADIUS_ATTR), Some("12"));
        assert_eq!(rules[1].attr(OUTLINE_RADIUS_ATTR), Some("0"));
        assert_eq!(rules[2].attr(OUTLINE_RADIUS_ATTR), None); // the theme's writes nothing
        assert_eq!(c.app_rules().unwrap(), vec![foot.clone(), square.clone(), AppRule::new("plain")]);
        // A rule with only a radius survives losing its frame.
        c.set_outline_rules(&[]).unwrap();
        assert_eq!(c.app_rules().unwrap()[1].outline_radius, Some(0));
        foot.outline_radius = Some(OUTLINE_RADIUS_MAX + 1);
        assert!(c.set_app_rules(&[foot]).is_err());
        // An unparsable radius in the block is custom content.
        let text = c.root.to_string_fragment().replace("outlineRadius=\"0\"", "outlineRadius=\"-1\"");
        c.root = Element::parse(text.as_bytes()).unwrap();
        assert!(c.app_rules().is_err());
    }

    #[test]
    fn tablet_devices() {
        let (_d, mut c) = profile(
            "<labwc_config><tablet rotate=\"0\"><map button=\"Tip\" to=\"Left\"/>\
             <device><name>Old Pen</name><rotate>90</rotate></device>\
             <device name=\"Wacom Movink 13 Pen\" maptooutput=\"DP-2\"><area top=\"5\"/></device>\
             </tablet></labwc_config>",
        );
        let mut movink = TabletDevice::new("Wacom Movink 13 Pen");
        movink.output = "DP-2".into();
        let mut old = TabletDevice::new("Old Pen");
        old.rotate = 90;
        assert_eq!(c.tablets(), vec![old, movink.clone()]);

        movink.output = "Wacom Tech Wacom DTH135 4EH01H1000229".into();
        movink.rotate = 180;
        movink.max_pressure = 0.8;
        c.set_tablets(&[movink.clone()]).unwrap();
        assert_eq!(c.tablets(), vec![movink.clone()]);
        let device = c.root.find("tablet/device").unwrap();
        assert_eq!(device.attr("mapToOutput"), Some("Wacom Tech Wacom DTH135 4EH01H1000229"));
        assert_eq!(device.attr("maptooutput"), None);
        assert_eq!(device.attr("rotate"), Some("180"));
        assert_eq!(device.attr("maxPressure"), Some("0.8"));
        assert_eq!(device.attr("minPressure"), None); // defaults write nothing
        assert!(device.find("area").is_some(), "keeps what Settings does not edit");
        assert!(c.root.find("tablet/map").is_some(), "keeps global button maps");

        // Back to defaults keeps a bare entry; dropping it removes it.
        c.set_tablets(&[TabletDevice::new("Wacom Movink 13 Pen")]).unwrap();
        assert_eq!(c.root.find("tablet/device").unwrap().attrs.len(), 1);
        c.set_tablets(&[]).unwrap();
        assert!(c.root.find("tablet/device").is_none());

        for bad in [
            TabletDevice { rotate: 45, ..TabletDevice::new("x") },
            TabletDevice { min_pressure: 0.5, max_pressure: 0.5, ..TabletDevice::new("x") },
            TabletDevice { sensitivity: 0.0, ..TabletDevice::new("x") },
            TabletDevice::new(" "),
        ] {
            assert!(c.set_tablets(&[bad]).is_err());
        }
        assert!(c.set_tablets(&[TabletDevice::new("a"), TabletDevice::new("A")]).is_err());
    }

    #[test]
    fn touch_outputs() {
        let (_d, mut c) = profile("<labwc_config><touch><mouseEmulation>no</mouseEmulation></touch></labwc_config>");
        c.set_touch_output("Wacom Movink 13 Finger", "DP-2").unwrap();
        assert_eq!(c.touch_outputs(), vec![("Wacom Movink 13 Finger".into(), "DP-2".into())]);
        c.set_touch_output("wacom movink 13 finger", "eDP-1").unwrap();
        assert_eq!(c.root.find_all("touch").len(), 2);
        assert_eq!(c.touch_outputs(), vec![("Wacom Movink 13 Finger".into(), "eDP-1".into())]);
        c.set_touch_output("Wacom Movink 13 Finger", "").unwrap();
        assert!(c.touch_outputs().is_empty());
        assert_eq!(c.root.find_all("touch").len(), 1, "the global <touch> stays");
        c.set_touch_output("Never mapped", "").unwrap();
        assert_eq!(c.root.find_all("touch").len(), 1);
    }

    #[test]
    fn switcher_filters() {
        let (dir, mut c) = profile("<labwc_config><keyboard><keybind key=\"A-Tab\"><action name=\"NextWindow\"/></keybind>\
            <keybind key=\"A-S-Tab\"><action name=\"PreviousWindow\"/></keybind>\
            <keybind key=\"W-x\"><action name=\"nextwindowimmediate\" identifier=\"current\"/></keybind>\
            <keybind key=\"W-e\"><action name=\"Execute\" command=\"x\"/></keybind></keyboard></labwc_config>");
        assert_eq!(c.get("labwc", "switcher_workspace"), None);
        c.set("labwc", "switcher_workspace", "all").unwrap();
        c.set("labwc", "switcher_output", "focused").unwrap();
        assert_eq!(c.get("labwc", "switcher_workspace").as_deref(), Some("all"));
        assert_eq!(c.get("labwc", "switcher_output").as_deref(), Some("focused"));
        assert!(c.set("labwc", "switcher_output", "cursor").is_err());
        c.save_with(false).unwrap();
        let text = fs::read_to_string(dir.path().join("rc.xml")).unwrap();
        assert_eq!(text.matches("workspace=\"all\"").count(), 3);
        assert_eq!(text.matches("output=\"focused\"").count(), 3);
        assert!(text.contains("<action name=\"Execute\" command=\"x\" />"));
        // labwc's defaults write nothing.
        c.set("labwc", "switcher_workspace", "current").unwrap();
        c.remove("labwc", "switcher_output").unwrap();
        assert_eq!(c.get("labwc", "switcher_workspace"), None);
        assert!(c.root.find_all("keyboard/keybind/action").iter().all(|a| a.attr("workspace").is_none() && a.attr("output").is_none()));
        // Alt+Tab from <default/> gets explicit bindings to carry a filter.
        let (_dir, mut c) = profile("<labwc_config><keyboard><default/></keyboard></labwc_config>");
        c.set("labwc", "switcher_workspace", "all").unwrap();
        assert_eq!(c.root.find("keyboard/keybind[@key='A-Tab']/action").unwrap().attr("workspace"), Some("all"));
        assert_eq!(c.root.find("keyboard/keybind[@key='A-S-Tab']/action").unwrap().attr("name"), Some("PreviousWindow"));
    }

    #[test]
    fn app_windows_binding_once() {
        let (_dir, mut c) = profile("<labwc_config><keyboard><keybind key=\"A-Tab\"><action name=\"NextWindow\" output=\"focused\"/></keybind></keyboard></labwc_config>");
        c.initialize_preferences().unwrap();
        let grave = c.root.find("keyboard/keybind[@key='A-grave']/action").unwrap();
        assert_eq!(grave.attr("name"), Some("NextWindow"));
        assert_eq!(grave.attr("identifier"), Some("current"));
        assert_eq!(grave.attr("output"), Some("focused"), "same filters as Alt+Tab");
        assert_eq!(c.root.find("keyboard/keybind[@key='A-S-grave']/action").unwrap().attr("name"), Some("PreviousWindow"));
        // Removed by the user, it stays removed.
        c.root.find_mut("keyboard").unwrap().remove_where(|b| b.attr("key").is_some_and(|k| k.contains("grave")));
        c.initialize_preferences().unwrap();
        assert!(c.root.find("keyboard/keybind[@key='A-grave']").is_none());
        // A key already taken is left alone.
        let (_dir, mut c) = profile("<labwc_config><keyboard><keybind key=\"Mod1-grave\"><action name=\"Execute\" command=\"x\"/></keybind></keyboard></labwc_config>");
        c.initialize_preferences().unwrap();
        assert_eq!(c.root.find_all("keyboard/keybind").iter().filter(|b| b.attr("key").is_some_and(|k| k.contains("grave"))).count(), 2);
        assert_eq!(c.root.find("keyboard/keybind[@key='Mod1-grave']/action").unwrap().attr("name"), Some("Execute"));
    }

    #[test]
    fn touch_keyboard_binding_once() {
        let (_dir, mut c) = profile("<labwc_config><keyboard/></labwc_config>");
        c.initialize_preferences().unwrap();
        let action = c.root.find("keyboard/keybind[@key='W-C-o']/action").unwrap();
        assert_eq!(action.attr("command"), Some("intide-ctl touch-keyboard"));
        // Removed by the user, it stays removed.
        c.root.find_mut("keyboard").unwrap().remove_where(|b| b.attr("key") == Some("W-C-o"));
        c.initialize_preferences().unwrap();
        assert!(c.root.find("keyboard/keybind[@key='W-C-o']").is_none());
        // A key already taken is left alone.
        let (_dir, mut c) = profile("<labwc_config><keyboard><keybind key=\"C-W-o\"><action name=\"Execute\" command=\"x\"/></keybind></keyboard></labwc_config>");
        c.initialize_preferences().unwrap();
        assert_eq!(c.root.find_all("keyboard/keybind[@key='W-C-o']").len(), 0);
        assert_eq!(c.root.find("keyboard/keybind[@key='C-W-o']/action").unwrap().attr("command"), Some("x"));
    }

    #[test]
    fn stylus3_map_once() {
        let (_dir, mut c) = profile("<labwc_config/>");
        c.initialize_preferences().unwrap();
        let map = c.root.find("tablet/map").unwrap();
        assert_eq!((map.attr("button"), map.attr("to")), (Some("Stylus3"), Some("Side")));
        // Removed by the user, it stays removed.
        c.root.find_mut("tablet").unwrap().remove_where(|m| m.name == "map");
        c.initialize_preferences().unwrap();
        assert!(c.root.find("tablet/map").is_none());
        // An existing Stylus3 mapping is kept.
        let (_dir, mut c) = profile("<labwc_config><tablet><map button=\"stylus3\" to=\"Middle\"/></tablet></labwc_config>");
        c.initialize_preferences().unwrap();
        assert_eq!(c.root.find_all("tablet/map").len(), 1);
        assert_eq!(c.root.find("tablet/map").unwrap().attr("to"), Some("Middle"));
    }

    #[test]
    fn canonical_binding_aliases() {
        assert_eq!(canonical_binding("Mod1-S-grave"), canonical_binding("S-A-grave"));
        assert_eq!(canonical_binding("Mod4-Tab"), canonical_binding("W-Tab"));
        assert_ne!(canonical_binding("A-Tab"), canonical_binding("W-Tab"));
        assert_eq!(canonical_binding("Mod5-x"), canonical_binding("M-x"));
        assert_eq!(canonical_binding("S-W--"), canonical_binding("W-S--"));
        assert_eq!(canonical_binding("W-"), canonical_binding("W--"));
    }

    #[test]
    fn tearing_mode() {
        let (_dir, mut c) = profile("<labwc_config />");
        assert_eq!(c.get("display", "tearing_mode"), None);
        c.set("display", "tearing_mode", "fullscreenForced").unwrap();
        assert_eq!(c.root.find_text("core/allowTearing").as_deref(), Some("fullscreenForced"));
        assert_eq!(c.get("display", "tearing_mode").as_deref(), Some("fullscreenForced"));
        c.root.find_mut("core/allowTearing").unwrap().set_text("True");
        assert_eq!(c.get("display", "tearing_mode").as_deref(), Some("yes"));
        c.set("display", "tearing_mode", "no").unwrap();
        assert!(c.root.find("core/allowTearing").is_none());
        assert!(c.set("display", "tearing_mode", "sometimes").is_err());
    }

    #[test]
    fn app_rule_tearing() {
        let (_dir, mut c) = profile("<labwc_config />");
        let rules = [rule("steam_app_*", &[("tearing", "fullscreen")]), rule("osu", &[("tearing", "always")]), rule("chromium", &[("tearing", "no")])];
        c.set_app_rules(&rules).unwrap();
        c.save_with(false).unwrap();
        assert_eq!(c.app_rules().unwrap(), rules.to_vec());
        let (_dir, c) = profile(&format!("<labwc_config><windowRules>{}<windowRule identifier=\"old\" allowTearing=\"yes\" />{}</windowRules></labwc_config>",
            "<!--intide:outline:start-->", "<!--intide:outline:end-->"));
        assert_eq!(c.app_rules().unwrap(), vec![rule("old", &[("tearing", "fullscreen")])]);
    }

    #[test]
    fn vrr_mode() {
        let (_d, mut c) = profile("<labwc_config/>");
        assert_eq!(c.get("display", "vrr_mode"), None);
        c.set("display", "vrr_mode", "always").unwrap();
        assert_eq!(c.root.find_text("core/adaptiveSync").as_deref(), Some("yes"));
        assert_eq!(c.get("display", "vrr_mode").as_deref(), Some("always"));
        c.root.find_mut("core/adaptiveSync").unwrap().set_text("no");
        assert_eq!(c.get("display", "vrr_mode").as_deref(), Some("always"));
        c.root.find_mut("core/adaptiveSync").unwrap().set_text("fullscreen");
        assert_eq!(c.get("display", "vrr_mode").as_deref(), Some("fullscreen"));
        c.set("display", "vrr_mode", "fullscreen").unwrap();
        assert!(c.root.find("core/adaptiveSync").is_none());
        assert!(c.set("display", "vrr_mode", "sometimes").is_err());
    }

    #[test]
    fn globs_detected() {
        assert!(is_glob("*chrome-*") && is_glob("a?b"));
        assert!(!is_glob("a\\*b") && !is_glob("code"));
    }

    #[test]
    fn title_font_written_last() {
        let (_d, mut c) = profile("<labwc_config><theme><font><name>Sans</name></font></theme></labwc_config>");
        c.set_title_font("Inter", 10.0, "bold", "normal").unwrap();
        let fonts = c.root.find_all("theme/font");
        assert_eq!(fonts.len(), 3);
        assert_eq!(fonts[2].attr("place"), Some("InactiveWindow"));
        assert_eq!(c.title_font().unwrap(), ("Inter".into(), "10".into(), "bold".into(), "normal".into()));
        assert!(c.set_title_font("Inter", 100.0, "bold", "normal").is_err());
        assert_eq!(format_g(10.5), "10.5");
    }

    #[test]
    fn stale_editor_refuses_to_save() {
        let (dir, mut c) = profile("<labwc_config/>");
        c.set("labwc", "corner_radius", 2).unwrap();
        fs::write(dir.path().join("rc.xml"), "<labwc_config><x/></labwc_config>").unwrap();
        assert!(matches!(c.save_with(false), Err(Error::Changed)));
    }

    #[test]
    fn canonical() {
        assert_eq!(canonical_binding("W-S-a"), canonical_binding("S-W-a"));
        // labwc modifiers are case-sensitive ("s" and "w" are keys) and go anywhere.
        assert_ne!(canonical_binding("W-S-a"), canonical_binding("s-w-A"));
        assert_eq!(canonical_binding("w-W"), canonical_binding("W-w"));
        assert_eq!(canonical_binding("W---"), canonical_binding("W--"));
        assert_eq!(canonical_binding("W-S-W-a"), canonical_binding("W-S-a"));
        if xkb().is_some() {
            // Keys compare as the keysyms labwc resolves.
            assert_eq!(canonical_binding("W--"), canonical_binding("W-minus"));
            assert_eq!(canonical_binding("A-Prior"), canonical_binding("A-Page_Up"));
            assert_eq!(canonical_binding("W-Return"), canonical_binding("W-return"));
            assert_ne!(canonical_binding("W-KP_7"), canonical_binding("W-KP_Home"));
            assert!(validate_key("W-NoSuchKey").is_err());
            assert!(validate_key("W-\u{f6}").is_ok());
        }
        assert!(validate_key(&format!("W-{}", "a".repeat(KEY_MAX))).is_err());
    }

    const KEYBINDS: &str = r#"<labwc_config><keyboard>
    <keybind key="Super_L" onRelease="yes"><action name="Execute" command="intide-ctl start-menu" /></keybind>
    <keybind key="W-e"><action name="Execute" command="intide-ctl file-manager" /></keybind>
    <keybind key="A-Tab"><action name="NextWindow" workspace="all" /></keybind>
    <keybind key="A-grave"><action name="NextWindow" identifier="current" workspace="all" /></keybind>
    <keybind key="W-x"><action name="Execute" command="intide-ctl file-manager" /><action name="Raise" /></keybind>
    <keybind key="W-S-e"><!-- intide:custom-shortcut Editor --><action name="Execute" command="gedit" /></keybind>
    <keybind key="S-W-a"><action name="Execute" command="mine" /></keybind>
</keyboard></labwc_config>"#;

    #[test]
    fn keybind_owners_and_conflicts() {
        let (_d, c) = profile(KEYBINDS);
        let owners = c.keybinds();
        assert_eq!(owners[0], ("Super_L".into(), KeybindOwner::Shortcut("start_menu")));
        assert_eq!(owners[1], ("W-e".into(), KeybindOwner::Shortcut("file_manager")));
        // Switcher filters do not hide a shortcut; other attributes tell actions apart.
        assert_eq!(owners[2].1, KeybindOwner::Shortcut("next_window"));
        assert_eq!(owners[3].1, KeybindOwner::Shortcut("next_app_window"));
        // Several actions are a user binding, not the file manager shortcut.
        assert_eq!(owners[4].1, KeybindOwner::Other("intide-ctl file-manager".into()));
        assert_eq!(owners[5].1, KeybindOwner::Custom(0));
        assert_eq!(owners[6].1, KeybindOwner::Other("mine".into()));
        // Conflicts compare keys as labwc reads them.
        assert_eq!(canonical_binding(&owners[6].0), canonical_binding("W-S-a"));
        assert_eq!(c.conflict("W-S-a", None), Some(("S-W-a".into(), KeybindOwner::Other("mine".into()))));
        assert_eq!(c.conflict("W-e", Some(&KeybindOwner::Shortcut("file_manager"))), None);
        assert_eq!(c.conflict("W-S-e", None).unwrap().1, KeybindOwner::Custom(0));
        assert_eq!(c.custom_shortcuts(), vec![CustomShortcut { name: "Editor".into(), command: "gedit".into(), key: Some("W-S-e".into()) }]);
    }

    #[test]
    fn set_shortcut_replaces_only_its_keybinds() {
        let (dir, mut c) = profile(KEYBINDS);
        c.set_shortcut("file_manager", &["W-f".into()]).unwrap();
        c.set_shortcut("next_window", &["W-Tab".into(), "A-Tab".into()]).unwrap();
        c.set_shortcut("start_menu", &["Super_R".into()]).unwrap();
        c.save_with(false).unwrap();
        let text = fs::read_to_string(dir.path().join("rc.xml")).unwrap();
        assert!(!text.contains("key=\"W-e\""));
        // In place, keeping attributes and filters.
        assert!(text.contains(r#"<keybind key="Super_R" onRelease="yes"><action name="Execute" command="intide-ctl start-menu" /></keybind>
    <keybind key="W-f">"#));
        assert!(text.contains(r#"<keybind key="A-Tab"><action name="NextWindow" workspace="all" /></keybind><keybind key="W-Tab"><action name="NextWindow" workspace="all" /></keybind>"#));
        // User bindings are untouched.
        assert!(text.contains(r#"<keybind key="W-x"><action name="Execute" command="intide-ctl file-manager" /><action name="Raise" /></keybind>"#));
        assert!(text.contains("key=\"S-W-a\""));

        // Disabled, then bound again from scratch with the current filters.
        c.set_shortcut("next_window", &[]).unwrap();
        assert!(!c.keybinds().iter().any(|(_, o)| *o == KeybindOwner::Shortcut("next_window")));
        c.set_shortcut("next_window", &["A-Tab".into()]).unwrap();
        c.set_shortcut("toggle_fullscreen", &["W-S-Return".into()]).unwrap();
        c.set_shortcut("start_menu", &["Super_L".into()]).unwrap();
        let binds = c.root.find_all("keyboard/keybind");
        let tab = binds.iter().find(|b| b.attr("key") == Some("A-Tab")).unwrap();
        assert_eq!(tab.find("action").unwrap().attrs, [("name".to_owned(), "NextWindow".to_owned()), ("workspace".to_owned(), "all".to_owned())]);
        assert!(binds.iter().any(|b| b.attr("key") == Some("W-S-Return") && b.find("action[@name='ToggleFullscreen']").is_some()));
        assert_eq!(c.keybinds()[0], ("Super_L".into(), KeybindOwner::Shortcut("start_menu")));
        // Only a modifier alone fires on release.
        c.set_shortcut("start_menu", &["W-x".into()]).unwrap();
        assert_eq!(c.root.find("keyboard/keybind[@key='W-x']").unwrap().attr("onRelease"), None);
        // A cleared Alt+Tab stays cleared when filters change.
        c.set_shortcut("next_window", &[]).unwrap();
        c.set("labwc", "switcher_output", "focused").unwrap();
        assert!(c.root.find("keyboard/keybind[@key='A-Tab']").is_none());
    }

    #[test]
    fn set_shortcut_validates() {
        let (_d, mut c) = profile("<labwc_config/>");
        for bad in ["", "w-e", "W-e f", "W-<e>", "X-e", "W-e\"", "W-S", "A", "W-\u{1}", "e-W"] {
            assert!(matches!(c.set_shortcut("search", &[bad.into()]), Err(Error::Invalid(_))), "{bad}");
        }
        assert!(matches!(c.set_shortcut("bogus", &[]), Err(Error::Invalid(_))));
        for good in ["Print", "XF86AudioMute", "W-C-A-S-KP_7", "Mod4-1", "W--", "W-", "W-ö"] {
            validate_key(good).unwrap();
        }
        c.set_shortcut("task_view", &["W-Tab".into()]).unwrap();
        c.overview_available = Some(false);
        assert!(!c.supports_shortcut("task_view"));
        assert!(matches!(c.set_shortcut("task_view", &[]), Err(Error::Unsupported(_))));
    }

    #[test]
    fn custom_shortcuts_round_trip() {
        let (dir, mut c) = profile(KEYBINDS);
        let editor = CustomShortcut { name: "Editor".into(), command: "gedit --new".into(), key: None };
        let notes = CustomShortcut { name: "Notes".into(), command: "intide-ctl search".into(), key: Some("W-C-n".into()) };
        c.set_custom_shortcuts(&[editor.clone(), notes.clone()]).unwrap();
        c.save_with(false).unwrap();
        assert_eq!(c.custom_shortcuts(), vec![editor, notes.clone()]);
        let text = fs::read_to_string(dir.path().join("rc.xml")).unwrap();
        // The first keeps its place; disabled means no key.
        assert!(text.contains(r#"<keybind><!-- intide:custom-shortcut Editor --><action name="Execute" command="gedit --new" /></keybind>
    <keybind key="S-W-a">"#));
        // A command shared with a built-in shortcut stays custom.
        assert_eq!(c.keybinds().last().unwrap().1, KeybindOwner::Custom(1));
        let super_alone = CustomShortcut { key: Some("Super_L".into()), ..notes.clone() };
        c.set_custom_shortcuts(&[super_alone]).unwrap();
        assert_eq!(c.root.find("keyboard/keybind[@key='Super_L']").unwrap().attr("onRelease"), Some("yes"));
        c.set_custom_shortcuts(&[CustomShortcut { key: None, ..notes.clone() }]).unwrap();
        c.set_custom_shortcuts(&[notes.clone()]).unwrap();
        assert_eq!(c.root.find("keyboard/keybind[@key='W-C-n']").unwrap().attr("onRelease"), None);
        c.set_custom_shortcuts(&[notes.clone()]).unwrap();
        assert_eq!(c.custom_shortcuts(), vec![notes.clone()]);
        assert_eq!(c.root.find_all("keyboard/keybind").len(), 7);
        for bad in [
            CustomShortcut { name: "a--b".into(), ..notes.clone() },
            CustomShortcut { name: " ".into(), ..notes.clone() },
            CustomShortcut { command: "a\nb".into(), ..notes.clone() },
            CustomShortcut { name: "a\u{1b}b".into(), ..notes.clone() },
            CustomShortcut { key: Some("W-S".into()), ..notes.clone() },
        ] {
            assert!(matches!(c.set_custom_shortcuts(&[bad]), Err(Error::Invalid(_))));
        }
        c.set_custom_shortcuts(&[]).unwrap();
        assert!(c.custom_shortcuts().is_empty());
        assert_eq!(c.root.find_all("keyboard/keybind").len(), 6);
    }

    #[test]
    fn shipped_bindings_are_shortcuts() {
        let rc = fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../data/labwc/rc.xml")).unwrap();
        let (_d, mut c) = profile(&rc);
        c.initialize_overview();
        let owners = c.keybinds();
        for (id, _, _, defaults) in SHORTCUTS {
            let keys: Vec<&str> = owners.iter().filter(|(_, o)| *o == KeybindOwner::Shortcut(id)).map(|(k, _)| k.as_str()).collect();
            assert_eq!(keys, *defaults, "{id}");
        }
    }

    #[test]
    fn unsupported_shortcut_keys_are_other_bindings() {
        let (_d, mut c) = profile(r#"<labwc_config><keyboard><keybind key="W-Tab"><action name="ToggleOverview" /></keybind></keyboard></labwc_config>"#);
        assert_eq!(c.keybinds()[0].1, KeybindOwner::Shortcut("task_view"));
        c.overview_available = Some(false);
        assert_eq!(c.keybinds()[0].1, KeybindOwner::Other("ToggleOverview".into()));
        assert_eq!(c.conflict("W-Tab", None).unwrap().1, KeybindOwner::Other("ToggleOverview".into()));
    }

    #[test]
    fn set_shortcut_keeps_binds_and_dedupes() {
        let (_d, mut c) = profile(r#"<labwc_config><keyboard>
<keybind key="W-w" allowWhenLocked="yes"><action name="ToggleOverview" /></keybind>
</keyboard><keyboard>
<keybind key="W-Tab" overrideInhibition="yes"><action name="ToggleOverview" /></keybind>
</keyboard></labwc_config>"#);
        c.set_shortcut("task_view", &["W-o".into(), "W-Tab".into(), "Mod4-Tab".into(), "W-o".into()]).unwrap();
        let binds = c.root.find_all("keyboard/keybind");
        let keys: Vec<_> = binds.iter().map(|b| b.attr("key").unwrap()).collect();
        assert_eq!(keys, ["W-o", "W-Tab"]);
        // The kept bind keeps its own attributes in the second keyboard; new keys copy the first.
        assert_eq!(binds[1].attr("overrideInhibition"), Some("yes"));
        assert_eq!(binds[0].attr("allowWhenLocked"), Some("yes"));
        assert_eq!(c.shortcut_keys("task_view"), (vec!["W-o".into(), "W-Tab".into()], false));
        c.set_shortcut("task_view", &["W-Tab".into(), "W-w".into()]).unwrap();
        assert!(c.shortcut_keys("task_view").1);
    }

    #[test]
    fn labwc_default_keybinds() {
        let (_d, mut c) = profile(r#"<labwc_config><keyboard><default /><keybind key="W-a"><action name="Execute" command="intide-ctl quick-settings" /></keybind></keyboard></labwc_config>"#);
        let owners = c.keybinds();
        // labwc's own keybinds count, unless a later keybind has the key.
        assert!(owners.contains(&("A-F4".into(), KeybindOwner::Shortcut("close"))));
        assert!(owners.contains(&("W-Left".into(), KeybindOwner::Shortcut("snap_left"))));
        assert!(owners.contains(&("W-Return".into(), KeybindOwner::LabwcDefault("lab-sensible-terminal".into()))));
        assert_eq!(owners.iter().filter(|(k, _)| k == "W-a").collect::<Vec<_>>(), [&("W-a".into(), KeybindOwner::Shortcut("quick_settings"))]);
        assert_eq!(c.conflict("A-Space", None).unwrap().1, KeybindOwner::LabwcDefault("ShowMenu".into()));
        assert_eq!(c.shortcut_keys("snap_left"), (vec!["W-Left".into()], true));
        // Disabling unbinds labwc's keybind after <default/>.
        c.set_shortcut("close", &[]).unwrap();
        assert_eq!(c.shortcut_keys("close").0, Vec::<String>::new());
        assert!(c.conflict("A-F4", None).is_none());
        let keyboard = c.root.find("keyboard").unwrap();
        assert!(matches!(keyboard.children.last(), Some(Node::Element(b)) if b.attr("key") == Some("A-F4") && b.children.is_empty()));
        // Binding it again drops that, after <default/> so it wins.
        c.set_shortcut("close", &["A-F4".into()]).unwrap();
        let keyboard = c.root.find("keyboard").unwrap();
        let names: Vec<_> = keyboard.elements().map(|e| (e.name.as_str(), e.attr("key"))).collect();
        assert_eq!(names, [("default", None), ("keybind", Some("W-a")), ("keybind", Some("A-F4"))]);
        assert_eq!(c.shortcut_keys("close"), (vec!["A-F4".into()], true));
        // One of labwc's own keybinds is unbound for another shortcut's key.
        assert!(c.unbind_labwc_default("A-F4").is_err());
        c.unbind_labwc_default("W-Return").unwrap();
        assert!(c.conflict("W-Return", None).is_none());
        c.set_custom_shortcuts(&[CustomShortcut { name: "T".into(), command: "foot".into(), key: Some("W-Return".into()) }]).unwrap();
        assert_eq!(c.conflict("W-Return", None).unwrap().1, KeybindOwner::Custom(0));
    }

    #[test]
    fn labwc_keybind_order() {
        // A keybind before <default/> loses to labwc's; the last of two wins;
        // every <default/> loads labwc's keybinds again.
        let (_d, mut c) = profile(r#"<labwc_config><keyboard>
<keybind key="W-a"><action name="Execute" command="intide-ctl quick-settings" /></keybind>
<keybind key="A-Space" />
<default />
<keybind key="W-q"><action name="Execute" command="one" /></keybind>
<keybind key="W-q"><action name="Execute" command="two" /></keybind>
</keyboard></labwc_config>"#);
        assert_eq!(c.conflict("W-a", None).unwrap().1, KeybindOwner::Shortcut("toggle_maximize"));
        assert!(c.shortcut_keys("quick_settings").0.is_empty());
        assert_eq!(c.conflict("A-Space", None).unwrap().1, KeybindOwner::LabwcDefault("ShowMenu".into()));
        assert_eq!(c.conflict("W-q", None).unwrap().1, KeybindOwner::Other("two".into()));
        // The shortcut's dead keybind moves behind <default/> to win.
        c.set_shortcut("quick_settings", &["W-a".into()]).unwrap();
        assert_eq!(c.conflict("W-a", None).unwrap().1, KeybindOwner::Shortcut("quick_settings"));
        assert!(c.shortcut_keys("toggle_maximize").0.is_empty());
        let keys: Vec<_> = c.root.find("keyboard").unwrap().elements().map(|e| e.attr("key").unwrap_or(&e.name).to_owned()).collect();
        assert_eq!(keys, ["A-Space", "default", "W-a", "W-q", "W-q"]);

        let (_d, c) = profile(r#"<labwc_config><keyboard><default /><keybind key="A-F4" /></keyboard><keyboard><default /></keyboard></labwc_config>"#);
        assert_eq!(c.conflict("A-F4", None).unwrap().1, KeybindOwner::Shortcut("close"));
    }

    #[test]
    fn no_keybinds_load_labwc_defaults() {
        let (_d, mut c) = profile("<labwc_config/>");
        assert_eq!(c.conflict("W-Return", None).unwrap().1, KeybindOwner::LabwcDefault("lab-sensible-terminal".into()));
        c.set_shortcut("search", &["W-s".into()]).unwrap();
        // Spelled out: binding a key no longer drops labwc's.
        assert!(c.root.find("keyboard/default").is_some());
        assert!(c.conflict("W-Return", None).is_some());

        // Removing the last keybind keeps labwc from loading its own.
        let (_d, mut c) = profile(r#"<labwc_config><keyboard><keybind key="W-s"><action name="Execute" command="intide-ctl search" /></keybind></keyboard></labwc_config>"#);
        c.set_shortcut("search", &[]).unwrap();
        assert!(c.keybinds().is_empty());
        assert!(c.root.find("keyboard/keybind[@key='W-s']").is_some_and(|b| b.children.is_empty()));
    }

    #[test]
    fn labwc_default_keybinds_match_labwc() {
        let header = fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../labwc/include/config/default-bindings.h")).unwrap();
        let body = &header[header.find("key_combos[]").unwrap()..];
        let body = &body[..body.find(".binding = NULL").unwrap()];
        let quoted = |line: &str| line.split('"').nth(1).map(str::to_owned);
        let mut parsed: Vec<(String, String, Vec<(String, String)>)> = Vec::new();
        let mut name = None;
        for line in body.lines().map(str::trim) {
            if line.starts_with(".binding") {
                parsed.push((quoted(line).unwrap(), String::new(), Vec::new()));
            } else if line.starts_with(".action") {
                parsed.last_mut().unwrap().1 = quoted(line).unwrap();
            } else if line.starts_with(".name") {
                name = quoted(line);
            } else if line.starts_with(".value") {
                parsed.last_mut().unwrap().2.push((name.take().unwrap(), quoted(line).unwrap()));
            }
        }
        let ours: Vec<(String, String, Vec<(String, String)>)> = LABWC_DEFAULT_KEYBINDS.iter()
            .map(|(k, a, attrs)| (k.to_string(), a.to_string(), attrs.iter().map(|(n, v)| (n.to_string(), v.to_string())).collect()))
            .collect();
        assert_eq!(ours, parsed);
    }
}
