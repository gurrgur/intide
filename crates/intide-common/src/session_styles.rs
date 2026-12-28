//! Intide's app styling, applied only inside a Intide session.
//!
//! intide-session writes the session's stylesheets into `$XDG_RUNTIME_DIR/intide/`
//! when it starts (`enable`) and removes them when it ends (`disable`). Each
//! one only imports a stylesheet installed with Intide:
//!
//! ```text
//! gtk-4.0.css   gtk4-session.css    GTK 4 corners and caption buttons
//!               chromium.css        Chromium's frame and caption buttons (GTK 4)
//! gtk-3.0.css   gtk3-session.css    GTK 3 corners and caption buttons
//!               chromium.css        the same, for Chromium on GTK 3
//! mozilla.css   mozilla-chrome.css  Firefox/Thunderbird caption buttons
//! ```
//!
//! Apps find them through one marked `@import` in files they always read: the
//! GTK user stylesheets (added by `enable`, removed by `disable`) and
//! `chrome/userChrome.css` of every Firefox and Thunderbird profile (kept: Gecko
//! skips a missing import silently). Imports go first and carry a marker
//! comment; everything else in the files is kept. Symlinked files belong to
//! another tool and are left alone.
//!
//! Theming tools (e.g. Rewaita, at login and on every light/dark change)
//! overwrite the GTK user stylesheets, so the shell puts the import back
//! ([`Watch`]).

use std::cell::Cell;
use std::fs;
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::Duration;

use gio::prelude::*;

use crate::paths;

pub const MARKER: &str = "/* intide session styling */";
/// Imports written by earlier versions.
const OLD_MARKERS: &[&str] = &[
    "/* intide: Windows 11 caption buttons for Chromium */",
    "/* intide session styling, removed when the session ends */",
];
const PREFS_MARKER: &str = "// intide: userChrome.css, rounded bottom corners";
const PREFS: &[(&str, &str)] = &[
    ("toolkit.legacyUserProfileCustomizations.stylesheets", "true"),
    ("widget.gtk.rounded-bottom-corners.enabled", "true"),
];

/// Session file name → installed stylesheets it imports, in cascade order.
const SESSION_FILES: &[(&str, &[&str])] = &[
    ("gtk-4.0.css", &["gtk4-session.css", "chromium.css"]),
    ("gtk-3.0.css", &["gtk3-session.css", "chromium.css"]),
    ("mozilla.css", &["mozilla-chrome.css"]),
];
/// GTK user stylesheet directory → session file it imports.
const GTK_USER_CSS: &[(&str, &str)] = &[("gtk-4.0", "gtk-4.0.css"), ("gtk-3.0", "gtk-3.0.css")];
const MOZILLA_HOME_DIRS: &[&str] = &[".mozilla/firefox", ".thunderbird"];
const MOZILLA_CONFIG_DIRS: &[&str] = &["mozilla/firefox", "thunderbird"];

fn uri(path: &Path) -> String {
    let resolved = fs::canonicalize(path).unwrap_or_else(|_| path.to_owned());
    glib::filename_to_uri(&resolved, None).map(|u| u.to_string()).unwrap_or_else(|_| format!("file://{}", resolved.display()))
}

fn import(path: &Path) -> String {
    format!("@import url({});", serde_json::to_string(&uri(path)).unwrap())
}

pub fn import_line(path: &Path) -> String {
    format!("{} {MARKER}", import(path))
}

fn is_ours(line: &str) -> bool {
    line.contains(MARKER) || OLD_MARKERS.iter().any(|m| line.contains(m))
}

/// The file's new text, or `None` if it already imports `path` first.
pub fn with_import(text: &str, path: &Path) -> Option<String> {
    let line = import_line(path);
    let lines: Vec<&str> = text.lines().collect();
    let kept: Vec<&str> = lines.iter().copied().filter(|l| !is_ours(l)).collect();
    if lines.first() == Some(&line.as_str()) && kept.len() == lines.len() - 1 {
        return None;
    }
    let mut out = vec![line.as_str()];
    out.extend(kept);
    Some(out.join("\n") + "\n")
}

/// The file's text without Intide's import, or `None` if it has none.
pub fn without_import(text: &str) -> Option<String> {
    let lines: Vec<&str> = text.lines().collect();
    let kept: Vec<&str> = lines.iter().copied().filter(|l| !is_ours(l)).collect();
    if kept.len() == lines.len() {
        return None;
    }
    Some(if kept.is_empty() { String::new() } else { kept.join("\n") + "\n" })
}

/// user.js with Intide's prefs, or `None` if it already has them.
pub fn with_prefs(text: &str) -> Option<String> {
    let lines: Vec<&str> = text.lines().collect();
    let kept: Vec<&str> = lines.iter().copied().filter(|l| !l.contains(PREFS_MARKER)).collect();
    let ours: Vec<String> =
        PREFS.iter().map(|(n, v)| format!("user_pref(\"{n}\", {v}); {PREFS_MARKER}")).collect();
    if lines[kept.len()..].iter().copied().eq(ours.iter().map(String::as_str)) && kept[..] == lines[..kept.len()] {
        return None;
    }
    let mut out: Vec<String> = kept.iter().map(|s| s.to_string()).collect();
    out.extend(ours);
    Some(out.join("\n") + "\n")
}

fn config_home() -> PathBuf {
    match std::env::var("XDG_CONFIG_HOME") {
        Ok(c) if c.starts_with('/') => PathBuf::from(c),
        _ => paths::home().join(".config"),
    }
}

pub fn session_dir() -> io::Result<PathBuf> {
    match std::env::var("XDG_RUNTIME_DIR") {
        Ok(r) if r.starts_with('/') => Ok(PathBuf::from(r).join("intide")),
        _ => Err(io::Error::other("XDG_RUNTIME_DIR is not set")),
    }
}

/// Minimal INI reader for profiles.ini: `(section, key, value)` triples.
fn ini_entries(text: &str) -> Vec<(String, String, String)> {
    let mut section = String::new();
    let mut out = Vec::new();
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with(['#', ';']) {
            continue;
        }
        if let Some(name) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
            section = name.trim().to_owned();
        } else if let Some((k, v)) = line.split_once('=').or_else(|| line.split_once(':')) {
            out.push((section.clone(), k.trim().to_lowercase(), v.trim().to_owned()));
        }
    }
    out
}

/// Profile directories listed in Firefox's and Thunderbird's profiles.ini.
pub fn mozilla_profiles(home: &Path, config_home: &Path) -> Vec<PathBuf> {
    let roots = MOZILLA_HOME_DIRS.iter().map(|d| home.join(d)).chain(MOZILLA_CONFIG_DIRS.iter().map(|d| config_home.join(d)));
    let mut profiles: Vec<PathBuf> = Vec::new();
    for root in roots {
        let Ok(text) = fs::read_to_string(root.join("profiles.ini")) else { continue };
        let entries = ini_entries(&text);
        let mut sections: Vec<&str> = Vec::new();
        for (s, _, _) in &entries {
            if !sections.contains(&s.as_str()) {
                sections.push(s);
            }
        }
        for section in sections {
            let get = |key: &str| entries.iter().rev().find(|(s, k, _)| s == section && k == key).map(|(_, _, v)| v.as_str());
            let Some(path) = get("path").filter(|p| !p.is_empty()) else { continue };
            if !section.starts_with("Profile") {
                continue;
            }
            let relative = get("isrelative").unwrap_or("1") == "1";
            let profile = if relative { root.join(path) } else { PathBuf::from(path) };
            if profile.is_dir() && !profiles.contains(&profile) {
                profiles.push(profile);
            }
        }
    }
    profiles
}

fn read(path: &Path) -> io::Result<(Option<String>, u32)> {
    if fs::symlink_metadata(path).is_ok_and(|m| m.file_type().is_symlink()) {
        return Err(io::Error::other(format!("{} is a symlink, not changing it", path.display())));
    }
    match fs::read(path) {
        Ok(bytes) => {
            let text = String::from_utf8(bytes)
                .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, format!("{}: {e}", path.display())))?;
            let mode = fs::metadata(path)?.permissions().mode() & 0o7777;
            Ok((Some(text), mode))
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok((None, 0o644)),
        Err(e) => Err(e),
    }
}

fn write(path: &Path, text: &str, mode: u32) -> io::Result<()> {
    let parent = path.parent().unwrap_or(Path::new("."));
    fs::create_dir_all(parent)?;
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let tmp = tempfile::Builder::new().prefix(&format!(".{name}.")).tempfile_in(parent)?;
    fs::write(tmp.path(), text)?;
    fs::set_permissions(tmp.path(), fs::Permissions::from_mode(mode))?;
    tmp.persist(path).map_err(|e| e.error)?;
    Ok(())
}

/// Apply `change(text) -> new text | None | "" (delete)` to a file.
fn update(path: &Path, change: impl FnOnce(Option<&str>) -> Option<String>) -> io::Result<()> {
    let (text, mode) = read(path)?;
    match change(text.as_deref()) {
        Some(new) if new.is_empty() => fs::remove_file(path),
        Some(new) => write(path, &new, mode),
        None => Ok(()),
    }
}

/// Apply Intide's styling to apps started in this session. Returns errors.
pub fn enable(datadir: &Path, session: Option<&Path>, config_home_dir: Option<&Path>, home: Option<&Path>) -> Vec<String> {
    let mut errors = Vec::new();
    let session = match session.map(Path::to_owned).map(Ok).unwrap_or_else(session_dir) {
        Ok(s) => s,
        Err(e) => return vec![e.to_string()],
    };
    let config_home = config_home_dir.map(Path::to_owned).unwrap_or_else(config_home);
    let home = home.map(Path::to_owned).unwrap_or_else(paths::home);
    for (name, sheets) in SESSION_FILES {
        let text: String = sheets.iter().map(|s| import(&datadir.join(s)) + "\n").collect();
        if let Err(e) = write(&session.join(name), &text, 0o644) {
            errors.push(e.to_string());
        }
    }
    errors.extend(import_gtk(&session, &config_home));
    for profile in mozilla_profiles(&home, &config_home) {
        if let Err(e) = update(&profile.join("user.js"), |t| with_prefs(t.unwrap_or_default())) {
            errors.push(e.to_string());
        }
        let imported = session.join("mozilla.css");
        if let Err(e) = update(&profile.join("chrome/userChrome.css"), |t| with_import(t.unwrap_or_default(), &imported)) {
            errors.push(e.to_string());
        }
    }
    errors
}

/// Import the session's stylesheets from the GTK user stylesheets. Does
/// nothing while no session has them enabled. Returns errors.
fn import_gtk(session: &Path, config_home: &Path) -> Vec<String> {
    let mut errors = Vec::new();
    for (dir, name) in GTK_USER_CSS {
        let imported = session.join(name);
        if !imported.exists() {
            continue;
        }
        if let Err(e) = update(&config_home.join(dir).join("gtk.css"), |t| with_import(t.unwrap_or_default(), &imported)) {
            errors.push(e.to_string());
        }
    }
    errors
}

/// Puts the import back when another tool overwrites a GTK user stylesheet.
/// Runs in the shell.
pub struct Watch {
    _monitors: Vec<gio::FileMonitor>,
}

impl Watch {
    pub fn new() -> Watch {
        let Ok(session) = session_dir() else { return Watch { _monitors: Vec::new() } };
        Watch::at(session, config_home())
    }

    fn at(session: PathBuf, config_home: PathBuf) -> Watch {
        let restore = {
            let config_home = config_home.clone();
            move || {
                for e in import_gtk(&session, &config_home) {
                    eprintln!("intide: session styling: {e}");
                }
            }
        };
        let pending = Rc::new(Cell::new(false));
        let queue: Rc<dyn Fn()> = {
            let restore = restore.clone();
            Rc::new(move || {
                // Let the other tool finish writing.
                if pending.replace(true) {
                    return;
                }
                let (restore, pending) = (restore.clone(), pending.clone());
                glib::timeout_add_local_once(Duration::from_millis(150), move || {
                    pending.set(false);
                    restore();
                });
            })
        };
        let monitors = GTK_USER_CSS
            .iter()
            .filter_map(|(dir, _)| {
                let monitor = gio::File::for_path(config_home.join(dir).join("gtk.css"))
                    .monitor_file(gio::FileMonitorFlags::NONE, gio::Cancellable::NONE)
                    .ok()?;
                let q = queue.clone();
                monitor.connect_changed(move |_, _, _, _| q());
                Some(monitor)
            })
            .collect();
        // It may have been overwritten between login and now.
        restore();
        Watch { _monitors: monitors }
    }
}

impl Default for Watch {
    fn default() -> Self {
        Self::new()
    }
}

/// Undo [`enable`] for other sessions. Returns errors. Mozilla profiles keep
/// their import, which finds nothing outside Intide. A gtk.css that held only
/// Intide's import is removed.
pub fn disable(session: Option<&Path>, config_home_dir: Option<&Path>) -> Vec<String> {
    let mut errors = Vec::new();
    let config_home = config_home_dir.map(Path::to_owned).unwrap_or_else(config_home);
    match session.map(Path::to_owned).map(Ok).unwrap_or_else(session_dir) {
        Ok(session) => {
            for (name, _) in SESSION_FILES {
                if let Err(e) = fs::remove_file(session.join(name)) {
                    if e.kind() != io::ErrorKind::NotFound {
                        errors.push(e.to_string());
                    }
                }
            }
        }
        Err(e) => errors.push(e.to_string()),
    }
    for (dir, _) in GTK_USER_CSS {
        if let Err(e) = update(&config_home.join(dir).join("gtk.css"), |t| t.and_then(without_import)) {
            errors.push(e.to_string());
        }
    }
    errors
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn enable_disable() {
        let root = tempfile::tempdir().unwrap();
        let (data, session, config, home) =
            (root.path().join("data"), root.path().join("rt/intide"), root.path().join("cfg"), root.path().join("home"));
        fs::create_dir_all(&data).unwrap();
        fs::create_dir_all(config.join("gtk-4.0")).unwrap();
        fs::write(config.join("gtk-4.0/gtk.css"), "window { color: red; }\n").unwrap();
        let profile = home.join(".mozilla/firefox/abc.default");
        fs::create_dir_all(&profile).unwrap();
        fs::write(home.join(".mozilla/firefox/profiles.ini"), "[Profile0]\nName=default\nIsRelative=1\nPath=abc.default\n").unwrap();
        assert!(enable(&data, Some(&session), Some(&config), Some(&home)).is_empty());
        let css = fs::read_to_string(config.join("gtk-4.0/gtk.css")).unwrap();
        assert!(css.starts_with("@import url(\"file://"));
        assert!(css.ends_with("window { color: red; }\n"));
        assert!(fs::read_to_string(config.join("gtk-3.0/gtk.css")).unwrap().contains(MARKER));
        assert!(fs::read_to_string(profile.join("user.js")).unwrap().contains("rounded-bottom-corners"));
        assert!(fs::read_to_string(profile.join("chrome/userChrome.css")).unwrap().contains("mozilla.css"));
        assert!(session.join("gtk-4.0.css").exists());
        // Idempotent.
        assert!(enable(&data, Some(&session), Some(&config), Some(&home)).is_empty());
        assert_eq!(fs::read_to_string(config.join("gtk-4.0/gtk.css")).unwrap(), css);
        assert!(disable(Some(&session), Some(&config)).is_empty());
        assert_eq!(fs::read_to_string(config.join("gtk-4.0/gtk.css")).unwrap(), "window { color: red; }\n");
        assert!(!config.join("gtk-3.0/gtk.css").exists());
        assert!(!session.join("gtk-4.0.css").exists());
    }

    #[test]
    fn watch_restores_overwritten_import() {
        let root = tempfile::tempdir().unwrap();
        let (data, session, config, home) =
            (root.path().join("data"), root.path().join("rt/intide"), root.path().join("cfg"), root.path().join("home"));
        let css = config.join("gtk-3.0/gtk.css");
        let imported = || fs::read_to_string(&css).is_ok_and(|t| t.contains(MARKER));
        // The global context, as in the shell: GLib timeouts always run there.
        let context = glib::MainContext::default();
        context
            .with_thread_default(|| {
                let wait = |done: &dyn Fn() -> bool| {
                    let end = std::time::Instant::now() + Duration::from_secs(5);
                    while !done() && std::time::Instant::now() < end {
                        context.iteration(false);
                        std::thread::sleep(Duration::from_millis(5));
                    }
                };
                assert!(enable(&data, Some(&session), Some(&config), Some(&home)).is_empty());
                // Overwritten before the shell starts.
                fs::write(&css, "@import url(\"other.css\");\n").unwrap();
                let _watch = Watch::at(session.clone(), config.clone());
                assert!(imported());
                // Overwritten while it runs; the other tool's text stays.
                fs::write(&css, "@import url(\"other.css\");\n").unwrap();
                wait(&imported);
                assert!(imported());
                assert!(fs::read_to_string(&css).unwrap().ends_with("@import url(\"other.css\");\n"));
                // Not after the session ended.
                assert!(disable(Some(&session), Some(&config)).is_empty());
                let end = std::time::Instant::now() + Duration::from_millis(500);
                wait(&|| std::time::Instant::now() >= end);
                assert!(!imported());
            })
            .unwrap();
    }
}
