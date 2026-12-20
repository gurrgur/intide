//! labwc displays: native preview watchdog and Intide-owned kanshi profiles.
//!
//! No global kanshi configuration or process is touched. The session runs
//! `init` then `run-kanshi`. Only this controller may configure outputs
//! alongside Settings. The native child (`intide-display-helper --preview`) owns
//! rollback even if Settings or the worker dies.

use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::fd::{AsRawFd, RawFd};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use serde_json::{Value, json};
use sha2::{Digest, Sha256};

use crate::fsutil::atomic_write_create;
use crate::ipc::{IpcError, poll_readable};
use crate::paths;

pub const TRANSFORMS: &[&str] = &["normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270"];

type Result<T> = std::result::Result<T, IpcError>;

fn err<T>(m: impl Into<String>) -> Result<T> {
    Err(IpcError(m.into()))
}

fn io_err(e: io::Error) -> IpcError {
    IpcError(e.to_string())
}

pub fn config_path() -> PathBuf {
    let config = std::env::var_os("XDG_CONFIG_HOME").map(PathBuf::from).unwrap_or_else(|| paths::home().join(".config"));
    config.join("intide/labwc/outputs.kanshi")
}

pub fn runtime_path() -> Result<PathBuf> {
    let runtime = std::env::var("XDG_RUNTIME_DIR").ok().filter(|v| !v.is_empty());
    let wayland = std::env::var("WAYLAND_DISPLAY").ok().filter(|v| !v.is_empty());
    let (Some(runtime), Some(wayland)) = (runtime, wayland) else {
        return err("Display control requires a Wayland session");
    };
    let token = hex(&Sha256::digest(wayland.as_bytes()))[..16].to_owned();
    Ok(PathBuf::from(runtime).join(format!("intide-displays-{token}.sock")))
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

pub fn helper_path() -> Result<PathBuf> {
    if let Some(p) = std::env::var_os("INTIDE_DISPLAY_HELPER").filter(|v| !v.is_empty()) {
        return Ok(PathBuf::from(p));
    }
    let libexec = paths::libexec_dir().join("intide-display-helper");
    if libexec.is_file() {
        return Ok(libexec);
    }
    if let Some(found) = paths::which("intide-display-helper") {
        return Ok(found);
    }
    for root in ["/usr/libexec/intide", "/usr/local/libexec/intide", "/usr/lib/intide"] {
        let p = Path::new(root).join("intide-display-helper");
        if p.is_file() {
            return Ok(p);
        }
    }
    err("Native display helper is missing. Install the updated Intide build.")
}

/// Strict JSON (no NaN/Infinity), one line, bounded wait and size.
pub fn receive(fd: RawFd, timeout: Duration) -> Result<Value> {
    let end = Instant::now() + timeout;
    let mut data = Vec::new();
    while data.len() < 262144 {
        let remaining = end.saturating_duration_since(Instant::now());
        if remaining.is_zero() || !poll_readable(fd, remaining) {
            return err("Display watchdog timed out; previous settings will be restored");
        }
        let mut byte = [0u8; 1];
        let n = unsafe { libc::read(fd, byte.as_mut_ptr().cast(), 1) };
        if n < 0 {
            let e = io::Error::last_os_error();
            if e.kind() == io::ErrorKind::Interrupted || e.kind() == io::ErrorKind::WouldBlock {
                continue;
            }
            return Err(io_err(e));
        }
        if n == 0 {
            return err("Display watchdog disconnected; inspect displays before retrying");
        }
        if byte[0] == b'\n' {
            return serde_json::from_slice(&data).map_err(|_| IpcError("Invalid display watchdog reply".into()));
        }
        data.push(byte[0]);
    }
    err("Display watchdog reply too large")
}

pub fn send(stream: &mut impl Write, value: &Value) -> Result<()> {
    let mut data = serde_json::to_vec(value).map_err(|e| IpcError(e.to_string()))?;
    data.push(b'\n');
    stream.write_all(&data).and_then(|_| stream.flush()).map_err(io_err)
}

pub fn checked(reply: Value) -> Result<Value> {
    if reply.get("result").and_then(Value::as_str) == Some("ok") {
        return Ok(reply);
    }
    let message = reply.get("error").and_then(Value::as_str).unwrap_or("Invalid display-control reply");
    err(message)
}

/// Native enumeration of outputs.
pub fn query() -> Result<Vec<Value>> {
    let output = Command::new(helper_path()?)
        .arg("--query")
        .stdin(Stdio::null())
        .output()
        .map_err(|e| IpcError(format!("Could not enumerate displays: {e}")))?;
    if !output.status.success() {
        return err(format!("Could not enumerate displays: helper exited with {}", output.status));
    }
    match serde_json::from_slice::<Value>(&output.stdout) {
        Ok(Value::Array(a)) => Ok(a),
        Ok(_) => err("Could not enumerate displays: Expected output list"),
        Err(e) => err(format!("Could not enumerate displays: {e}")),
    }
}

/// Native enumeration → exact protocol request (Hz → mHz).
pub fn request(output: &Value) -> Result<Value> {
    let modes = output["modes"].as_array().cloned().unwrap_or_default();
    let enabled = output["enabled"].as_bool().unwrap_or(false);
    let current = modes.iter().find(|m| m.get("current").and_then(Value::as_bool).unwrap_or(false));
    if enabled && current.is_none() {
        return err("Enabled display has no advertised current mode");
    }
    let mode = current.or(modes.first()).cloned().unwrap_or(json!({"width": 0, "height": 0, "refresh": 0}));
    let transform = output["transform"].as_str().and_then(|t| TRANSFORMS.iter().position(|x| *x == t));
    let Some(transform) = transform else { return err("Unknown output transform") };
    Ok(json!({
        "name": output["name"],
        "enabled": enabled,
        "width": mode["width"],
        "height": mode["height"],
        "refresh": (mode["refresh"].as_f64().unwrap_or(0.0) * 1000.0).round() as i64,
        "x": output["position"]["x"],
        "y": output["position"]["y"],
        "scale": output["scale"],
        "transform": transform,
        "vrr": output["adaptive_sync"],
    }))
}

/// Connector-only exact topology. No glob, shell, include or EDID interpolation.
pub fn profile(outputs: &[Value]) -> Result<(String, String)> {
    let names: Vec<&str> = outputs.iter().map(|o| o["name"].as_str().unwrap_or_default()).collect();
    let mut unique = names.clone();
    unique.sort_unstable();
    unique.dedup();
    let safe = |n: &str| !n.is_empty() && n.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-');
    if names.is_empty() || unique.len() != names.len() || !names.iter().all(|n| safe(n)) {
        return err("Unsafe or duplicate output identifiers; profile was not saved");
    }
    let key = hex(&Sha256::digest(unique.join("\0").as_bytes()))[..24].to_owned();
    let mut lines = vec![format!("profile intide-{key} {{")];
    let mut sorted: Vec<&Value> = outputs.iter().collect();
    sorted.sort_by_key(|o| o["name"].as_str().unwrap_or_default().to_owned());
    for o in sorted {
        let r = request(o)?;
        let mut line = format!("    output \"{}\" ", r["name"].as_str().unwrap_or_default());
        if !r["enabled"].as_bool().unwrap_or(false) {
            lines.push(line + "disable");
            continue;
        }
        let scale = r["scale"].as_f64().unwrap_or(f64::NAN);
        let (w, h, refresh) = (r["width"].as_i64().unwrap_or(0), r["height"].as_i64().unwrap_or(0), r["refresh"].as_i64().unwrap_or(0));
        if !scale.is_finite() || !(0.25..=8.0).contains(&scale) || w <= 0 || h <= 0 || refresh <= 0 {
            return err("Invalid output values; profile was not saved");
        }
        line += &format!(
            "enable mode {w}x{h}@{:.3}Hz position {},{} scale {scale:.8} transform {}",
            refresh as f64 / 1000.0,
            r["x"].as_i64().unwrap_or(0),
            r["y"].as_i64().unwrap_or(0),
            TRANSFORMS[r["transform"].as_u64().unwrap_or(0) as usize],
        );
        if o.get("vrr_available").is_some_and(crate::ipc::truthy) {
            line += if r["vrr"].as_bool().unwrap_or(false) { " adaptive_sync on" } else { " adaptive_sync off" };
        }
        lines.push(line);
    }
    lines.push("}".into());
    lines.push(String::new());
    Ok((key, lines.join("\n")))
}

/// Replace only this topology; retain standalone/dock profiles and other text.
pub fn persist(outputs: &[Value]) -> Result<Vec<u8>> {
    let path = config_path();
    // Refuse unreadable/missing config, never overwrite blindly.
    let original = fs::read(&path).map_err(io_err)?;
    let mut text = String::from_utf8(original.clone()).map_err(|e| IpcError(e.to_string()))?;
    let (key, body) = profile(outputs)?;
    let start = format!("# intide-profile {key}\n");
    let end = format!("# intide-end {key}\n");
    let block = format!("{start}{body}{end}");
    if text.matches(&start).count() != text.matches(&end).count() || text.matches(&start).count() > 1 {
        return err("Malformed Intide display profile markers");
    }
    if let Some((before, rest)) = text.split_once(&start) {
        let after = rest.split_once(&end).map(|(_, a)| a).unwrap_or_default();
        text = format!("{before}{block}{after}");
    } else {
        if !text.is_empty() && !text.ends_with('\n') {
            text.push('\n');
        }
        text.push_str(&block);
    }
    atomic_write_create(&path, text.as_bytes()).map_err(io_err)?;
    Ok(original)
}

pub fn journal_path() -> PathBuf {
    config_path().with_extension("preview-backup")
}

pub fn init(recover: bool) -> io::Result<()> {
    let path = config_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    // Interrupted persistence is never promoted on next login.
    let journal = journal_path();
    if recover && journal.exists() {
        atomic_write_create(&path, &fs::read(&journal)?)?;
        fs::remove_file(&journal)?;
    }
    match OpenOptions::new().write(true).create_new(true).open(&path) {
        Ok(mut f) => f.write_all(b"# Intide confirmed output profiles. No profile means compositor defaults.\n"),
        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => Ok(()),
        Err(e) => Err(e),
    }
}

fn flock_exclusive(file: &File) -> io::Result<()> {
    if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn lock_file(address: &Path) -> io::Result<File> {
    let mut name = address.as_os_str().to_owned();
    name.push(".lock");
    OpenOptions::new().append(true).create(true).open(PathBuf::from(name))
}

static STOPPING: AtomicBool = AtomicBool::new(false);

extern "C" fn stop_signal(_: libc::c_int) {
    STOPPING.store(true, Ordering::SeqCst);
}

/// Session-owned kanshi supervisor. Stop and wait for the exact child; no
/// global process signals. A lost pause lease stays paused: resuming before
/// the native crash rollback finishes would race hardware.
pub fn run_kanshi() -> Result<()> {
    let address = runtime_path()?;
    // Serialize startup/recovery against any surviving native preview worker.
    let startup_lock = lock_file(&address).map_err(io_err)?;
    flock_exclusive(&startup_lock).map_err(io_err)?;
    // Binding fails closed if another session/controller owns this endpoint.
    let server = match UnixListener::bind(&address) {
        Ok(s) => s,
        Err(_) => match UnixStream::connect(&address) {
            Ok(_) => return err("Intide display controller is already running"),
            Err(e) if e.kind() == io::ErrorKind::ConnectionRefused => {
                fs::remove_file(&address).map_err(io_err)?;
                UnixListener::bind(&address).map_err(io_err)?
            }
            Err(e) => return Err(io_err(e)),
        },
    };
    init(true).map_err(io_err)?;
    fs::set_permissions(&address, fs::Permissions::from_mode(0o600)).map_err(io_err)?;
    server.set_nonblocking(true).map_err(io_err)?;
    unsafe {
        libc::signal(libc::SIGTERM, stop_signal as extern "C" fn(libc::c_int) as libc::sighandler_t);
        libc::signal(libc::SIGINT, stop_signal as extern "C" fn(libc::c_int) as libc::sighandler_t);
    }
    let start = || Command::new("kanshi").arg("-c").arg(config_path()).spawn().ok();
    let stop = |child: &mut Option<Child>| {
        if let Some(mut c) = child.take() {
            if matches!(c.try_wait(), Ok(None)) {
                unsafe { libc::kill(c.id() as i32, libc::SIGTERM) };
                if !wait_timeout(&mut c, Duration::from_secs(3)) {
                    let _ = c.kill();
                    wait_timeout(&mut c, Duration::from_secs(3));
                }
            }
        }
    };
    let mut child = start();
    drop(startup_lock);
    let mut clients: Vec<UnixStream> = Vec::new();
    let mut owner_fd: Option<RawFd> = None;
    while !STOPPING.load(Ordering::SeqCst) {
        let mut fds: Vec<libc::pollfd> = vec![libc::pollfd { fd: server.as_raw_fd(), events: libc::POLLIN, revents: 0 }];
        fds.extend(clients.iter().map(|c| libc::pollfd { fd: c.as_raw_fd(), events: libc::POLLIN, revents: 0 }));
        let r = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, 200) };
        if r <= 0 {
            continue;
        }
        if fds[0].revents != 0 {
            while let Ok((conn, _)) = server.accept() {
                let _ = conn.set_nonblocking(false);
                clients.push(conn);
            }
        }
        let ready: Vec<RawFd> = fds[1..].iter().filter(|p| p.revents != 0).map(|p| p.fd).collect();
        for fd in ready {
            let Some(index) = clients.iter().position(|c| c.as_raw_fd() == fd) else { continue };
            let outcome = (|| -> Result<()> {
                let command = receive(fd, Duration::from_secs(1))?;
                let action = command.get("action").and_then(Value::as_str);
                let client = &mut clients[index];
                if action == Some("pause") && owner_fd.is_none() {
                    stop(&mut child);
                    owner_fd = Some(fd);
                    send(client, &json!({"result": "ok"}))
                } else if action == Some("resume") && owner_fd == Some(fd) {
                    child = start();
                    owner_fd = None;
                    send(client, &json!({"result": "ok"}))
                } else {
                    send(client, &json!({"result": "error", "error": "Another display preview owns persistence"}))
                }
            })();
            if outcome.is_err() {
                if owner_fd == Some(fd) {
                    owner_fd = None; // Leave child stopped until explicit safe recovery.
                }
                clients.remove(index);
            }
        }
    }
    stop(&mut child);
    drop(clients);
    drop(server);
    let _ = fs::remove_file(&address);
    Ok(())
}

fn wait_timeout(child: &mut Child, timeout: Duration) -> bool {
    let end = Instant::now() + timeout;
    loop {
        match child.try_wait() {
            Ok(Some(_)) | Err(_) => return true,
            Ok(None) if Instant::now() >= end => return false,
            Ok(None) => std::thread::sleep(Duration::from_millis(20)),
        }
    }
}

struct Native {
    child: Child,
    stdin: Option<ChildStdin>,
    stdout: ChildStdout,
}

/// Preview transaction worker, detached from Settings' lifetime. Reads
/// commands on stdin and answers on stdout; EOF on the native helper's stdin
/// triggers its synchronous rollback.
pub fn worker() {
    let stdin_fd = io::stdin().as_raw_fd();
    let mut stdout = io::stdout();
    let mut controller: Option<UnixStream> = None;
    let mut native: Option<Native> = None;
    let mut original: Option<Vec<u8>> = None;
    let mut committed = false;
    let mut profiles_safe = false;
    let mut safe = false;
    let mut lease = false;
    let mut lock: Option<File> = None;

    let result = (|| -> Result<()> {
        let address = runtime_path()?;
        let l = lock_file(&address).map_err(io_err)?;
        flock_exclusive(&l).map_err(|_| IpcError("Another display preview is still active or rolling back".into()))?;
        let lock_fd = l.as_raw_fd();
        lock = Some(l);
        let mut c = UnixStream::connect(&address)
            .map_err(|_| IpcError("Intide display profile controller is unavailable; restart the Intide session".into()))?;
        c.set_read_timeout(Some(Duration::from_secs(5))).ok();
        send(&mut c, &json!({"action": "pause"}))?;
        checked(receive(c.as_raw_fd(), Duration::from_secs(7))?)?;
        controller = Some(c);
        lease = true;
        // A killed previous worker may have saved an unconfirmed profile. Recover
        // while holding the inherited transaction lock and with kanshi stopped.
        init(true).map_err(io_err)?;
        profiles_safe = true;
        safe = true; // No output request has been submitted yet.
        let mut command = Command::new(helper_path()?);
        command.arg("--preview").stdin(Stdio::piped()).stdout(Stdio::piped());
        unsafe {
            command.pre_exec(move || {
                // New session, and keep the transaction lock open in the child.
                libc::setsid();
                let flags = libc::fcntl(lock_fd, libc::F_GETFD);
                libc::fcntl(lock_fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC);
                Ok(())
            });
        }
        let mut child = command.spawn().map_err(io_err)?;
        let n = Native { stdin: child.stdin.take(), stdout: child.stdout.take().unwrap(), child };
        let native_out = n.stdout.as_raw_fd();
        native = Some(n);
        let baseline = receive(native_out, Duration::from_secs(7))?;
        if !baseline.is_array() {
            checked(baseline)?;
            return err("Invalid native output snapshot");
        }
        let command = receive(stdin_fd, Duration::from_secs(5))?;
        if command.get("action").and_then(Value::as_str) != Some("apply") {
            return err("Expected display preview request");
        }
        // The expected full snapshot comes from the page, not silently refreshed here.
        safe = false;
        send(native.as_mut().unwrap().stdin.as_mut().unwrap(), &command)?;
        let result = checked(receive(native_out, Duration::from_secs(17))?)?;
        let actual: Vec<Value> = result["outputs"].as_array().cloned().unwrap_or_default();
        send(&mut stdout, &result)?;
        let end = Instant::now() + Duration::from_secs(18);
        loop {
            let command = receive(stdin_fd, end.saturating_duration_since(Instant::now()))?;
            let action = command.get("action").and_then(Value::as_str).unwrap_or_default().to_owned();
            let native_in = native.as_mut().unwrap().stdin.as_mut().unwrap();
            match action.as_str() {
                "persist" => {
                    send(native_in, &json!({"action": "check"}))?;
                    checked(receive(native_out, Duration::from_secs(12))?)?;
                    if original.is_some() || journal_path().exists() {
                        return err("Unfinished display persistence; restart the Intide session");
                    }
                    let o = fs::read(config_path()).map_err(io_err)?;
                    atomic_write_create(&journal_path(), &o).map_err(io_err)?;
                    original = Some(o);
                    persist(&actual)?;
                    send(&mut stdout, &json!({"result": "ok"}))?;
                }
                "keep" | "revert" | "check" => {
                    if action == "keep" && original.is_none() {
                        return err("Display profile has not been saved");
                    }
                    send(native_in, &json!({"action": action}))?;
                    let result = checked(receive(native_out, Duration::from_secs(12))?)?;
                    if action == "check" {
                        send(&mut stdout, &result)?;
                        continue;
                    }
                    safe = true;
                    committed = action == "keep";
                    if committed {
                        let _ = fs::remove_file(journal_path());
                    }
                    if action == "revert" {
                        if let Some(o) = original.take() {
                            atomic_write_create(&config_path(), &o).map_err(io_err)?;
                            let _ = fs::remove_file(journal_path());
                        }
                    }
                    // Resume before acknowledging; the profile daemon only sees confirmed state.
                    let c = controller.as_mut().unwrap();
                    send(c, &json!({"action": "resume"}))?;
                    checked(receive(c.as_raw_fd(), Duration::from_secs(7))?)?;
                    lease = false;
                    send(&mut stdout, &result)?;
                    return Ok(());
                }
                _ => return err("Unknown display action"),
            }
        }
    })();
    if let Err(e) = result {
        let _ = send(&mut stdout, &json!({"result": "error", "error": e.0}));
    }
    if let Some(mut n) = native {
        if !safe {
            if let Some(stdin) = n.stdin.as_mut() {
                if send(stdin, &json!({"action": "revert"})).is_ok()
                    && receive(n.stdout.as_raw_fd(), Duration::from_secs(20)).and_then(checked).is_ok()
                {
                    safe = true;
                }
            }
        }
        drop(n.stdin.take()); // Native EOF watchdog also covers worker SIGKILL.
        // Never kill a watchdog that may still be restoring outputs.
        if wait_timeout(&mut n.child, Duration::from_secs(20)) && n.child.try_wait().ok().flatten().is_some_and(|s| s.success()) {
            safe = true;
        }
    }
    if let Some(o) = original {
        if !committed {
            match atomic_write_create(&config_path(), &o) {
                Ok(()) => {
                    let _ = fs::remove_file(journal_path());
                }
                Err(_) => safe = false,
            }
        }
    }
    if lease && safe && profiles_safe {
        if let Some(c) = controller.as_mut() {
            if send(c, &json!({"action": "resume"})).is_ok() {
                let _ = receive(c.as_raw_fd(), Duration::from_secs(7)).and_then(checked);
            }
        }
    }
    drop(controller);
    drop(lock);
}

/// UI-side adapter to the independently running worker and native watchdog.
pub struct Preview {
    child: Child,
    stdin: Option<ChildStdin>,
    stdout: ChildStdout,
}

impl Preview {
    /// Start the worker (`intide-helper display-worker`).
    pub fn start() -> Result<Preview> {
        let helper = paths::helper("intide-helper", "INTIDE_HELPER");
        let mut command = Command::new(helper);
        command.arg("display-worker").stdin(Stdio::piped()).stdout(Stdio::piped());
        unsafe {
            command.pre_exec(|| {
                libc::setsid();
                Ok(())
            });
        }
        let mut child = command.spawn().map_err(|e| IpcError(format!("Cannot start display worker: {e}")))?;
        Ok(Preview { stdin: child.stdin.take(), stdout: child.stdout.take().unwrap(), child })
    }

    /// Send one command and wait for its reply (checked).
    pub fn call(&mut self, command: &Value) -> Result<Value> {
        let stdin = self.stdin.as_mut().ok_or_else(|| IpcError("Display preview closed".into()))?;
        send(stdin, command)?;
        checked(receive(self.stdout.as_raw_fd(), Duration::from_secs(22))?)
    }

    pub fn apply(&mut self, outputs: Vec<Value>, expected: Value) -> Result<Vec<Value>> {
        let reply = self.call(&json!({"action": "apply", "outputs": outputs, "expected": expected}))?;
        Ok(reply["outputs"].as_array().cloned().unwrap_or_default())
    }

    pub fn persist(&mut self) -> Result<()> {
        self.call(&json!({"action": "persist"})).map(|_| ())
    }

    pub fn keep(&mut self) -> Result<()> {
        self.call(&json!({"action": "keep"})).map(|_| ())
    }

    pub fn revert(&mut self) -> Result<()> {
        self.call(&json!({"action": "revert"})).map(|_| ())
    }

    /// Close the pipe without blocking or killing the independent rollback owner.
    pub fn close(&mut self) {
        self.stdin.take();
    }
}

impl Drop for Preview {
    fn drop(&mut self) {
        self.close();
        // Reap later if it already exited; never block the UI.
        let _ = self.child.try_wait();
        let mut buf = [0u8; 0];
        let _ = self.stdout.read(&mut buf);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn output(name: &str, enabled: bool) -> Value {
        json!({"name": name, "enabled": enabled, "modes": [{"width": 1920, "height": 1080, "refresh": 59.951, "current": true}],
               "position": {"x": 0, "y": 0}, "scale": 1.25, "transform": "90", "adaptive_sync": true, "vrr_available": true})
    }

    #[test]
    fn profile_text() {
        let (key, body) = profile(&[output("HDMI-A-1", true), output("eDP-1", false)]).unwrap();
        assert_eq!(key.len(), 24);
        assert!(body.contains("output \"HDMI-A-1\" enable mode 1920x1080@59.951Hz position 0,0 scale 1.25000000 transform 90 adaptive_sync on"));
        assert!(body.contains("output \"eDP-1\" disable"));
        assert!(profile(&[output("a b", true)]).is_err());
        assert!(profile(&[output("A", true), output("A", true)]).is_err());
        let r = request(&output("X", true)).unwrap();
        assert_eq!(r["refresh"], 59951);
        assert_eq!(r["transform"], 1);
        let mut o = output("eDP-1", true);
        o["vrr_available"] = json!(false);
        assert!(!profile(&[o]).unwrap().1.contains("adaptive_sync"));
    }

    #[test]
    fn unsafe_identifiers_and_values_fail_closed() {
        for name in ["*", "DP-1\"", "DP-1\nexec bad", "$(bad)", "DP_1", "", "DP-1\\"] {
            assert!(profile(&[output(name, true)]).is_err(), "{name:?}");
        }
        for scale in [json!(-1), json!(100), json!(null)] {
            let mut o = output("eDP-1", true);
            o["scale"] = scale;
            assert!(profile(&[o]).is_err());
        }
        let mut o = output("eDP-1", true);
        o["modes"][0]["current"] = json!(false);
        assert!(request(&o).is_err());
    }

    #[test]
    fn persistence_replaces_topology_and_recovers() {
        let dir = tempfile::tempdir().unwrap();
        // Only this test touches XDG_CONFIG_HOME in this process.
        unsafe { std::env::set_var("XDG_CONFIG_HOME", dir.path()) };
        init(false).unwrap();
        let path = config_path();
        let original = fs::read(&path).unwrap();
        let (mut first, mut dock) = (output("eDP-1", true), output("DP-1", true));
        persist(std::slice::from_ref(&first)).unwrap();
        let standalone = fs::read_to_string(&path).unwrap();
        first["enabled"] = json!(false);
        persist(&[first.clone(), dock.clone()]).unwrap();
        let text = fs::read_to_string(&path).unwrap();
        assert!(text.contains("output \"eDP-1\" disable"));
        assert!(text.starts_with(&standalone));
        dock["position"]["x"] = json!(20);
        persist(&[dock, first]).unwrap();
        let text = fs::read_to_string(&path).unwrap();
        assert_eq!(text.matches("profile intide-").count(), 2);
        assert!(text.contains("position 20,0"));
        assert!(text.as_bytes().starts_with(&original));
        // Interrupted persistence: init keeps it, recovery restores the journal.
        fs::write(journal_path(), &original).unwrap();
        init(false).unwrap();
        assert_ne!(fs::read(&path).unwrap(), original);
        init(true).unwrap();
        assert_eq!(fs::read(&path).unwrap(), original);
        assert!(!journal_path().exists());
        // Unreadable profiles are never overwritten.
        fs::write(&path, b"\xff").unwrap();
        assert!(persist(&[output("eDP-1", true)]).is_err());
        assert_eq!(fs::read(&path).unwrap(), b"\xff");
    }
}
