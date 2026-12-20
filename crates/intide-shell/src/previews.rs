//! One hover preview across taskbars: a non-grabbing GTK list of the
//! hovered app's windows (labwc has no compositor-rendered previews).

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::{Rc, Weak};
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gdk, glib, pango};

use crate::surface::FlyoutManager;
use crate::tasks::TaskButton;

const SHOW_DELAY: u64 = 300;
/// With a list open, hovering another button switches to it only after this delay.
const SWITCH_DELAY: u64 = 200;
const LEAVE_GRACE: u64 = 400;

struct Row {
    row: gtk::Box,
    activate: gtk::Button,
    label: gtk::Label,
    close: gtk::Button,
}

#[derive(Default)]
struct State {
    button: Option<Rc<TaskButton>>,
    hovered: Option<Weak<TaskButton>>,
    pending: Option<Weak<TaskButton>>,
    source: Option<glib::SourceId>,
    sent: bool,
    // window list popover
    popover: Option<gtk::Popover>,
    scroll: Option<gtk::ScrolledWindow>,
    list: Option<gtk::Box>,
    rows: HashMap<String, Row>,
    leave_source: Option<glib::SourceId>,
    inside: bool,
    shown_for: Option<Weak<TaskButton>>,
}

pub struct PreviewManager {
    state: RefCell<State>,
    /// Open context popovers suppress previews.
    pub popovers: Cell<usize>,
    weak: RefCell<Weak<PreviewManager>>,
}

thread_local! {
    static INSTANCE: RefCell<Option<Rc<PreviewManager>>> = const { RefCell::new(None) };
}

fn same(a: &Option<Weak<TaskButton>>, b: &Rc<TaskButton>) -> bool {
    a.as_ref().and_then(Weak::upgrade).is_some_and(|x| Rc::ptr_eq(&x, b))
}

impl PreviewManager {
    pub fn get() -> Rc<PreviewManager> {
        if let Some(p) = INSTANCE.with(|c| c.borrow().clone()) {
            return p;
        }
        let p = Rc::new(PreviewManager { state: RefCell::new(State::default()), popovers: Cell::new(0), weak: RefCell::new(Weak::new()) });
        *p.weak.borrow_mut() = Rc::downgrade(&p);
        INSTANCE.with(|c| *c.borrow_mut() = Some(p.clone()));
        let weak = Rc::downgrade(&p);
        let weak2 = Rc::downgrade(&p);
        FlyoutManager::set_preview_hooks(
            Rc::new(move || {
                if let Some(p) = weak.upgrade() {
                    p.cancel(None);
                }
            }),
            Rc::new(move |monitor: &gdk::Monitor| {
                let Some(p) = weak2.upgrade() else { return };
                let on_monitor = p.state.borrow().button.as_ref().is_some_and(|b| b.monitor().as_ref() == Some(monitor));
                if on_monitor {
                    p.cancel(None);
                }
            }),
        );
        p
    }

    /// The manager if it was ever created (no side effects).
    pub fn instance() -> Option<Rc<PreviewManager>> {
        INSTANCE.with(|c| c.borrow().clone())
    }

    pub fn current_button(&self) -> Option<Rc<TaskButton>> {
        self.state.borrow().button.clone()
    }

    fn stop_timer(&self) {
        let mut s = self.state.borrow_mut();
        if let Some(id) = s.source.take() {
            id.remove();
        }
        s.pending = None;
    }

    fn timeout(&self, ms: u64, f: fn(&PreviewManager)) {
        let weak = self.weak.borrow().clone();
        let id = glib::timeout_add_local_once(Duration::from_millis(ms), move || {
            if let Some(p) = weak.upgrade() {
                p.state.borrow_mut().source.take();
                f(&p);
            }
        });
        self.state.borrow_mut().source = Some(id);
    }

    fn suppressed(&self) -> bool {
        FlyoutManager::current().is_some() || self.popovers.get() > 0
    }

    pub fn enter(&self, button: &Rc<TaskButton>) {
        self.stop_timer();
        if self.suppressed() {
            self.cancel(None);
            return;
        }
        let (sent, current) = {
            let s = self.state.borrow();
            (s.sent, s.button.clone())
        };
        self.state.borrow_mut().hovered = Some(Rc::downgrade(button));
        if sent && !current.as_ref().is_some_and(|c| Rc::ptr_eq(c, button)) {
            // Another app's button while a list is open: switch only if the pointer stays.
            self.state.borrow_mut().pending = Some(Rc::downgrade(button));
            self.timeout(SWITCH_DELAY, |p| {
                let (pending, hovered) = {
                    let mut s = p.state.borrow_mut();
                    (s.pending.take().and_then(|w| w.upgrade()), s.hovered.clone())
                };
                if let Some(b) = pending {
                    if same(&hovered, &b) {
                        p.enter_now(&b);
                    }
                }
            });
            return;
        }
        self.enter_now(button);
    }

    fn enter_now(&self, button: &Rc<TaskButton>) {
        if button.windows().is_empty() {
            if self.state.borrow().sent {
                self.close_list();
                self.state.borrow_mut().sent = false;
            }
            self.state.borrow_mut().button = None;
            return;
        }
        let sent = self.state.borrow().sent;
        self.state.borrow_mut().button = Some(button.clone());
        if sent {
            self.show();
        } else {
            self.timeout(SHOW_DELAY, |p| p.show());
        }
    }

    fn show(&self) {
        let Some(button) = self.state.borrow().button.clone() else { return self.cancel(None) };
        if !button.widget.is_mapped() || button.windows().is_empty() {
            self.cancel(None);
            return;
        }
        self.show_list(&button);
        self.state.borrow_mut().sent = true;
    }

    /// Re-check after the task list changed.
    pub fn reconcile(&self) {
        let (button, sent) = {
            let s = self.state.borrow();
            (s.button.clone(), s.sent)
        };
        if let (Some(b), true) = (button, sent) {
            if !b.widget.is_mapped() || b.windows().is_empty() {
                self.cancel(None);
            } else {
                self.update_list();
            }
        }
    }

    pub fn leave(&self, button: &Rc<TaskButton>) {
        let (hovered, pending, current, sent) = {
            let s = self.state.borrow();
            (s.hovered.clone(), s.pending.clone(), s.button.clone(), s.sent)
        };
        if same(&hovered, button) {
            self.state.borrow_mut().hovered = None;
        }
        if same(&pending, button) {
            // Only passed over this button: the open list stays (its grace runs).
            self.stop_timer();
            return;
        }
        if !current.as_ref().is_some_and(|c| Rc::ptr_eq(c, button)) {
            return;
        }
        if pending.is_none() {
            self.stop_timer();
        }
        if sent {
            if !self.state.borrow().inside {
                self.start_leave_grace();
            }
        } else {
            self.state.borrow_mut().button = None;
        }
    }

    /// Cancel everything, or only if `button` is the current/pending one.
    pub fn cancel(&self, button: Option<&Rc<TaskButton>>) {
        if let Some(b) = button {
            let s = self.state.borrow();
            let current = s.button.as_ref().is_some_and(|c| Rc::ptr_eq(c, b));
            if !current && !same(&s.pending, b) {
                return;
            }
        }
        self.stop_timer();
        if self.state.borrow().sent {
            self.close_list();
        }
        let mut s = self.state.borrow_mut();
        s.button = None;
        s.hovered = None;
        s.sent = false;
    }

    // ---- the window list --------------------------------------------------

    fn stop_leave(&self) {
        if let Some(id) = self.state.borrow_mut().leave_source.take() {
            id.remove();
        }
    }

    fn start_leave_grace(&self) {
        self.stop_leave();
        let weak = self.weak.borrow().clone();
        let id = glib::timeout_add_local_once(Duration::from_millis(LEAVE_GRACE), move || {
            if let Some(p) = weak.upgrade() {
                p.state.borrow_mut().leave_source.take();
                p.cancel(None);
            }
        });
        self.state.borrow_mut().leave_source = Some(id);
    }

    fn show_list(&self, button: &Rc<TaskButton>) {
        self.stop_leave();
        let same_button = same(&self.state.borrow().shown_for, button);
        if !same_button {
            self.close_list();
            let pop = gtk::Popover::builder().has_arrow(false).autohide(false).position(gtk::PositionType::Top).build();
            pop.add_css_class("intide-menu");
            pop.add_css_class("window-list");
            pop.set_offset(0, -6);
            pop.set_parent(&button.widget);
            let list = gtk::Box::new(gtk::Orientation::Vertical, 2);
            // NEVER ignores the natural width cap; EXTERNAL also hides the bar.
            let scroll = gtk::ScrolledWindow::builder()
                .hscrollbar_policy(gtk::PolicyType::External)
                .vscrollbar_policy(gtk::PolicyType::Automatic)
                .propagate_natural_width(true)
                .propagate_natural_height(true)
                .child(&list)
                .build();
            pop.set_child(Some(&scroll));
            let motion = gtk::EventControllerMotion::new();
            let weak = self.weak.borrow().clone();
            motion.connect_enter(move |_, _, _| {
                if let Some(p) = weak.upgrade() {
                    p.state.borrow_mut().inside = true;
                    p.stop_leave();
                    // Crossing a neighbour on the way to the popup must not retarget it.
                    p.stop_timer();
                }
            });
            let weak = self.weak.borrow().clone();
            motion.connect_leave(move |_| {
                if let Some(p) = weak.upgrade() {
                    p.state.borrow_mut().inside = false;
                    p.start_leave_grace();
                }
            });
            pop.add_controller(motion);
            let key = gtk::EventControllerKey::new();
            let weak = self.weak.borrow().clone();
            key.connect_key_pressed(move |_, keyval, _, _| {
                if keyval == gdk::Key::Escape {
                    if let Some(p) = weak.upgrade() {
                        p.cancel(None);
                    }
                    return glib::Propagation::Stop;
                }
                glib::Propagation::Proceed
            });
            pop.add_controller(key);
            let weak = self.weak.borrow().clone();
            pop.connect_unmap(move |pop| {
                let Some(p) = weak.upgrade() else { return };
                let current = p.state.borrow().popover.as_ref() == Some(pop);
                if current {
                    glib::idle_add_local_once(move || p.cancel(None));
                }
            });
            let mut s = self.state.borrow_mut();
            s.popover = Some(pop);
            s.scroll = Some(scroll);
            s.list = Some(list);
            s.shown_for = Some(Rc::downgrade(button));
        }
        self.update_list();
        // autohide=false makes this an ungrabbed child of the taskbar layer
        // surface: never a privileged surface above session-lock clients.
        if let Some(pop) = self.state.borrow().popover.clone() {
            pop.popup();
        }
    }

    fn action(&self, id: &str, close: bool) {
        let Some(button) = self.state.borrow().shown_for.as_ref().and_then(Weak::upgrade) else { return };
        let tracker = crate::windows::WindowTracker::get();
        // Resolve at click time: never retain a closed or old connection's handle.
        let Some(window) = tracker.window(id) else { return };
        if !button.windows().iter().any(|w| w.id == id) {
            return;
        }
        if close {
            tracker.close(&window);
        } else {
            tracker.activate(&window);
            self.cancel(None);
        }
    }

    fn update_list(&self) {
        let Some(button) = self.state.borrow().shown_for.as_ref().and_then(Weak::upgrade) else { return };
        let Some(monitor) = button.monitor() else { return self.cancel(None) };
        let parts = {
            let s = self.state.borrow();
            (s.scroll.clone(), s.list.clone(), s.popover.clone())
        };
        let (Some(scroll), Some(list), Some(pop)) = parts else { return };
        let geometry = monitor.geometry();
        // Leave room for taskbar, popup padding and shadow even on small outputs.
        let max_height = (geometry.height() - 96).max(1);
        scroll.set_max_content_height(max_height);
        scroll.set_max_content_width(340.min((geometry.width() - 96).max(1)));
        let windows = button.windows();
        let name = button.group_name();
        {
            let mut s = self.state.borrow_mut();
            let ids: Vec<String> = windows.iter().map(|w| w.id.clone()).collect();
            let stale: Vec<String> = s.rows.keys().filter(|k| !ids.contains(k)).cloned().collect();
            for id in stale {
                if let Some(r) = s.rows.remove(&id) {
                    list.remove(&r.row);
                }
            }
        }
        let mut previous: Option<gtk::Box> = None;
        for w in &windows {
            if !self.state.borrow().rows.contains_key(&w.id) {
                let row = gtk::Box::new(gtk::Orientation::Horizontal, 4);
                let activate = gtk::Button::builder().hexpand(true).build();
                activate.add_css_class("flat");
                activate.add_css_class("menu-item");
                let label = gtk::Label::builder().xalign(0.0).ellipsize(pango::EllipsizeMode::End).max_width_chars(40).build();
                activate.set_child(Some(&label));
                let weak = self.weak.borrow().clone();
                let id = w.id.clone();
                activate.connect_clicked(move |_| {
                    if let Some(p) = weak.upgrade() {
                        p.action(&id, false);
                    }
                });
                let close = gtk::Button::from_icon_name("window-close-symbolic");
                close.add_css_class("flat");
                let weak = self.weak.borrow().clone();
                let id = w.id.clone();
                close.connect_clicked(move |_| {
                    if let Some(p) = weak.upgrade() {
                        p.action(&id, true);
                    }
                });
                row.append(&activate);
                row.append(&close);
                list.append(&row);
                self.state.borrow_mut().rows.insert(w.id.clone(), Row { row, activate, label, close });
            }
            let s = self.state.borrow();
            let r = &s.rows[&w.id];
            list.reorder_child_after(&r.row, previous.as_ref());
            previous = Some(r.row.clone());
            let title = if w.title.is_empty() { name.clone() } else { w.title.clone() };
            let state = if w.minimized { "Minimized" } else if w.activated { "Active" } else { "" };
            r.label.set_text(&if state.is_empty() { title.clone() } else { format!("{title} — {state}") });
            r.activate.set_tooltip_text(Some(&title));
            r.activate.update_property(&[gtk::accessible::Property::Label(&format!(
                "Activate {title}{}",
                if state.is_empty() { String::new() } else { format!(", {state}") }
            ))]);
            r.close.set_tooltip_text(Some(&format!("Close {title}")));
            r.close.update_property(&[gtk::accessible::Property::Label(&format!("Close {title}"))]);
        }
        let (_, natural, _, _) = list.measure(gtk::Orientation::Vertical, -1);
        // AUTOMATIC includes the scrollbar's minimum height even when it is hidden.
        scroll.set_policy(gtk::PolicyType::External, if natural <= max_height { gtk::PolicyType::Never } else { gtk::PolicyType::Automatic });
        pop.present();
    }

    fn close_list(&self) {
        self.stop_leave();
        let pop = {
            let mut s = self.state.borrow_mut();
            s.shown_for = None;
            s.rows.clear();
            s.inside = false;
            s.scroll = None;
            s.list = None;
            s.popover.take()
        };
        if let Some(pop) = pop {
            pop.popdown();
            if pop.parent().is_some() {
                pop.unparent();
            }
        }
    }
}
