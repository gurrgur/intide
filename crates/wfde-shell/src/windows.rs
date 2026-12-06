//! Model of open windows, fed by labwc helper events.

use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, BTreeSet};
use std::rc::{Rc, Weak};

use gtk::glib;
use serde_json::{Value, json};
use wfde_common::ipc::Labwc;
use wfde_common::signal::Signal;

#[derive(Clone, Debug, PartialEq)]
pub struct Window {
    pub id: String,
    pub order: u64,
    pub app_id: String,
    pub title: String,
    pub minimized: bool,
    pub activated: bool,
    pub output: Option<String>,
    pub outputs: BTreeSet<String>,
    pub fullscreen: bool,
    pub focus_ts: i64,
}

fn id_of(v: &Value) -> Option<String> {
    match v.get("id")? {
        Value::String(s) => Some(s.clone()),
        other => Some(other.to_string()),
    }
}

impl Window {
    fn new(v: &Value, order: u64) -> Window {
        let mut w = Window {
            id: id_of(v).unwrap_or_default(),
            order,
            app_id: String::new(),
            title: String::new(),
            minimized: false,
            activated: false,
            output: None,
            outputs: BTreeSet::new(),
            fullscreen: false,
            focus_ts: 0,
        };
        w.update(v);
        w
    }

    fn update(&mut self, v: &Value) {
        let s = |k: &str| v.get(k).and_then(Value::as_str).unwrap_or_default().to_owned();
        let b = |k: &str| v.get(k).is_some_and(wfde_common::ipc::truthy);
        self.app_id = s("app-id");
        self.title = s("title");
        self.minimized = b("minimized");
        self.activated = b("activated");
        self.output = v.get("output-name").and_then(Value::as_str).map(str::to_owned);
        self.outputs = match v.get("output-names").and_then(Value::as_array) {
            Some(names) => names.iter().filter_map(|n| n.as_str().map(str::to_owned)).collect(),
            None => self.output.iter().cloned().collect(),
        };
        self.fullscreen = b("fullscreen");
        self.focus_ts = v.get("last-focus-timestamp").and_then(Value::as_i64).unwrap_or(0);
    }
}

/// Windows that get a taskbar button: mapped toplevels without a parent.
pub fn is_task(v: &Value) -> bool {
    let parent_none = match v.get("parent") {
        None | Some(Value::Null) => true,
        Some(p) => p.as_i64() == Some(-1),
    };
    let layer_ok = match v.get("layer") {
        None | Some(Value::Null) => true,
        Some(l) => l.as_str() == Some("workspace"),
    };
    v.get("type").and_then(Value::as_str) == Some("toplevel")
        && v.get("role").and_then(Value::as_str) == Some("toplevel")
        && v.get("mapped").is_none_or(wfde_common::ipc::truthy)
        && parent_none
        && layer_ok
}

pub struct WindowTracker {
    pub ipc: Rc<Labwc>,
    windows: RefCell<BTreeMap<String, Window>>,
    order: Cell<u64>,
    emit_source: RefCell<Option<glib::SourceId>>,
    weak: RefCell<Weak<WindowTracker>>,
    pub changed: Signal,
}

thread_local! {
    static INSTANCE: RefCell<Option<Rc<WindowTracker>>> = const { RefCell::new(None) };
}

impl WindowTracker {
    pub fn get() -> Rc<WindowTracker> {
        if let Some(t) = INSTANCE.with(|c| c.borrow().clone()) {
            return t;
        }
        let t = WindowTracker::new();
        INSTANCE.with(|c| *c.borrow_mut() = Some(t.clone()));
        t
    }

    fn new() -> Rc<WindowTracker> {
        let t = Rc::new(WindowTracker {
            ipc: Labwc::get(),
            windows: RefCell::new(BTreeMap::new()),
            order: Cell::new(0),
            emit_source: RefCell::new(None),
            weak: RefCell::new(Weak::new()),
            changed: Signal::new(),
        });
        *t.weak.borrow_mut() = Rc::downgrade(&t);
        if !t.ipc.available() {
            return t;
        }
        let weak = Rc::downgrade(&t);
        t.ipc.connect_event(move |name, msg| {
            if let Some(t) = weak.upgrade() {
                t.on_event(name, msg);
            }
        });
        let weak = Rc::downgrade(&t);
        t.ipc.connect_disconnected(move || {
            if let Some(t) = weak.upgrade() {
                t.windows.borrow_mut().clear();
                t.schedule_changed();
            }
        });
        // The watch starts with a view-mapped for every existing window.
        if let Err(e) = t.ipc.watch(None) {
            eprintln!("wfde: cannot watch compositor events: {e}");
        }
        t
    }

    fn schedule_changed(&self) {
        if self.emit_source.borrow().is_some() {
            return;
        }
        let weak = self.weak.borrow().clone();
        let id = glib::idle_add_local_once(move || {
            if let Some(t) = weak.upgrade() {
                t.emit_source.borrow_mut().take();
                t.changed.notify();
            }
        });
        *self.emit_source.borrow_mut() = Some(id);
    }

    fn on_event(&self, name: &str, msg: &Value) {
        if name == "output-layout-changed" {
            self.schedule_changed();
            return;
        }
        let Some(v) = msg.get("view").filter(|v| v.is_object()) else { return };
        let Some(vid) = id_of(v) else { return };
        let mut windows = self.windows.borrow_mut();
        if name == "view-focused" {
            for w in windows.values_mut() {
                w.activated = w.id == vid;
            }
            if is_task(v) {
                if let Some(w) = windows.get_mut(&vid) {
                    w.update(v);
                    w.activated = true;
                }
            }
            drop(windows);
            self.schedule_changed();
            return;
        }
        if name == "view-unmapped" {
            if windows.remove(&vid).is_some() {
                drop(windows);
                self.schedule_changed();
            }
            return;
        }
        if is_task(v) {
            match windows.get_mut(&vid) {
                None => {
                    if name == "view-mapped" || v.get("mapped").is_some_and(wfde_common::ipc::truthy) {
                        self.order.set(self.order.get() + 1);
                        windows.insert(vid, Window::new(v, self.order.get()));
                        drop(windows);
                        self.schedule_changed();
                    }
                }
                Some(w) => {
                    let before = w.clone();
                    w.update(v);
                    w.order = before.order;
                    if *w != before {
                        drop(windows);
                        self.schedule_changed();
                    }
                }
            }
        } else if windows.remove(&vid).is_some() {
            // e.g. became a child or changed role
            drop(windows);
            self.schedule_changed();
        }
    }

    // ---- queries -------------------------------------------------------

    pub fn windows(&self) -> Vec<Window> {
        self.windows.borrow().values().cloned().collect()
    }

    pub fn window(&self, id: &str) -> Option<Window> {
        self.windows.borrow().get(id).cloned()
    }

    pub fn on_output(&self, w: &Window, name: &str) -> bool {
        !self.ipc.supports("output-membership") || w.outputs.contains(name)
    }

    /// labwc does not expose workspace membership: every window counts.
    pub fn on_current_workspace(&self, _w: &Window) -> bool {
        true
    }

    pub fn active(&self) -> Option<Window> {
        self.windows.borrow().values().find(|w| w.activated).cloned()
    }

    // ---- actions -------------------------------------------------------

    fn act(&self, method: &str, w: &Window) {
        self.ipc.try_call(method, json!({"id": w.id}), Value::Null);
    }

    pub fn toggle(&self, w: &Window) {
        self.act("wfde/toggle", w);
    }

    pub fn activate(&self, w: &Window) {
        self.act("wfde/activate", w);
    }

    pub fn minimize(&self, w: &Window) {
        self.act("wfde/minimize", w);
    }

    pub fn close(&self, w: &Window) {
        self.act("window-rules/close-view", w);
    }
}
