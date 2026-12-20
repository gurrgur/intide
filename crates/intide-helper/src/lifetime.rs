//! Keep non-systemd services owned by the compositor's session launcher.
//!
//! `supervise` runs the compositor with a private socket in its environment.
//! labwc's autostart runs `intide-session-start`, which (without systemd)
//! registers its environment through `register`; the launcher then starts the
//! fallback services in their own process group and stops that group when the
//! compositor exits.

use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::PathBuf;
use std::process::{Child, Command, ExitCode};
use std::sync::atomic::{AtomicI32, Ordering};
use std::time::Duration;

use intide_common::paths;

const SOCKET_ENV: &str = "LABWC_INTIDE_SESSION_SOCKET";

pub fn register() -> Result<(), String> {
    // A stale/missing session socket fails closed: never leave an orphan loop.
    let address = std::env::var(SOCKET_ENV).map_err(|_| format!("{SOCKET_ENV} is not set"))?;
    let mut connection = UnixStream::connect(&address).map_err(|e| e.to_string())?;
    let environment: HashMap<String, String> = std::env::vars().collect();
    let mut body = serde_json::to_vec(&environment).map_err(|e| e.to_string())?;
    body.push(b'\n');
    connection.write_all(&body).map_err(|e| e.to_string())?;
    let mut reply = [0u8; 1];
    match connection.read(&mut reply) {
        Ok(1) if reply[0] == b'1' => Ok(()),
        _ => Err("compositor session has ended".into()),
    }
}

static COMPOSITOR: AtomicI32 = AtomicI32::new(0);

extern "C" fn forward(signum: libc::c_int) {
    let pid = COMPOSITOR.load(Ordering::SeqCst);
    if pid > 0 {
        unsafe { libc::kill(pid, signum) };
    }
}

fn stop_fallback(mut process: Child) {
    // Do not poll/wait this group leader before both signals: even a zombie
    // reserves its PID, so its process-group ID cannot be reused underneath us.
    let pgid = process.id() as i32;
    unsafe { libc::killpg(pgid, libc::SIGTERM) };
    std::thread::sleep(Duration::from_millis(200));
    unsafe { libc::killpg(pgid, libc::SIGKILL) };
    let _ = process.wait();
}

fn starter() -> PathBuf {
    paths::libexec_dir().join("intide-session-start")
}

pub fn supervise(command: &[&str]) -> ExitCode {
    // Retain exited child identities even if a caller ignored SIGCHLD.
    unsafe { libc::signal(libc::SIGCHLD, libc::SIG_DFL) };
    let directory = match tempfile::Builder::new().prefix("intide-session-").tempdir() {
        Ok(d) => d,
        Err(e) => {
            eprintln!("intide-session: {e}");
            return ExitCode::FAILURE;
        }
    };
    let address = directory.path().join("lifetime");
    let server = match UnixListener::bind(&address) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("intide-session: {e}");
            return ExitCode::FAILURE;
        }
    };
    let _ = server.set_nonblocking(true);
    let mut compositor = match Command::new(command[0]).args(&command[1..]).env(SOCKET_ENV, &address).spawn() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("intide-session: cannot start {}: {e}", command[0]);
            return ExitCode::from(127);
        }
    };
    COMPOSITOR.store(compositor.id() as i32, Ordering::SeqCst);
    let mut previous = Vec::new();
    for signum in [libc::SIGTERM, libc::SIGINT, libc::SIGHUP] {
        let old = unsafe { libc::signal(signum, forward as extern "C" fn(libc::c_int) as libc::sighandler_t) };
        previous.push((signum, old));
    }
    let mut fallback: Option<Child> = None;
    let status = loop {
        if let Ok(Some(status)) = compositor.try_wait() {
            break status;
        }
        let Ok((connection, _)) = server.accept() else {
            std::thread::sleep(Duration::from_millis(100));
            continue;
        };
        // An incomplete autostart request must not stop labwc.
        let _ = connection.set_nonblocking(false);
        let _ = connection.set_read_timeout(Some(Duration::from_secs(1)));
        let mut line = Vec::new();
        let mut reader = BufReader::new(&connection).take(1024 * 1024);
        if reader.read_until(b'\n', &mut line).is_err() {
            continue;
        }
        let Ok(environment) = serde_json::from_slice::<HashMap<String, String>>(&line) else { continue };
        if matches!(compositor.try_wait(), Ok(None)) && fallback.is_none() {
            let spawned = unsafe {
                Command::new("sh")
                    .arg(starter())
                    .arg("--fallback")
                    .env_clear()
                    .envs(&environment)
                    .pre_exec(|| {
                        libc::setsid();
                        Ok(())
                    })
                    .spawn()
            };
            if let Ok(child) = spawned {
                fallback = Some(child);
                let _ = (&connection).write_all(b"1");
            }
        }
    };
    drop(server);
    if let Some(f) = fallback {
        stop_fallback(f);
    }
    for (signum, handler) in previous {
        unsafe { libc::signal(signum, handler) };
    }
    match (status.code(), status.signal()) {
        (Some(code), _) => ExitCode::from(code as u8),
        (None, Some(sig)) => ExitCode::from((128 + sig) as u8),
        _ => ExitCode::FAILURE,
    }
}
