//! Idle actions through swayidle: screen off (wlopm), lock and suspend.
//!
//! The shell also holds a logind sleep delay inhibitor while the session is
//! unlocked. logind only waits for the locker if that inhibitor exists before
//! the sleep request: starting the locker from the sleep signal alone lets the
//! machine suspend first, so the lock screen only appears (and the desktop is
//! visible) after resume.

use std::cell::{Cell, RefCell};
use std::os::fd::OwnedFd;
use std::path::Path;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gio, glib};
use wfde_common::config::Config;
use wfde_common::paths;
use wfde_services::power::Power;

const LOGIN1: &str = "org.freedesktop.login1";
const LOGIN1_PATH: &str = "/org/freedesktop/login1";
const LOGIN1_MANAGER: &str = "org.freedesktop.login1.Manager";
const GUARD_TIMEOUT_MS: u64 = 3000;

fn locker() -> String {
    let l = Config::get().string("commands.lock");
    if l.is_empty() { "wfde-lock".into() } else { l }
}

fn locker_process(locker: &str) -> String {
    let exe = locker.split_whitespace().next().map(|e| Path::new(e).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()).unwrap_or_default();
    if exe == "wfde-lock" { "gtklock".into() } else { exe }
}

/// Keep a sleep delay inhibitor until wfde-lock reports the session locked.
///
/// wfde-lock runs gtklock with -L/-U: gtklock calls `wfde-ctl lock-ready`
/// when the compositor accepts the lock and `wfde-ctl lock-released` after
/// unlocking. A locker without those notifications cannot be awaited, so it
/// is only started on sleep and the inhibitor stays unused.
struct LockGuard {
    locked: Cell<bool>,
    fd: RefCell<Option<OwnedFd>>,
    timeout: RefCell<Option<glib::SourceId>>,
    bus: Option<gio::DBusConnection>,
    _sub: RefCell<Option<gio::SignalSubscription>>,
}

impl LockGuard {
    fn new() -> Rc<LockGuard> {
        let bus = gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE).ok();
        Rc::new(LockGuard { locked: Cell::new(false), fd: RefCell::new(None), timeout: RefCell::new(None), bus, _sub: RefCell::new(None) })
    }

    fn guarded(&self) -> bool {
        locker().split_whitespace().next().is_some_and(|e| Path::new(e).file_name().is_some_and(|n| n == "wfde-lock"))
    }

    fn refresh(&self) {
        if self.guarded() && !self.locked.get() {
            self.inhibit();
        } else if !self.guarded() {
            self.release();
        }
    }

    fn inhibit(&self) {
        if self.fd.borrow().is_some() || self.locked.get() || !self.guarded() {
            return;
        }
        let Some(bus) = &self.bus else { return };
        let result = bus.call_with_unix_fd_list_sync(
            Some(LOGIN1), LOGIN1_PATH, LOGIN1_MANAGER, "Inhibit",
            Some(&("sleep", "wfde", "Lock screen before sleep", "delay").to_variant()),
            Some(glib::VariantTy::new("(h)").unwrap()), gio::DBusCallFlags::NONE, 2000, None::<&gio::UnixFDList>, gio::Cancellable::NONE);
        match result {
            Ok((reply, Some(fds))) => {
                if let Some((handle,)) = reply.get::<(glib::variant::Handle,)>() {
                    if let Ok(fd) = fds.get(handle.0) {
                        *self.fd.borrow_mut() = Some(fd);
                    }
                }
            }
            Ok(_) => {}
            Err(e) => eprintln!("wfde: sleep inhibitor unavailable: {}", e.message()),
        }
    }

    fn release(&self) {
        if let Some(id) = self.timeout.borrow_mut().take() {
            id.remove();
        }
        self.fd.borrow_mut().take();
    }
}

pub struct Idle {
    pid: Cell<Option<glib::Pid>>,
    on_battery: Cell<bool>,
    guard: Rc<LockGuard>,
    weak: RefCell<Weak<Idle>>,
}

impl Idle {
    pub fn new() -> Rc<Idle> {
        let power = Power::get();
        let idle = Rc::new(Idle { pid: Cell::new(None), on_battery: Cell::new(power.on_battery()), guard: LockGuard::new(), weak: RefCell::new(Weak::new()) });
        *idle.weak.borrow_mut() = Rc::downgrade(&idle);
        if let Some(bus) = idle.guard.bus.clone() {
            let weak = Rc::downgrade(&idle);
            let sub = bus.subscribe_to_signal(Some(LOGIN1), Some(LOGIN1_MANAGER), Some("PrepareForSleep"), Some(LOGIN1_PATH), None,
                gio::DBusSignalFlags::NONE, move |s| {
                    if let (Some(i), Some((sleeping,))) = (weak.upgrade(), s.parameters.get::<(bool,)>()) {
                        i.handle_sleep(sleeping);
                    }
                });
            *idle.guard._sub.borrow_mut() = Some(sub);
        }
        idle.guard.refresh();
        let weak = Rc::downgrade(&idle);
        Config::get().connect_changed(move |k| {
            if k.starts_with("power") || k.starts_with("commands") {
                if let Some(i) = weak.upgrade() {
                    i.restart();
                }
            }
        });
        let weak = Rc::downgrade(&idle);
        power.changed.connect(move |_| {
            let Some(i) = weak.upgrade() else { return };
            let on = Power::get().on_battery();
            if on != i.on_battery.get() {
                i.on_battery.set(on);
                i.restart();
            }
        });
        idle.restart();
        idle
    }

    fn handle_sleep(&self, sleeping: bool) {
        if let Some(id) = self.guard.timeout.borrow_mut().take() {
            id.remove();
        }
        if sleeping {
            if self.guard.locked.get() || !Config::get().bool("power.lock_on_suspend") {
                self.guard.release();
                return;
            }
            self.lock_now();
            // A broken locker must not hold the machine awake indefinitely.
            let guard = Rc::downgrade(&self.guard);
            let id = glib::timeout_add_local_once(Duration::from_millis(GUARD_TIMEOUT_MS), move || {
                if let Some(g) = guard.upgrade() {
                    g.timeout.borrow_mut().take();
                    g.release();
                }
            });
            *self.guard.timeout.borrow_mut() = Some(id);
        } else if self.guard.guarded() && !self.guard.locked.get() {
            self.guard.inhibit();
        }
    }

    /// Run the locker directly: swayidle's sleep signal is too late to hold a
    /// delay inhibitor and would add a round trip to logind.
    pub fn lock_now(&self) {
        let locker = locker();
        let running = std::process::Command::new("pgrep").args(["-x", &locker_process(&locker)]).output().is_ok_and(|o| o.status.success());
        if running {
            return;
        }
        let argv: Vec<&Path> = locker.split_whitespace().map(Path::new).collect();
        if let Err(e) = glib::spawn_async(None::<&Path>, &argv, &[] as &[&Path], glib::SpawnFlags::SEARCH_PATH, None) {
            eprintln!("wfde: could not lock: {}", e.message());
        }
    }

    pub fn restart(&self) {
        self.stop();
        self.guard.refresh();
        if paths::which("swayidle").is_none() {
            eprintln!("wfde: swayidle not found; idle lock/suspend disabled");
            return;
        }
        let config = Config::get();
        let mut argv: Vec<String> = ["swayidle", "-C", "/dev/null", "-w"].map(String::from).to_vec();
        let screen_off = config.int("power.screen_off_after");
        if screen_off > 0 {
            match paths::which("wlopm") {
                Some(helper) => {
                    let helper = wfde_common::session_env::shell_quote(&helper.to_string_lossy());
                    argv.extend(["timeout".into(), screen_off.to_string(), format!("{helper} --off '*'"), "resume".into(), format!("{helper} --on '*'")]);
                }
                None => eprintln!("wfde: wlopm not found; idle screen power-off disabled (no safe output-power helper)"),
            }
        }
        let lock_after = config.int("power.lock_after");
        if lock_after > 0 {
            argv.extend(["timeout".into(), lock_after.to_string(), "loginctl lock-session".into()]);
        }
        let suspend = if Power::get().on_battery() { config.int("power.suspend_after_battery") } else { config.int("power.suspend_after") };
        if suspend > 0 {
            argv.extend(["timeout".into(), suspend.to_string(), "systemctl suspend".into()]);
        }
        // logind's Lock signal (loginctl lock-session, Super+L) runs the locker.
        let locker = locker();
        argv.extend(["lock".into(), format!("pgrep -x {} >/dev/null || {locker}", locker_process(&locker))]);
        let paths: Vec<&Path> = argv.iter().map(Path::new).collect();
        match glib::spawn_async(None::<&Path>, &paths, &[] as &[&Path], glib::SpawnFlags::SEARCH_PATH | glib::SpawnFlags::DO_NOT_REAP_CHILD, None) {
            Ok(pid) => {
                self.pid.set(Some(pid));
                let weak = self.weak.borrow().clone();
                glib::child_watch_add_local(pid, move |pid, _| {
                    if let Some(i) = weak.upgrade() {
                        if i.pid.get() == Some(pid) {
                            i.pid.set(None);
                        }
                    }
                });
            }
            Err(e) => eprintln!("wfde: swayidle: {}", e.message()),
        }
    }

    pub fn lock_ready(&self) {
        self.guard.locked.set(true);
        self.guard.release();
    }

    pub fn lock_released(&self) {
        self.guard.locked.set(false);
        self.guard.inhibit();
    }

    pub fn stop(&self) {
        if let Some(pid) = self.pid.take() {
            unsafe { libc::kill(pid.0, libc::SIGTERM) };
        }
    }
}
