//! Shared code for the Intide shell, Settings, lock screen and session tools.

pub mod apps;
pub mod config;
pub mod display;
pub mod fsutil;
pub mod ipc;
pub mod labwc_config;
pub mod overview;
pub mod paths;
pub mod qt_theme;
pub mod session_env;
pub mod settings_pages;
pub mod session_styles;
pub mod signal;
pub mod theme;
pub mod view_rules;
pub mod wallpaper;
pub mod xml;

pub const VERSION: &str = env!("CARGO_PKG_VERSION");
