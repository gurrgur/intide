//! Installed applications: listing, matching windows to apps, launching.

use std::cell::RefCell;
use std::collections::HashMap;
use std::path::Path;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gio::prelude::*;
use gio_unix::prelude::*;

use crate::config::Config;
use crate::signal::Signal;

fn norm(s: &str) -> String {
    s.to_lowercase().chars().filter(|c| c.is_ascii_lowercase() || c.is_ascii_digit()).collect()
}

/// Cache of desktop entries, refreshed when the installed set changes.
pub struct Apps {
    all: RefCell<Vec<gio_unix::DesktopAppInfo>>,
    visible: RefCell<Vec<gio_unix::DesktopAppInfo>>,
    by_id: RefCell<HashMap<String, gio_unix::DesktopAppInfo>>,
    index: RefCell<HashMap<String, gio_unix::DesktopAppInfo>>,
    match_cache: RefCell<HashMap<String, Option<gio_unix::DesktopAppInfo>>>,
    refresh: RefCell<Option<glib::SourceId>>,
    _monitor: gio::AppInfoMonitor,
    pub changed: Signal,
}

thread_local! {
    static INSTANCE: RefCell<Option<Rc<Apps>>> = const { RefCell::new(None) };
    static CONTEXT: RefCell<Option<Box<dyn Fn() -> Option<gio::AppLaunchContext>>>> = const { RefCell::new(None) };
}

/// How to make a launch context (GTK sets this to the display's context).
pub fn set_launch_context_factory(f: Box<dyn Fn() -> Option<gio::AppLaunchContext>>) {
    CONTEXT.with(|c| *c.borrow_mut() = Some(f));
}

fn context() -> Option<gio::AppLaunchContext> {
    let ctx = CONTEXT.with(|c| c.borrow().as_ref().and_then(|f| f()))?;
    // Never hand the shell's gtk4-layer-shell preload to apps.
    if std::env::var("LD_PRELOAD").unwrap_or_default().contains("libgtk4-layer-shell") {
        ctx.unsetenv("LD_PRELOAD");
    }
    Some(ctx)
}

impl Apps {
    pub fn get() -> Rc<Apps> {
        if let Some(a) = INSTANCE.with(|c| c.borrow().clone()) {
            return a;
        }
        let monitor = gio::AppInfoMonitor::get();
        let apps = Rc::new(Apps {
            all: RefCell::new(Vec::new()),
            visible: RefCell::new(Vec::new()),
            by_id: RefCell::new(HashMap::new()),
            index: RefCell::new(HashMap::new()),
            match_cache: RefCell::new(HashMap::new()),
            refresh: RefCell::new(None),
            _monitor: monitor.clone(),
            changed: Signal::new(),
        });
        apps.load();
        let weak: Weak<Apps> = Rc::downgrade(&apps);
        monitor.connect_changed(move |_| {
            let Some(apps) = weak.upgrade() else { return };
            if let Some(id) = apps.refresh.borrow_mut().take() {
                id.remove();
            }
            let weak = Rc::downgrade(&apps);
            let id = glib::timeout_add_local_once(Duration::from_millis(500), move || {
                if let Some(apps) = weak.upgrade() {
                    apps.refresh.borrow_mut().take();
                    apps.load();
                    apps.changed.notify();
                }
            });
            *apps.refresh.borrow_mut() = Some(id);
        });
        INSTANCE.with(|c| *c.borrow_mut() = Some(apps.clone()));
        apps
    }

    fn load(&self) {
        let all: Vec<gio_unix::DesktopAppInfo> =
            gio::AppInfo::all().into_iter().filter_map(|a| a.downcast::<gio_unix::DesktopAppInfo>().ok()).collect();
        let mut visible: Vec<gio_unix::DesktopAppInfo> = all.iter().filter(|a| a.should_show()).cloned().collect();
        visible.sort_by_key(|a| a.display_name().to_lowercase());
        let mut by_id = HashMap::new();
        let mut index: HashMap<String, gio_unix::DesktopAppInfo> = HashMap::new();
        for a in &all {
            let id = a.id().map(|s| s.to_string()).unwrap_or_default();
            by_id.insert(id.clone(), a.clone());
            let keys = [
                Some(id.strip_suffix(".desktop").unwrap_or(&id).to_owned()),
                a.startup_wm_class().map(|s| s.to_string()),
                a.executable().and_then(|e| e.file_name().map(|n| n.to_string_lossy().into_owned())),
            ];
            for k in keys.into_iter().flatten().filter(|k| !k.is_empty()) {
                // Prefer visible entries over hidden helpers with the same key.
                let nk = norm(&k);
                let replace = match index.get(&nk) {
                    None => true,
                    Some(existing) => a.should_show() && !existing.should_show(),
                };
                if replace {
                    index.insert(nk, a.clone());
                }
            }
        }
        *self.all.borrow_mut() = all;
        *self.visible.borrow_mut() = visible;
        *self.by_id.borrow_mut() = by_id;
        *self.index.borrow_mut() = index;
        self.match_cache.borrow_mut().clear();
    }

    pub fn visible(&self) -> Vec<gio_unix::DesktopAppInfo> {
        self.visible.borrow().clone()
    }

    pub fn lookup(&self, desktop_id: &str) -> Option<gio_unix::DesktopAppInfo> {
        if desktop_id.is_empty() {
            return None;
        }
        let id = if desktop_id.ends_with(".desktop") { desktop_id.to_owned() } else { format!("{desktop_id}.desktop") };
        if let Some(a) = self.by_id.borrow().get(&id) {
            return Some(a.clone());
        }
        gio_unix::DesktopAppInfo::new(&id)
    }

    /// Best desktop entry for a Wayland app_id / X11 WM_CLASS.
    pub fn for_app_id(&self, app_id: &str) -> Option<gio_unix::DesktopAppInfo> {
        if app_id.is_empty() {
            return None;
        }
        if let Some(cached) = self.match_cache.borrow().get(app_id) {
            return cached.clone();
        }
        let mut found = self
            .lookup(app_id)
            .or_else(|| self.lookup(&app_id.to_lowercase()))
            .or_else(|| self.index.borrow().get(&norm(app_id)).cloned());
        if found.is_none() {
            if let Some((_, last)) = app_id.rsplit_once('.') {
                found = self.index.borrow().get(&norm(last)).cloned();
            }
        }
        if found.is_none() {
            // Last resort: GIO's search (by name, exec, keywords).
            found = gio_unix::DesktopAppInfo::search(app_id).into_iter().flatten().find_map(|id| self.lookup(id.as_str()));
        }
        self.match_cache.borrow_mut().insert(app_id.to_owned(), found.clone());
        found
    }

    /// Rank visible apps for the Start menu search.
    pub fn search(&self, text: &str, limit: usize) -> Vec<gio_unix::DesktopAppInfo> {
        let text = text.trim().to_lowercase();
        if text.is_empty() {
            return Vec::new();
        }
        let mut scored: Vec<(u8, String, gio_unix::DesktopAppInfo)> = Vec::new();
        for a in self.visible.borrow().iter() {
            let name = a.display_name().to_lowercase();
            let score = if name.starts_with(&text) {
                Some(0)
            } else if name.split_whitespace().any(|w| w.starts_with(&text)) {
                Some(1)
            } else if name.contains(&text) {
                Some(2)
            } else {
                let mut hay = Vec::new();
                if let Some(g) = a.generic_name() {
                    hay.push(g.to_string());
                }
                if let Some(d) = a.description() {
                    hay.push(d.to_string());
                }
                hay.extend(a.keywords().iter().map(|k| k.to_string()));
                if let Some(e) = a.executable() {
                    hay.push(e.to_string_lossy().into_owned());
                }
                hay.join(" ").to_lowercase().contains(&text).then_some(3)
            };
            if let Some(s) = score {
                scored.push((s, name, a.clone()));
            }
        }
        scored.sort_by(|a, b| (a.0, &a.1).cmp(&(b.0, &b.1)));
        scored.into_iter().take(limit).map(|(_, _, a)| a).collect()
    }
}

/// A `gio::Icon` for an app (or a guess from the app_id).
pub fn icon_for(app: Option<&gio_unix::DesktopAppInfo>, app_id: Option<&str>) -> gio::Icon {
    if let Some(icon) = app.and_then(|a| a.icon()) {
        return icon;
    }
    match app_id.filter(|s| !s.is_empty()) {
        Some(id) => gio::ThemedIcon::with_default_fallbacks(&id.to_lowercase()).upcast(),
        None => gio::ThemedIcon::new("application-x-executable").upcast(),
    }
}

// ---- launching ---------------------------------------------------------------

/// Move a launched app into its own systemd scope (like GNOME does), so it is
/// not part of the shell's service and survives a shell restart.
fn systemd_scope(name: &str, pid: i32) {
    let Ok(bus) = gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE) else { return };
    let safe: String = name.chars().map(|c| if c.is_ascii_alphanumeric() || "_.-".contains(c) { c } else { '_' }).collect();
    let unit = format!("app-intide-{safe}-{pid}.scope");
    let props: Vec<(String, glib::Variant)> = vec![
        ("PIDs".into(), vec![pid as u32].to_variant()),
        ("CollectMode".into(), "inactive-or-failed".to_variant()),
    ];
    let aux: Vec<(String, Vec<(String, glib::Variant)>)> = Vec::new();
    bus.call(Some("org.freedesktop.systemd1"), "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager",
        "StartTransientUnit", Some(&(unit, "fail", props, aux).to_variant()), None, gio::DBusCallFlags::NONE, -1,
        gio::Cancellable::NONE, |_| {});
}

pub fn launch(app: &gio_unix::DesktopAppInfo, uris: &[&str], action: Option<&str>) -> bool {
    let name = app.id().map(|s| s.trim_end_matches(".desktop").to_owned()).unwrap_or_else(|| "app".into());
    if let Some(action) = action {
        app.launch_action(action, context().as_ref());
        return true;
    }
    let scope_name = name.clone();
    let result = app.launch_uris_as_manager_with_fds(
        uris,
        context().as_ref(),
        glib::SpawnFlags::SEARCH_PATH,
        None,
        Some(&mut |_: &gio_unix::DesktopAppInfo, pid: glib::Pid| systemd_scope(&scope_name, pid.0)),
        None::<std::os::fd::BorrowedFd<'_>>,
        None::<std::os::fd::BorrowedFd<'_>>,
        None::<std::os::fd::BorrowedFd<'_>>,
    );
    match result {
        Ok(()) => true,
        Err(e) => {
            eprintln!("intide: failed to launch {name}: {}", e.message());
            false
        }
    }
}

/// `glib::spawn_async` with the shell's environment. glib-rs always passes
/// envp, so an empty slice would start the child with no environment at all.
pub fn spawn_child(argv: &[&Path], flags: glib::SpawnFlags) -> Result<glib::Pid, glib::Error> {
    // Children must not inherit the layer-shell preload.
    let envp: Vec<std::ffi::OsString> = std::env::vars_os()
        .filter(|(k, v)| !(k == "LD_PRELOAD" && v.to_string_lossy().contains("libgtk4-layer-shell")))
        .map(|(k, v)| {
            let mut s = k;
            s.push("=");
            s.push(v);
            s
        })
        .collect();
    let env_paths: Vec<&Path> = envp.iter().map(Path::new).collect();
    glib::spawn_async(None::<&Path>, argv, &env_paths, flags, None)
}

/// Run a command detached in its own scope. A single string runs through `/bin/sh -c`.
pub fn spawn(argv: &[&str], name: Option<&str>) -> bool {
    let (argv, default_name): (Vec<String>, String) = if argv.len() == 1 && argv[0].contains(char::is_whitespace) {
        let first = argv[0].split_whitespace().next().unwrap_or("cmd").to_owned();
        (vec!["/bin/sh".into(), "-c".into(), argv[0].to_owned()], first)
    } else {
        let first = argv.first().map(|a| Path::new(a).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()).unwrap_or_default();
        (argv.iter().map(|s| s.to_string()).collect(), first)
    };
    let name = name.map(str::to_owned).unwrap_or(default_name);
    let paths: Vec<&Path> = argv.iter().map(Path::new).collect();
    match spawn_child(&paths, glib::SpawnFlags::SEARCH_PATH | glib::SpawnFlags::DO_NOT_REAP_CHILD) {
        Ok(pid) => {
            glib::child_watch_add_local(pid, |_, _| {});
            let base = Path::new(&name).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or(name);
            systemd_scope(&base, pid.0);
            true
        }
        Err(e) => {
            eprintln!("intide: failed to run {argv:?}: {}", e.message());
            false
        }
    }
}

/// What to launch for a role.
pub enum Preferred {
    Command(String),
    App(gio::AppInfo),
}

/// Entry for a role: terminal, file_manager, browser, task_manager.
pub fn preferred(kind: &str) -> Option<Preferred> {
    let custom = Config::get().string(&format!("commands.{kind}"));
    if !custom.is_empty() {
        return Some(Preferred::Command(custom));
    }
    match kind {
        "file_manager" => return gio::AppInfo::default_for_type("inode/directory", false).map(Preferred::App),
        "browser" => return gio::AppInfo::default_for_uri_scheme("https").map(Preferred::App),
        _ => {}
    }
    let candidates: &[&str] = match kind {
        "terminal" => &["org.gnome.Console", "org.gnome.Terminal", "kitty", "foot", "Alacritty",
            "org.wezfurlong.wezterm", "xfce4-terminal", "org.kde.konsole"],
        "task_manager" => &["io.missioncenter.MissionCenter", "org.gnome.SystemMonitor", "gnome-system-monitor",
            "xfce4-taskmanager", "htop", "btop"],
        _ => &[],
    };
    let apps = Apps::get();
    candidates.iter().find_map(|c| apps.lookup(c)).map(|a| Preferred::App(a.upcast()))
}

pub fn launch_preferred(kind: &str, uris: &[&str]) -> bool {
    match preferred(kind) {
        Some(Preferred::Command(c)) => spawn(&[&c], None),
        Some(Preferred::App(app)) => match app.downcast::<gio_unix::DesktopAppInfo>() {
            Ok(d) => launch(&d, uris, None),
            Err(app) => app.launch_uris(uris, context().as_ref()).is_ok(),
        },
        None => false,
    }
}

pub fn open_uri(uri: &str) {
    if let Err(e) = gio::AppInfo::launch_default_for_uri(uri, context().as_ref()) {
        eprintln!("intide: cannot open {uri}: {}", e.message());
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spawn_child_inherits_environment() {
        let argv = [Path::new("/bin/sh"), Path::new("-c"), Path::new("[ -n \"$PATH\" ] && [ -n \"$HOME\" ]")];
        let pid = spawn_child(&argv, glib::SpawnFlags::DO_NOT_REAP_CHILD).unwrap();
        let mut status = 0;
        assert_eq!(unsafe { libc::waitpid(pid.0, &mut status, 0) }, pid.0);
        assert!(libc::WIFEXITED(status) && libc::WEXITSTATUS(status) == 0, "child saw no environment");
    }
}
