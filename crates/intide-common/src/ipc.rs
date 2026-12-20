//! Client of `intide-labwc-helper`: window list, window actions and overview
//! control over labwc's native Wayland protocols.
//!
//! One helper process per client, speaking JSON lines on stdin/stdout. Requests
//! block briefly for their reply; events are read from the GLib main loop.
//! Requests are never replayed. [`Labwc::reconnect`] explicitly creates a fresh
//! helper and handshake. Window IDs belong to one helper lifetime.

use std::cell::{Cell, RefCell};
use std::collections::{HashMap, HashSet};
use std::fmt;
use std::io::{Read, Write};
use std::os::fd::AsRawFd;
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::rc::Rc;
use std::time::{Duration, Instant};

use serde_json::{Value, json};

use crate::paths;

#[derive(Debug, Clone)]
pub struct IpcError(pub String);

impl fmt::Display for IpcError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for IpcError {}

pub type Result<T> = std::result::Result<T, IpcError>;

fn err<T>(message: impl Into<String>) -> Result<T> {
    Err(IpcError(message.into()))
}

const METHODS: &[&str] = &[
    "window-rules/list-views", "intide/activate", "intide/minimize", "intide/toggle",
    "window-rules/close-view", "intide/show-desktop", "intide/overview-toggle",
];

/// Static capabilities of the labwc backend; `overview`/`taskview` are negotiated.
const CAPABILITIES: &[&str] = &["window-list", "window-actions", "output-membership", "parent-filtering", "show-desktop"];

type EventHandler = Rc<dyn Fn(&str, &Value)>;
type Handler = Rc<dyn Fn()>;

#[derive(Default)]
struct Handlers {
    event: Vec<(u64, EventHandler)>,
    disconnected: Vec<(u64, Handler)>,
    capabilities: Vec<(u64, Handler)>,
    next: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HandlerId(u64);

struct Process {
    child: Child,
    stdin: ChildStdin,
    stdout: ChildStdout,
}

#[derive(Default)]
struct State {
    process: Option<Process>,
    dead: bool,
    ready: bool,
    seq: u64,
    pending: Vec<Value>,
    replies: HashMap<u64, Value>,
    watching: bool,
    events: Option<HashSet<String>>,
    sync_seq: Option<u64>,
    known_views: HashMap<String, Value>,
    watch_generation: u64,
    overview: bool,
    overview_enabled: bool,
    resume_watch: bool,
    disconnect_notified: bool,
    buffer: Vec<u8>,
}

/// Notifications produced while reading, emitted after the state borrow ends.
enum Notice {
    Capabilities,
    Disconnected,
}

pub struct Labwc {
    state: RefCell<State>,
    handlers: RefCell<Handlers>,
    timeout: Option<Duration>,
    fd_source: RefCell<Option<glib::SourceId>>,
    idle_source: RefCell<Option<glib::SourceId>>,
    self_ref: RefCell<std::rc::Weak<Labwc>>,
    in_emit: Cell<bool>,
}

thread_local! {
    static INSTANCE: RefCell<Option<Rc<Labwc>>> = const { RefCell::new(None) };
}

impl Labwc {
    /// The shared client of this process.
    pub fn get() -> Rc<Labwc> {
        INSTANCE.with(|cell| cell.borrow_mut().get_or_insert_with(|| Labwc::new(None)).clone())
    }

    /// A separate client (own helper); `timeout` bounds each blocking wait (default 5 s).
    pub fn new(timeout: Option<Duration>) -> Rc<Labwc> {
        let labwc = Rc::new(Labwc {
            state: RefCell::new(State::default()),
            handlers: RefCell::new(Handlers::default()),
            timeout,
            fd_source: RefCell::new(None),
            idle_source: RefCell::new(None),
            self_ref: RefCell::new(std::rc::Weak::new()),
            in_emit: Cell::new(false),
        });
        *labwc.self_ref.borrow_mut() = Rc::downgrade(&labwc);
        labwc
    }

    // ---- signals -------------------------------------------------------

    fn next_id(&self) -> u64 {
        let mut h = self.handlers.borrow_mut();
        h.next += 1;
        h.next
    }

    /// `f(event_name, message)` for watched window/output events.
    pub fn connect_event<F: Fn(&str, &Value) + 'static>(&self, f: F) -> HandlerId {
        let id = self.next_id();
        self.handlers.borrow_mut().event.push((id, Rc::new(f)));
        HandlerId(id)
    }

    pub fn connect_disconnected<F: Fn() + 'static>(&self, f: F) -> HandlerId {
        let id = self.next_id();
        self.handlers.borrow_mut().disconnected.push((id, Rc::new(f)));
        HandlerId(id)
    }

    pub fn connect_capabilities_changed<F: Fn() + 'static>(&self, f: F) -> HandlerId {
        let id = self.next_id();
        self.handlers.borrow_mut().capabilities.push((id, Rc::new(f)));
        HandlerId(id)
    }

    pub fn disconnect_handler(&self, id: HandlerId) {
        let mut h = self.handlers.borrow_mut();
        h.event.retain(|(i, _)| *i != id.0);
        h.disconnected.retain(|(i, _)| *i != id.0);
        h.capabilities.retain(|(i, _)| *i != id.0);
    }

    fn emit_notices(&self, notices: Vec<Notice>) {
        for notice in notices {
            match notice {
                Notice::Capabilities => {
                    let hs: Vec<Handler> = self.handlers.borrow().capabilities.iter().map(|(_, h)| h.clone()).collect();
                    hs.iter().for_each(|h| h());
                }
                Notice::Disconnected => {
                    let hs: Vec<Handler> = self.handlers.borrow().disconnected.iter().map(|(_, h)| h.clone()).collect();
                    hs.iter().for_each(|h| h());
                }
            }
        }
    }

    // ---- capabilities --------------------------------------------------

    /// Whether a feature is available. `overview` / `taskview` start the helper
    /// and reflect the compositor's negotiated state.
    pub fn supports(&self, name: &str) -> bool {
        if name == "overview" || name == "taskview" {
            if std::env::var_os("WAYLAND_DISPLAY").is_none() || self.state.borrow().dead {
                return false;
            }
            if self.start().is_err() {
                return false;
            }
            let ready = self.ready();
            let s = self.state.borrow();
            return ready && s.overview && (name == "overview" || s.overview_enabled);
        }
        CAPABILITIES.contains(&name)
    }

    pub fn available(&self) -> bool {
        let exited = {
            let mut s = self.state.borrow_mut();
            match s.process.as_mut() {
                Some(p) => matches!(p.child.try_wait(), Ok(Some(_))),
                None => false,
            }
        };
        if exited {
            self.disconnect();
        }
        std::env::var_os("WAYLAND_DISPLAY").is_some() && !self.state.borrow().dead
    }

    pub fn ready(&self) -> bool {
        let ready = self.state.borrow().ready;
        ready && self.available()
    }

    // ---- lifecycle -----------------------------------------------------

    /// Explicit fresh handshake; no pending action or old handle survives.
    pub fn reconnect(&self) -> Result<()> {
        if !self.state.borrow().dead {
            return self.start();
        }
        let (watching, events) = {
            let mut s = self.state.borrow_mut();
            let watching = s.resume_watch;
            let events = s.events.clone();
            s.process = None;
            s.buffer.clear();
            s.replies.clear();
            s.sync_seq = None;
            s.dead = false;
            (watching, events)
        };
        self.start()?;
        if watching {
            self.watch(events.map(|e| e.into_iter().collect()))?;
            self.state.borrow_mut().pending.push(json!({"event": "output-layout-changed"}));
            self.schedule_events();
        }
        Ok(())
    }

    fn start(&self) -> Result<()> {
        {
            let s = self.state.borrow();
            if s.dead {
                return err("labwc helper disconnected; create a new backend client");
            }
            if s.process.is_some() {
                return Ok(());
            }
        }
        let helper = paths::helper("intide-labwc-helper", "INTIDE_LABWC_HELPER");
        let spawned = Command::new(&helper).stdin(Stdio::piped()).stdout(Stdio::piped()).spawn();
        let mut child = match spawned {
            Ok(c) => c,
            Err(e) => {
                self.disconnect();
                return err(format!("cannot start labwc helper: {e}"));
            }
        };
        let stdin = child.stdin.take().expect("piped");
        let stdout = child.stdout.take().expect("piped");
        set_nonblocking(stdout.as_raw_fd());
        let fd = stdout.as_raw_fd();
        self.state.borrow_mut().process = Some(Process { child, stdin, stdout });
        if let Err(e) = self.wait(|s| s.ready) {
            self.disconnect();
            return err(format!("cannot start labwc helper: {e}"));
        }
        let weak = self.self_ref.borrow().clone();
        let source = glib_unix::unix_fd_add_local(
            fd,
            glib::IOCondition::IN | glib::IOCondition::HUP | glib::IOCondition::ERR,
            move |_, _| {
                let Some(labwc) = weak.upgrade() else { return glib::ControlFlow::Break };
                if let Err(e) = labwc.read_lines() {
                    eprintln!("intide: labwc event connection failed: {e}");
                    labwc.fd_source.borrow_mut().take();
                    labwc.disconnect();
                    return glib::ControlFlow::Break;
                }
                if labwc.state.borrow().dead {
                    labwc.fd_source.borrow_mut().take();
                    glib::ControlFlow::Break
                } else {
                    glib::ControlFlow::Continue
                }
            },
        );
        *self.fd_source.borrow_mut() = Some(source);
        Ok(())
    }

    fn disconnect(&self) {
        let notify = {
            let mut s = self.state.borrow_mut();
            if s.dead {
                return;
            }
            s.dead = true;
            s.ready = false;
            s.overview = false;
            s.overview_enabled = false;
            let resume = s.resume_watch || s.watching;
            s.resume_watch = false;
            s.watching = false;
            s.watch_generation += 1;
            s.pending.clear();
            s.resume_watch = resume;
            s.known_views.clear();
            if let Some(mut p) = s.process.take() {
                drop(p.stdin);
                if matches!(p.child.try_wait(), Ok(None)) {
                    unsafe { libc::kill(p.child.id() as i32, libc::SIGTERM) };
                }
                let deadline = Instant::now() + Duration::from_secs(1);
                loop {
                    match p.child.try_wait() {
                        Ok(Some(_)) | Err(_) => break,
                        Ok(None) if Instant::now() < deadline => std::thread::sleep(Duration::from_millis(10)),
                        Ok(None) => {
                            let _ = p.child.kill();
                            let _ = p.child.wait();
                            break;
                        }
                    }
                }
            }
            let notify = !s.disconnect_notified;
            s.disconnect_notified = true;
            notify
        };
        if let Some(id) = self.fd_source.borrow_mut().take() {
            id.remove();
        }
        if let Some(id) = self.idle_source.borrow_mut().take() {
            id.remove();
        }
        if notify {
            self.emit_notices(vec![Notice::Capabilities, Notice::Disconnected]);
        }
    }

    pub fn close(&self) {
        self.disconnect();
    }

    // ---- reading -------------------------------------------------------

    fn read_lines(&self) -> Result<()> {
        let mut notices = Vec::new();
        let result = self.read_lines_inner(&mut notices);
        let dead = matches!(&result, Err(_)) && self.state.borrow().process.is_some();
        self.emit_notices(notices);
        if dead {
            self.disconnect();
        }
        if result.is_ok() {
            self.schedule_events();
        }
        result
    }

    fn read_lines_inner(&self, notices: &mut Vec<Notice>) -> Result<()> {
        let mut s = self.state.borrow_mut();
        let mut chunk = [0u8; 65536];
        let n = match s.process.as_mut() {
            Some(p) => match p.stdout.read(&mut chunk) {
                Ok(n) => n,
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => return Ok(()),
                Err(e) => return err(format!("labwc helper read failed: {e}")),
            },
            None => return err("labwc helper disconnected"),
        };
        if n == 0 {
            return err("labwc helper disconnected");
        }
        s.buffer.extend_from_slice(&chunk[..n]);
        while let Some(pos) = s.buffer.iter().position(|&b| b == b'\n') {
            let line: Vec<u8> = s.buffer.drain(..=pos).collect();
            let msg: Value = match serde_json::from_slice(&line[..line.len() - 1]) {
                Ok(v @ Value::Object(_)) => v,
                _ => return err("invalid labwc helper reply"),
            };
            let event = msg.get("event").and_then(Value::as_str);
            if event == Some("disconnected") {
                return err("Wayland compositor disconnected");
            }
            if event == Some("capabilities-changed") {
                s.overview = msg.get("overview") == Some(&Value::Bool(true));
                s.overview_enabled = msg.get("overview-enabled") == Some(&Value::Bool(true));
                notices.push(Notice::Capabilities);
            } else if msg.get("ready").is_some_and(truthy) {
                s.ready = true;
                s.disconnect_notified = false;
                notices.push(Notice::Capabilities);
            } else if let Some(seq) = msg.get("seq").and_then(Value::as_u64) {
                if Some(seq) == s.sync_seq && msg.get("error").is_none() {
                    // The reply is an ordering barrier: discard older events,
                    // reconcile the snapshot, retain events after the reply.
                    let current: Vec<Value> = msg.get("result").and_then(Value::as_array).cloned().unwrap_or_default();
                    let ids: HashSet<String> = current.iter().filter_map(view_id).collect();
                    let mut pending: Vec<Value> = s
                        .known_views
                        .iter()
                        .filter(|(id, _)| !ids.contains(*id))
                        .map(|(_, v)| json!({"event": "view-unmapped", "view": v}))
                        .collect();
                    pending.extend(current.into_iter().map(|v| json!({"event": "view-mapped", "view": v})));
                    s.pending = pending;
                    s.sync_seq = None;
                }
                s.replies.insert(seq, msg);
            } else if event.is_some() && s.watching && s.sync_seq.is_none() {
                s.pending.push(msg);
            }
        }
        if s.buffer.len() > 8 * 1024 * 1024 {
            return err("labwc helper reply too large");
        }
        Ok(())
    }

    fn wait(&self, predicate: impl Fn(&State) -> bool) -> Result<()> {
        let deadline = Instant::now() + self.timeout.unwrap_or(Duration::from_secs(5));
        while !predicate(&self.state.borrow()) {
            let remaining = deadline.saturating_duration_since(Instant::now());
            let fd = match self.state.borrow().process.as_ref() {
                Some(p) => p.stdout.as_raw_fd(),
                None => return err("labwc helper disconnected"),
            };
            if remaining.is_zero() || !poll_readable(fd, remaining) {
                self.disconnect();
                return err("labwc helper timed out (request not replayed)");
            }
            self.read_lines()?;
        }
        Ok(())
    }

    // ---- requests ------------------------------------------------------

    /// Call a helper method and return its result. Never replayed.
    pub fn call(&self, method: &str, data: Value) -> Result<Value> {
        if method == "window-rules/list-outputs" {
            if self.state.borrow().dead {
                return err("labwc helper disconnected");
            }
            return list_outputs();
        }
        if !METHODS.contains(&method) {
            return err(format!("labwc does not support {method}"));
        }
        self.start()?;
        let seq = {
            let mut s = self.state.borrow_mut();
            s.seq += 1;
            s.seq
        };
        let data = if data.is_null() { json!({}) } else { data };
        let mut body = serde_json::to_vec(&json!({"seq": seq, "method": method, "data": data})).unwrap();
        body.push(b'\n');
        if body.len() > 65535 {
            return err("labwc request too large");
        }
        let written = match self.state.borrow_mut().process.as_mut() {
            Some(p) => p.stdin.write_all(&body).and_then(|_| p.stdin.flush()),
            None => return err("labwc helper disconnected"),
        };
        if let Err(e) = written {
            self.disconnect();
            return err(format!("labwc helper write failed: {e}"));
        }
        self.wait(|s| s.replies.contains_key(&seq))?;
        let reply = self.state.borrow_mut().replies.remove(&seq).unwrap_or_default();
        if let Some(error) = reply.get("error") {
            return err(error.as_str().map(str::to_owned).unwrap_or_else(|| error.to_string()));
        }
        let result = reply.get("result").cloned().unwrap_or(Value::Null);
        if method == "window-rules/list-views" {
            let views = result.as_array().cloned().unwrap_or_default();
            self.state.borrow_mut().known_views =
                views.into_iter().filter_map(|v| Some((view_id(&v)?, v))).collect();
        }
        Ok(result)
    }

    /// [`Labwc::call`] that logs failures and returns `default`.
    pub fn try_call(&self, method: &str, data: Value, default: Value) -> Value {
        self.call(method, data).unwrap_or_else(|e| {
            eprintln!("intide: ipc {method} failed: {e}");
            default
        })
    }

    pub fn list_views(&self) -> Vec<Value> {
        self.try_call("window-rules/list-views", Value::Null, json!([])).as_array().cloned().unwrap_or_default()
    }

    pub fn list_outputs(&self) -> Vec<Value> {
        self.try_call("window-rules/list-outputs", Value::Null, json!([])).as_array().cloned().unwrap_or_default()
    }

    // ---- events --------------------------------------------------------

    /// Receive events (all when `events` is `None`) on the main loop, starting
    /// with a `view-mapped` for every existing window.
    pub fn watch(&self, events: Option<Vec<String>>) -> Result<()> {
        if self.state.borrow().watching {
            return Ok(());
        }
        self.start()?;
        {
            let mut s = self.state.borrow_mut();
            s.events = events.map(|e| e.into_iter().collect());
            s.watching = true;
            s.resume_watch = true;
            s.watch_generation += 1;
            s.sync_seq = Some(s.seq + 1);
        }
        let result = self.call("window-rules/list-views", Value::Null);
        self.state.borrow_mut().sync_seq = None;
        if let Err(e) = result {
            let resume = self.state.borrow().resume_watch;
            self.unwatch();
            // A failed connection during the snapshot must not turn a requested
            // subscription into an explicit unwatch. Retry on the next handshake.
            if self.state.borrow().dead {
                self.state.borrow_mut().resume_watch = resume;
            }
            return Err(e);
        }
        self.schedule_events();
        Ok(())
    }

    pub fn unwatch(&self) {
        {
            let mut s = self.state.borrow_mut();
            s.resume_watch = false;
            s.watching = false;
            s.watch_generation += 1;
            s.pending.clear();
        }
        if let Some(id) = self.idle_source.borrow_mut().take() {
            id.remove();
        }
    }

    fn schedule_events(&self) {
        let wanted = {
            let s = self.state.borrow();
            s.watching && !s.pending.is_empty()
        };
        if !wanted || self.idle_source.borrow().is_some() {
            return;
        }
        let weak = self.self_ref.borrow().clone();
        let id = glib::idle_add_local_once(move || {
            if let Some(labwc) = weak.upgrade() {
                labwc.idle_source.borrow_mut().take();
                labwc.emit_pending();
            }
        });
        *self.idle_source.borrow_mut() = Some(id);
    }

    fn emit_pending(&self) {
        if self.in_emit.replace(true) {
            return;
        }
        let (pending, generation) = {
            let mut s = self.state.borrow_mut();
            (std::mem::take(&mut s.pending), s.watch_generation)
        };
        for msg in pending {
            let (name, wanted) = {
                let mut s = self.state.borrow_mut();
                if s.dead || !s.watching || generation != s.watch_generation {
                    break;
                }
                let name = msg.get("event").and_then(Value::as_str).unwrap_or_default().to_owned();
                if let Some(view) = msg.get("view") {
                    if let Some(id) = view_id(view) {
                        if name == "view-unmapped" {
                            s.known_views.remove(&id);
                        } else {
                            s.known_views.insert(id, view.clone());
                        }
                    }
                }
                let wanted = s.events.as_ref().is_none_or(|e| e.contains(&name));
                (name, wanted)
            };
            if wanted {
                let hs: Vec<EventHandler> = self.handlers.borrow().event.iter().map(|(_, h)| h.clone()).collect();
                for h in hs {
                    h(&name, &msg);
                }
            }
        }
        self.in_emit.set(false);
        self.schedule_events();
    }
}

/// Python truthiness of a JSON value.
pub fn truthy(v: &Value) -> bool {
    match v {
        Value::Null => false,
        Value::Bool(b) => *b,
        Value::Number(n) => n.as_f64().is_some_and(|f| f != 0.0),
        Value::String(s) => !s.is_empty(),
        Value::Array(a) => !a.is_empty(),
        Value::Object(o) => !o.is_empty(),
    }
}

fn view_id(view: &Value) -> Option<String> {
    match view.get("id")? {
        Value::String(s) => Some(s.clone()),
        other => Some(other.to_string()),
    }
}

/// Outputs as reported by `wlr-randr --json`.
pub fn list_outputs() -> Result<Value> {
    let output = Command::new("wlr-randr")
        .arg("--json")
        .stdin(Stdio::null())
        .output()
        .map_err(|e| IpcError(format!("cannot enumerate labwc outputs: {e}")))?;
    if !output.status.success() {
        return err(format!("cannot enumerate labwc outputs: wlr-randr exited with {}", output.status));
    }
    match serde_json::from_slice::<Value>(&output.stdout) {
        Ok(v @ Value::Array(_)) => Ok(v),
        Ok(_) => err("cannot enumerate labwc outputs: expected output list"),
        Err(e) => err(format!("cannot enumerate labwc outputs: {e}")),
    }
}

fn set_nonblocking(fd: i32) {
    unsafe {
        let flags = libc::fcntl(fd, libc::F_GETFL);
        libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK);
    }
}

/// Wait up to `timeout` for `fd` to become readable (or hang up).
pub fn poll_readable(fd: i32, timeout: Duration) -> bool {
    let mut pfd = libc::pollfd { fd, events: libc::POLLIN, revents: 0 };
    let ms = timeout.as_millis().min(i32::MAX as u128) as i32;
    loop {
        let r = unsafe { libc::poll(&mut pfd, 1, ms) };
        if r < 0 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
            continue;
        }
        return r > 0;
    }
}
