//! Idle-only inhibition through logind.
//!
//! The user's choice persists (`power.caffeine`): it is saved on every toggle
//! and re-applied when the shell starts, so Caffeine survives session restarts
//! and reboots.

use std::cell::{Cell, RefCell};
use std::os::fd::{AsRawFd, OwnedFd};
use std::rc::Rc;
use std::time::Duration;

use gio::prelude::*;
use intide_common::config::Config;
use intide_common::signal::Signal;

pub const PREFERENCE: &str = "power.caffeine";
/// The compositor or logind may not answer yet at login.
const RESTORE_ATTEMPTS: u32 = 5;
const RESTORE_INTERVAL: u32 = 2;

pub struct Caffeine {
    config: Option<Rc<Config>>,
    fd: RefCell<Option<OwnedFd>>,
    watch: RefCell<Option<glib::SourceId>>,
    restore_source: RefCell<Option<glib::SourceId>>,
    restore_left: Cell<u32>,
    pub error: RefCell<Option<String>>,
    pub changed: Signal,
    weak: RefCell<std::rc::Weak<Caffeine>>,
}

impl Caffeine {
    /// With a config, the choice is remembered and restorable.
    pub fn new(config: Option<Rc<Config>>) -> Rc<Caffeine> {
        let c = Rc::new(Caffeine {
            config,
            fd: RefCell::new(None),
            watch: RefCell::new(None),
            restore_source: RefCell::new(None),
            restore_left: Cell::new(0),
            error: RefCell::new(None),
            changed: Signal::new(),
            weak: RefCell::new(std::rc::Weak::new()),
        });
        *c.weak.borrow_mut() = Rc::downgrade(&c);
        c
    }

    pub fn enabled(&self) -> bool {
        self.fd.borrow().is_some() && self.watch.borrow().is_some()
    }

    fn wanted(&self) -> bool {
        self.config.as_ref().is_some_and(|c| c.bool(PREFERENCE))
    }

    fn acquire(&self) -> Result<OwnedFd, String> {
        let bus = gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE).map_err(|e| e.message().to_owned())?;
        let (reply, fds) = bus
            .call_with_unix_fd_list_sync(
                Some("org.freedesktop.login1"),
                "/org/freedesktop/login1",
                "org.freedesktop.login1.Manager",
                "Inhibit",
                Some(&("idle", "intide", "Caffeine", "block").to_variant()),
                Some(glib::VariantTy::new("(h)").unwrap()),
                gio::DBusCallFlags::NONE,
                2000,
                None::<&gio::UnixFDList>,
                gio::Cancellable::NONE,
            )
            .map_err(|e| e.message().to_owned())?;
        let (handle,): (glib::variant::Handle,) = reply.get().ok_or("invalid Inhibit reply")?;
        let fds = fds.ok_or("no inhibitor descriptor")?;
        let fd = fds.get(handle.0).map_err(|e| e.message().to_owned())?;
        Ok(fd)
    }

    /// The user's choice: applied, and remembered when it took effect.
    pub fn set_enabled(&self, on: bool) {
        self.cancel_restore();
        self.apply(on);
        if let Some(c) = &self.config {
            if self.enabled() == on {
                c.set(PREFERENCE, on);
            }
        }
    }

    /// Turn Caffeine back on if the user left it on, retrying for a while.
    pub fn restore(&self) {
        if !self.wanted() {
            return;
        }
        self.cancel_restore();
        self.restore_left.set(RESTORE_ATTEMPTS);
        self.try_restore();
    }

    fn try_restore(&self) {
        self.restore_source.borrow_mut().take();
        if self.enabled() || !self.wanted() {
            return;
        }
        self.apply(true);
        self.restore_left.set(self.restore_left.get().saturating_sub(1));
        if !self.enabled() && self.restore_left.get() > 0 {
            self.schedule_restore();
        }
    }

    fn schedule_restore(&self) {
        let weak = self.weak.borrow().clone();
        let id = glib::timeout_add_seconds_local_once(RESTORE_INTERVAL, move || {
            if let Some(c) = weak.upgrade() {
                c.try_restore();
            }
        });
        *self.restore_source.borrow_mut() = Some(id);
    }

    fn cancel_restore(&self) {
        if let Some(id) = self.restore_source.borrow_mut().take() {
            id.remove();
        }
    }

    fn apply(&self, on: bool) {
        if on == self.enabled() {
            return;
        }
        *self.error.borrow_mut() = None;
        if on {
            match self.acquire() {
                Ok(fd) => {
                    let weak = self.weak.borrow().clone();
                    let id = glib_unix::unix_fd_add_local(
                        fd.as_raw_fd(),
                        glib::IOCondition::IN | glib::IOCondition::HUP | glib::IOCondition::ERR,
                        move |_, _| {
                            if let Some(c) = weak.upgrade() {
                                c.watch.borrow_mut().take();
                                c.lost();
                            }
                            glib::ControlFlow::Break
                        },
                    );
                    *self.fd.borrow_mut() = Some(fd);
                    *self.watch.borrow_mut() = Some(id);
                }
                Err(e) => {
                    self.release();
                    *self.error.borrow_mut() = Some(format!("Caffeine unavailable: {e}"));
                }
            }
        } else {
            self.release();
        }
        self.changed.notify();
    }

    fn lost(&self) {
        self.release();
        *self.error.borrow_mut() = Some("Caffeine stopped: inhibitor connection lost".into());
        self.changed.notify();
        // Still wanted, e.g. after a logind restart: get it back if possible.
        if self.wanted() {
            self.cancel_restore();
            self.restore_left.set(RESTORE_ATTEMPTS);
            self.schedule_restore();
        }
    }

    fn release(&self) {
        if let Some(id) = self.watch.borrow_mut().take() {
            id.remove();
        }
        self.fd.borrow_mut().take();
    }

    /// Shell shutdown: release the inhibitor, keep the user's choice.
    pub fn close(&self) {
        self.cancel_restore();
        self.release();
        *self.error.borrow_mut() = None;
        self.changed.notify();
    }
}

#[allow(dead_code)]
const _: Duration = Duration::from_secs(0);
