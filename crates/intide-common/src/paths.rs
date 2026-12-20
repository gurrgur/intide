//! Data and configuration locations.
//!
//! Installed builds set `INTIDE_DATA_DIR`; a source checkout uses the repo's
//! `data/` directory (found relative to this crate at build time).

use std::env;
use std::path::PathBuf;

/// `$HOME`, falling back to `/` when unset.
pub fn home() -> PathBuf {
    env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/"))
}

/// `$XDG_CONFIG_HOME` or `~/.config`.
pub fn xdg_config_home() -> PathBuf {
    env::var_os("XDG_CONFIG_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| home().join(".config"))
}

/// `$XDG_DATA_HOME` or `~/.local/share`.
pub fn xdg_data_home() -> PathBuf {
    env::var_os("XDG_DATA_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| home().join(".local/share"))
}

/// `$XDG_CACHE_HOME` or `~/.cache`.
pub fn xdg_cache_home() -> PathBuf {
    env::var_os("XDG_CACHE_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| home().join(".cache"))
}

/// `~/.config/intide`.
pub fn config_dir() -> PathBuf {
    xdg_config_home().join("intide")
}

/// CSS, icons and default configuration.
pub fn data_dir() -> PathBuf {
    if let Some(dir) = env::var_os("INTIDE_DATA_DIR").filter(|v| !v.is_empty()) {
        return PathBuf::from(dir);
    }
    if let Some(dir) = option_env!("INTIDE_INSTALLED_DATA_DIR") {
        return PathBuf::from(dir);
    }
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../data")
}

pub fn data_path(relative: &str) -> PathBuf {
    data_dir().join(relative)
}

/// Directory of helper executables (`/usr/lib/intide` when installed).
pub fn libexec_dir() -> PathBuf {
    if let Some(dir) = env::var_os("INTIDE_LIBEXEC_DIR").filter(|v| !v.is_empty()) {
        return PathBuf::from(dir);
    }
    PathBuf::from(option_env!("INTIDE_INSTALLED_LIBEXEC_DIR").unwrap_or("/usr/lib/intide"))
}

/// A helper by name: an explicit environment override, then PATH, then libexec.
pub fn helper(name: &str, override_var: &str) -> PathBuf {
    if let Some(path) = env::var_os(override_var).filter(|v| !v.is_empty()) {
        return PathBuf::from(path);
    }
    let installed = libexec_dir().join(name);
    if installed.is_file() {
        return installed;
    }
    if let Some(found) = which(name) {
        return found;
    }
    installed
}

/// First executable named `name` on PATH.
pub fn which(name: &str) -> Option<PathBuf> {
    use std::os::unix::fs::PermissionsExt;
    let path = env::var_os("PATH")?;
    env::split_paths(&path).map(|dir| dir.join(name)).find(|candidate| {
        candidate
            .metadata()
            .map(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
            .unwrap_or(false)
    })
}
