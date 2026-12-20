//! Battery (UPower), power profiles (power-profiles-daemon) and session
//! actions (logind).

use std::rc::Rc;

use gio::prelude::*;
use glib::Variant;
use intide_common::signal::Signal;

use crate::dbus::{self, prop};

const UPOWER: &str = "org.freedesktop.UPower";
const DISPLAY_DEVICE: &str = "/org/freedesktop/UPower/devices/DisplayDevice";

pub struct Power {
    battery: Option<gio::DBusProxy>,
    upower: Option<gio::DBusProxy>,
    profiles: Option<gio::DBusProxy>,
    pub changed: Signal,
}

crate::singleton!(Power);

impl Power {
    fn new() -> Rc<Power> {
        Self::watch(Self::proxies())
    }

    /// The lock screen must never wait for the system bus before securing the session.
    pub async fn new_async() -> Option<Rc<Power>> {
        let proxies = gio::spawn_blocking(Self::proxies).await.ok()?;
        Some(Self::watch(proxies))
    }

    fn proxies() -> [Option<gio::DBusProxy>; 3] {
        let quiet = |name: &str, path: &str, iface: &str| {
            gio::DBusProxy::for_bus_sync(gio::BusType::System, gio::DBusProxyFlags::NONE, None, name, path, iface, gio::Cancellable::NONE).ok()
        };
        let battery = quiet(UPOWER, DISPLAY_DEVICE, &format!("{UPOWER}.Device"));
        let upower = battery.as_ref().and_then(|_| quiet(UPOWER, "/org/freedesktop/UPower", UPOWER));
        let mut profiles = None;
        for (name, path, iface) in [
            ("org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles", "org.freedesktop.UPower.PowerProfiles"),
            ("net.hadess.PowerProfiles", "/net/hadess/PowerProfiles", "net.hadess.PowerProfiles"),
        ] {
            if let Some(p) = quiet(name, path, iface) {
                if p.name_owner().is_some() || p.cached_property("ActiveProfile").is_some() {
                    profiles = Some(p);
                    break;
                }
            }
        }
        [battery, upower, profiles]
    }

    fn watch([battery, upower, profiles]: [Option<gio::DBusProxy>; 3]) -> Rc<Power> {
        let power = Rc::new(Power { battery, upower, profiles, changed: Signal::new() });
        for p in [&power.battery, &power.upower, &power.profiles].into_iter().flatten() {
            let weak = Rc::downgrade(&power);
            p.connect_local("g-properties-changed", false, move |_| {
                if let Some(p) = weak.upgrade() {
                    p.changed.notify();
                }
                None
            });
        }
        power
    }

    fn bat<T: glib::variant::FromVariant>(&self, key: &str) -> Option<T> {
        prop(self.battery.as_ref(), key)
    }

    pub fn has_battery(&self) -> bool {
        self.bat::<bool>("IsPresent").unwrap_or(false) && self.bat::<u32>("Type") == Some(2)
    }

    pub fn percentage(&self) -> f64 {
        self.bat("Percentage").unwrap_or(0.0)
    }

    /// 1 charging, 2 discharging, 3 empty, 4 fully charged, 5 pending charge, 6 pending discharge.
    pub fn state(&self) -> u32 {
        self.bat("State").unwrap_or(0)
    }

    pub fn charging(&self) -> bool {
        matches!(self.state(), 1 | 4 | 5)
    }

    pub fn on_battery(&self) -> bool {
        prop(self.upower.as_ref(), "OnBattery").unwrap_or(false)
    }

    pub fn icon(&self) -> String {
        self.bat::<String>("IconName").filter(|s| !s.is_empty()).unwrap_or_else(|| "battery-missing-symbolic".into())
    }

    pub fn time_text(&self) -> String {
        let secs: i64 = if self.charging() { self.bat("TimeToFull") } else { self.bat("TimeToEmpty") }.unwrap_or(0);
        if secs == 0 {
            return String::new();
        }
        let (h, m) = ((secs / 60) / 60, (secs / 60) % 60);
        let t = if h > 0 { format!("{h} h {m} min") } else { format!("{m} min") };
        if self.charging() { format!("{t} until full") } else { format!("{t} remaining") }
    }

    pub fn profile(&self) -> Option<String> {
        prop(self.profiles.as_ref(), "ActiveProfile")
    }

    pub fn available_profiles(&self) -> Vec<String> {
        let Some(v) = self.profiles.as_ref().and_then(|p| p.cached_property("Profiles")) else { return Vec::new() };
        v.iter()
            .filter_map(|entry| {
                let dict = glib::VariantDict::new(Some(&entry));
                dict.lookup::<String>("Profile").ok().flatten()
            })
            .collect()
    }

    pub fn set_profile(&self, name: &str) {
        let Some(p) = &self.profiles else { return };
        p.call(
            "org.freedesktop.DBus.Properties.Set",
            Some(&(p.interface_name().as_str(), "ActiveProfile", name.to_variant()).to_variant()),
            gio::DBusCallFlags::NONE,
            -1,
            gio::Cancellable::NONE,
            |_| {},
        );
    }
}

// ---- session actions (logind) -------------------------------------------

fn logind(method: &str, args: Variant) {
    if let Some(bus) = dbus::system() {
        dbus::call_flags(&bus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
            method, Some(args), gio::DBusCallFlags::ALLOW_INTERACTIVE_AUTHORIZATION, |_| {});
    }
}

/// `action`: PowerOff, Reboot, Suspend, Hibernate.
pub fn can(action: &str) -> bool {
    let Some(bus) = dbus::system() else { return false };
    bus.call_sync(Some("org.freedesktop.login1"), "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
        &format!("Can{action}"), None, None, gio::DBusCallFlags::NONE, 1000, gio::Cancellable::NONE)
        .ok()
        .and_then(|r| r.get::<(String,)>())
        .is_some_and(|(v,)| v == "yes" || v == "challenge")
}

pub fn power_off() {
    logind("PowerOff", (true,).to_variant());
}

pub fn reboot() {
    logind("Reboot", (true,).to_variant());
}

pub fn suspend() {
    logind("Suspend", (true,).to_variant());
}

pub fn hibernate() {
    logind("Hibernate", (true,).to_variant());
}

/// Ask logind to lock this session; the idle daemon runs the locker.
pub fn lock() {
    if let Ok(sid) = std::env::var("XDG_SESSION_ID") {
        if !sid.is_empty() {
            logind("LockSession", (sid,).to_variant());
            return;
        }
    }
    let _ = glib::spawn_command_line_async("loginctl lock-session");
}

/// End the labwc session: SIGTERM to the verified compositor process.
pub fn logout() -> Result<(), String> {
    use std::os::unix::fs::MetadataExt;
    // Pin the inherited process before checking identity; never target a recycled PID.
    let raw = std::env::var("LABWC_PID").unwrap_or_default();
    let session = std::env::var("XDG_SESSION_ID").unwrap_or_default();
    let pid: i32 = raw.parse().ok().filter(|p| *p > 1 && raw.bytes().all(|b| b.is_ascii_digit())).ok_or("Cannot verify labwc session for logout")?;
    if session.is_empty() {
        return Err("Cannot verify labwc session for logout".into());
    }
    let fd = unsafe { libc::syscall(libc::SYS_pidfd_open, pid, 0) } as i32;
    if fd < 0 {
        return Err(format!("Cannot open labwc process: {}", std::io::Error::last_os_error()));
    }
    let result = (|| {
        let proc = std::path::PathBuf::from(format!("/proc/{pid}"));
        let env = std::fs::read(proc.join("environ")).map_err(|e| e.to_string())?;
        let exe = std::fs::read_link(proc.join("exe")).map_err(|e| e.to_string())?;
        // The kernel appends " (deleted)" when an upgrade replaces the running binary.
        let exe_name = exe.file_name().map(|n| n.to_string_lossy().trim_end_matches(" (deleted)").to_owned()).unwrap_or_default();
        let uid = std::fs::metadata(&proc).map_err(|e| e.to_string())?.uid();
        let marker = format!("XDG_SESSION_ID={session}");
        if uid != unsafe { libc::getuid() } || exe_name != "labwc" || !env.split(|b| *b == 0).any(|v| v == marker.as_bytes()) {
            return Err("LABWC_PID does not identify this user's labwc session".to_owned());
        }
        let r = unsafe { libc::syscall(libc::SYS_pidfd_send_signal, fd, libc::SIGTERM, std::ptr::null::<libc::siginfo_t>(), 0) };
        if r != 0 {
            return Err(std::io::Error::last_os_error().to_string());
        }
        Ok(())
    })();
    unsafe { libc::close(fd) };
    result
}
