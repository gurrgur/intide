//! Accessibility.

use crate::widgets::{self as w, Binding, ScaleOptions};
use wfde_common::labwc_config;

const IFACE: &str = "org.gnome.desktop.interface";

/// Pointer size: GSettings for apps, the labwc profile for the compositor cursor.
fn cursor_size() -> Binding<String> {
    let gs = w::gs_int(IFACE, "cursor-size");
    let current = gs.get();
    Binding::new(move || current.map(|v| (v as i64).to_string()), |v: String| {
        let size: i32 = v.parse().map_err(|_| "Invalid size".to_owned())?;
        w::gs_int(IFACE, "cursor-size").set(size as f64)?;
        let theme = w::gs_string(IFACE, "cursor-theme").get().filter(|t| !t.is_empty()).unwrap_or_else(|| "default".into());
        labwc_config::set_options(&[("input/cursor_size", size.to_string()), ("input/cursor_theme", theme)]).map_err(|e| e.to_string())
    })
}

pub fn accessibility() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, Some("Vision"), None);
    w::scale_row(&g, "Text size", w::gs_double(IFACE, "text-scaling-factor"), 1.0, 2.0, 0.05, ScaleOptions {
        digits: 2,
        format: Some(Box::new(|v| format!("{}%", (v * 100.0).round()))),
        marks: &[(1.0, None), (1.25, None), (1.5, None)],
        ..Default::default()
    });
    w::combo_row(&g, "Mouse pointer size", cursor_size(), &[("24", "Default"), ("32", "Large"), ("48", "Larger"), ("64", "Largest")], None, None);
    w::switch_row(&g, "Animation effects", w::gs_bool(IFACE, "enable-animations"), Some("Animations in apps that respect this setting"), None);
    w::switch_row(&g, "High contrast", w::gs_bool("org.gnome.desktop.a11y.interface", "high-contrast"), None, None);
    let g2 = w::group(&p, Some("Interaction"), None);
    w::switch_row(&g2, "Sticky keys", w::gs_bool("org.gnome.desktop.a11y.keyboard", "stickykeys-enable"), Some("Only apps that implement it themselves"), None);
    w::switch_row(&g2, "Show the location of the pointer when Ctrl is pressed", w::gs_bool(IFACE, "locate-pointer"), None, None);
    p
}
