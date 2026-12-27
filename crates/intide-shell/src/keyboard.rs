//! Touch keyboard: a laptop layout docked at the bottom of a display.
//!
//! Keys go to the focused app as key presses through virtual-keyboard-v1 on a
//! second Wayland connection, with the compositor's own keymap, so shortcuts,
//! F keys and layouts behave like the built-in keyboard. Labels come from the
//! same keymap (GDK). Modifiers are sticky: tapped, they stay down until the
//! next key. Holding a key repeats it: the app sees it held.
//!
//! labwc-intide's intide-osk-v1 says when a tap (finger or pen) focused a text
//! field, and when that field lost focus: the keyboard then shows and hides
//! by itself, unless it was opened by hand.

use std::cell::{Cell, RefCell};
use std::fs::File;
use std::os::fd::{AsFd, AsRawFd};
use std::os::unix::fs::FileExt;
use std::rc::{Rc, Weak};

use gtk::prelude::*;
use gtk::{gdk, glib};
use gtk4_layer_shell::{Edge, KeyboardMode, Layer, LayerShell};
use wayland_client::globals::{GlobalListContents, registry_queue_init};
use wayland_client::protocol::{wl_keyboard, wl_registry, wl_seat};
use wayland_client::{Connection, Dispatch, EventQueue, QueueHandle, WEnum};
use wayland_protocols_misc::zwp_virtual_keyboard_v1::client::{
    zwp_virtual_keyboard_manager_v1::ZwpVirtualKeyboardManagerV1, zwp_virtual_keyboard_v1::ZwpVirtualKeyboardV1,
};
use intide_common::config::Config;
use intide_common::labwc_config::LabwcConfig;

use crate::surface::{Exclusive, LayerOptions, layer_window};

#[allow(non_upper_case_globals, non_camel_case_types, unused_imports, clippy::all)]
mod protocol {
    use wayland_client;
    pub mod __interfaces {
        use wayland_client::backend as wayland_backend;
        wayland_scanner::generate_interfaces!("../../labwc/protocols/intide-osk-v1.xml");
    }
    use self::__interfaces::*;
    wayland_scanner::generate_client_code!("../../labwc/protocols/intide-osk-v1.xml");
}
use protocol::intide_osk_v1::{self, IntideOskV1};

/// What labwc asks of the keyboard (intide-osk-v1).
enum Request {
    /// A tap focused a text field on this output.
    Show(String),
    /// That text field lost focus.
    Hide,
}

/// A hidden field's keyboard waits this long for the next field, so moving
/// between fields does not flicker.
const HIDE_DELAY: std::time::Duration = std::time::Duration::from_millis(300);

// Linux input event codes (linux/input-event-codes.h).
const ESC: u32 = 1;
const BACKSPACE: u32 = 14;
const TAB: u32 = 15;
const ENTER: u32 = 28;
const LEFTCTRL: u32 = 29;
const LEFTSHIFT: u32 = 42;
const BACKSLASH: u32 = 43;
const RIGHTSHIFT: u32 = 54;
const LEFTALT: u32 = 56;
const SPACE: u32 = 57;
const CAPSLOCK: u32 = 58;
const KEY_102ND: u32 = 86;
const RIGHTCTRL: u32 = 97;
const RIGHTALT: u32 = 100;
const UP: u32 = 103;
const LEFT: u32 = 105;
const RIGHT: u32 = 106;
const DOWN: u32 = 108;
const DELETE: u32 = 111;
const LEFTMETA: u32 = 125;
/// Not a key: hides the keyboard.
const HIDE: u32 = 0;

const MODIFIERS: [u32; 7] = [LEFTSHIFT, RIGHTSHIFT, LEFTCTRL, RIGHTCTRL, LEFTALT, RIGHTALT, LEFTMETA];
// xkb's real modifier masks: virtual keyboards send their modifier state
// themselves, the compositor does not derive it from their keys.
const SHIFT_MASK: u32 = 1;
const LOCK_MASK: u32 = 2;
const CONTROL_MASK: u32 = 4;
const MOD1_MASK: u32 = 8; // Alt
const MOD4_MASK: u32 = 64; // Super
const MOD5_MASK: u32 = 128; // AltGr (ISO_Level3_Shift)

/// The modifier mask of held modifier keys; Right Alt is AltGr or Alt by layout.
fn modifier_mask(held: &[u32], altgr: bool) -> u32 {
    held.iter().fold(0, |mask, code| mask | match *code {
        LEFTSHIFT | RIGHTSHIFT => SHIFT_MASK,
        LEFTCTRL | RIGHTCTRL => CONTROL_MASK,
        LEFTALT => MOD1_MASK,
        RIGHTALT if altgr => MOD5_MASK,
        RIGHTALT => MOD1_MASK,
        LEFTMETA => MOD4_MASK,
        _ => 0,
    })
}

/// Grid columns per row: a row is 15 key widths of 4 columns.
const COLUMNS: i32 = 60;

/// One key: Linux key code, width in grid columns, fixed label (None: from
/// the keymap) and height in rows.
#[derive(Clone, Copy, Debug)]
struct Key {
    code: u32,
    cols: i32,
    label: Option<&'static str>,
    rows: i32,
}

const fn k(code: u32) -> Key {
    Key { code, cols: 4, label: None, rows: 1 }
}

const fn f(code: u32, cols: i32, label: &'static str) -> Key {
    Key { code, cols, label: Some(label), rows: 1 }
}

/// Keys whose labels come from the keymap, by row: ` 1 … =, q … ], a … ', z … /.
const NUMBERS: [u32; 13] = [41, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13];
const TOP: [u32; 12] = [16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27];
const HOME: [u32; 11] = [30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40];
const BOTTOM: [u32; 10] = [44, 45, 46, 47, 48, 49, 50, 51, 52, 53];

/// A laptop keyboard: ANSI (one-row Enter) or ISO (tall Enter, extra key
/// left of Z). Every row fills `COLUMNS`; ISO's Enter spans two rows.
fn layout(iso: bool) -> Vec<Vec<Key>> {
    let mut function = vec![f(ESC, 4, "Esc")];
    let names = ["F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"];
    for (code, name) in [59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88].into_iter().zip(names) {
        function.push(f(code, 4, name));
    }
    function.push(f(DELETE, 8, "Del"));
    let mut numbers: Vec<Key> = NUMBERS.iter().map(|c| k(*c)).collect();
    numbers.push(f(BACKSPACE, 8, "⌫"));
    let mut top = vec![f(TAB, if iso { 7 } else { 6 }, "Tab")];
    top.extend(TOP.iter().map(|c| k(*c)));
    let mut home = vec![f(CAPSLOCK, 7, "Caps")];
    home.extend(HOME.iter().map(|c| k(*c)));
    if iso {
        top.push(Key { code: ENTER, cols: 5, label: Some("Enter"), rows: 2 });
        home.push(k(BACKSLASH));
    } else {
        top.push(Key { cols: 6, ..k(BACKSLASH) });
        home.push(f(ENTER, 9, "Enter"));
    }
    let mut bottom = if iso { vec![f(LEFTSHIFT, 5, "Shift"), k(KEY_102ND)] } else { vec![f(LEFTSHIFT, 9, "Shift")] };
    bottom.extend(BOTTOM.iter().map(|c| k(*c)));
    bottom.push(f(RIGHTSHIFT, 11, "Shift"));
    let space = vec![
        f(LEFTCTRL, 5, "Ctrl"), f(LEFTMETA, 4, "Win"), f(LEFTALT, 5, "Alt"), f(SPACE, 16, ""),
        f(RIGHTALT, 5, "AltGr"), f(RIGHTCTRL, 5, "Ctrl"), f(HIDE, 4, "⌨"),
        f(LEFT, 4, "←"), f(UP, 4, "↑"), f(DOWN, 4, "↓"), f(RIGHT, 4, "→"),
    ];
    vec![function, numbers, top, home, bottom, space]
}

/// Whether the active layout is drawn with ISO keys; these use ANSI keyboards.
fn is_iso(layout: &str) -> bool {
    let name = layout.split('(').next().unwrap_or_default().trim();
    !matches!(name, "" | "us" | "kr" | "th" | "jp" | "cn" | "tw")
}

/// A label for a keyval: its character, or a readable form of dead keys.
fn keyval_label(key: gdk::Key) -> String {
    if let Some(c) = key.to_unicode().filter(|c| !c.is_control()) {
        return c.to_string();
    }
    let name = key.name().map(|n| n.to_string()).unwrap_or_default();
    match name.strip_prefix("dead_").unwrap_or(&name) {
        "grave" => "`".into(),
        "acute" => "´".into(),
        "circumflex" => "^".into(),
        "tilde" => "~".into(),
        "diaeresis" => "¨".into(),
        "cedilla" => "¸".into(),
        "abovering" => "°".into(),
        "caron" => "ˇ".into(),
        other => other.into(),
    }
}

// ---- virtual keyboard ----------------------------------------------------------

#[derive(Default)]
struct State {
    vk: Option<ZwpVirtualKeyboardV1>,
    /// The keymap last uploaded to the virtual keyboard.
    keymap: Vec<u8>,
    /// Layout group of the hardware keyboards (the compositor broadcasts their modifiers).
    group: u32,
    changed: bool,
    requests: Vec<Request>,
}

impl Dispatch<IntideOskV1, ()> for State {
    fn event(state: &mut Self, _: &IntideOskV1, event: intide_osk_v1::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        state.requests.push(match event {
            intide_osk_v1::Event::Show { output } => Request::Show(output),
            intide_osk_v1::Event::Hide => Request::Hide,
        });
    }
}

impl Dispatch<wl_registry::WlRegistry, GlobalListContents> for State {
    fn event(_: &mut Self, _: &wl_registry::WlRegistry, _: wl_registry::Event, _: &GlobalListContents, _: &Connection, _: &QueueHandle<Self>) {}
}

impl Dispatch<wl_seat::WlSeat, ()> for State {
    fn event(_: &mut Self, _: &wl_seat::WlSeat, _: wl_seat::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {}
}

impl Dispatch<ZwpVirtualKeyboardManagerV1, ()> for State {
    fn event(_: &mut Self, _: &ZwpVirtualKeyboardManagerV1, _: <ZwpVirtualKeyboardManagerV1 as wayland_client::Proxy>::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {}
}

impl Dispatch<ZwpVirtualKeyboardV1, ()> for State {
    fn event(_: &mut Self, _: &ZwpVirtualKeyboardV1, _: <ZwpVirtualKeyboardV1 as wayland_client::Proxy>::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {}
}

impl Dispatch<wl_keyboard::WlKeyboard, ()> for State {
    fn event(state: &mut Self, _: &wl_keyboard::WlKeyboard, event: wl_keyboard::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        match event {
            wl_keyboard::Event::Keymap { format: WEnum::Value(wl_keyboard::KeymapFormat::XkbV1), fd, size } => {
                let file = File::from(fd);
                let mut text = vec![0; size as usize];
                // Our own keys make the virtual keyboard the seat's, which sends its keymap back.
                if file.read_exact_at(&mut text, 0).is_err() || text == state.keymap {
                    return;
                }
                if let Some(vk) = &state.vk {
                    vk.keymap(wl_keyboard::KeymapFormat::XkbV1.into(), file.as_fd(), size);
                    state.keymap = text;
                    state.changed = true;
                }
            }
            wl_keyboard::Event::Modifiers { group, .. } if group != state.group => {
                state.group = group;
                state.changed = true;
            }
            _ => {}
        }
    }
}

/// virtual-keyboard-v1 on its own Wayland connection, read from the GLib main loop.
struct VirtualKeyboard {
    conn: Connection,
    queue: RefCell<EventQueue<State>>,
    state: RefCell<State>,
    /// Keys we hold down, to release them all when hiding.
    down: RefCell<Vec<u32>>,
    /// Modifier mask of the held modifier keys.
    depressed: Cell<u32>,
    caps: Cell<bool>,
    /// (depressed, locked, group) last sent.
    sent: Cell<Option<(u32, u32, u32)>>,
    on_change: RefCell<Option<Box<dyn Fn()>>>,
    on_request: RefCell<Option<Box<dyn Fn(Request)>>>,
    /// labwc-intide's intide-osk-v1, if it has it.
    _osk: Option<IntideOskV1>,
}

impl VirtualKeyboard {
    fn connect() -> Result<Rc<VirtualKeyboard>, String> {
        let conn = Connection::connect_to_env().map_err(|e| e.to_string())?;
        let (globals, mut queue) = registry_queue_init::<State>(&conn).map_err(|e| e.to_string())?;
        let qh = queue.handle();
        let seat: wl_seat::WlSeat = globals.bind(&qh, 1..=7, ()).map_err(|e| e.to_string())?;
        let manager: ZwpVirtualKeyboardManagerV1 = globals.bind(&qh, 1..=1, ()).map_err(|e| e.to_string())?;
        let mut state = State { vk: Some(manager.create_virtual_keyboard(&seat, &qh, ())), ..Default::default() };
        seat.get_keyboard(&qh, ());
        let osk = globals.bind::<IntideOskV1, _, _>(&qh, 1..=1, ()).ok();
        // The keymap arrives now if the seat has a keyboard (labwc sets one on any focus).
        queue.roundtrip(&mut state).map_err(|e| e.to_string())?;
        let vk = Rc::new(VirtualKeyboard {
            conn,
            queue: RefCell::new(queue),
            state: RefCell::new(state),
            down: RefCell::new(Vec::new()),
            depressed: Cell::new(0),
            caps: Cell::new(false),
            sent: Cell::new(None),
            on_change: RefCell::new(None),
            on_request: RefCell::new(None),
            _osk: osk,
        });
        let weak = Rc::downgrade(&vk);
        let fd = vk.conn.backend().poll_fd().as_raw_fd();
        glib_unix::unix_fd_add_local(fd, glib::IOCondition::IN | glib::IOCondition::ERR | glib::IOCondition::HUP, move |_, _| {
            weak.upgrade().map_or(glib::ControlFlow::Break, |vk| vk.read())
        });
        Ok(vk)
    }

    fn read(&self) -> glib::ControlFlow {
        let (changed, requests) = {
            let mut queue = self.queue.borrow_mut();
            let mut state = self.state.borrow_mut();
            if let Some(guard) = queue.prepare_read()
                && let Err(e) = guard.read()
                && !matches!(&e, wayland_client::backend::WaylandError::Io(io) if io.kind() == std::io::ErrorKind::WouldBlock)
            {
                eprintln!("intide: touch keyboard: {e}");
                return glib::ControlFlow::Break;
            }
            if let Err(e) = queue.dispatch_pending(&mut state) {
                eprintln!("intide: touch keyboard: {e}");
                return glib::ControlFlow::Break;
            }
            (std::mem::take(&mut state.changed), std::mem::take(&mut state.requests))
        };
        if changed && let Some(f) = self.on_change.borrow().as_ref() {
            f();
        }
        if let Some(f) = self.on_request.borrow().as_ref() {
            for request in requests {
                f(request);
            }
        }
        glib::ControlFlow::Continue
    }

    fn group(&self) -> u32 {
        self.state.borrow().group
    }

    /// Send the modifier state if it changed; the group follows the hardware keyboards.
    fn sync_modifiers(&self, state: &State, vk: &ZwpVirtualKeyboardV1) {
        let mods = (self.depressed.get(), if self.caps.get() { LOCK_MASK } else { 0 }, state.group);
        if self.sent.get() != Some(mods) {
            vk.modifiers(mods.0, 0, mods.1, mods.2);
            self.sent.set(Some(mods));
        }
    }

    fn key(&self, code: u32, pressed: bool) {
        let state = self.state.borrow();
        let Some(vk) = state.vk.as_ref().filter(|_| !state.keymap.is_empty()) else { return };
        let mut down = self.down.borrow_mut();
        if pressed {
            down.push(code);
        } else if let Some(i) = down.iter().position(|c| *c == code) {
            down.remove(i);
        } else {
            return;
        }
        self.sync_modifiers(&state, vk);
        let time = (glib::monotonic_time() / 1000) as u32;
        vk.key(time, code, if pressed { 1 } else { 0 });
        if code == CAPSLOCK && !pressed {
            self.caps.set(!self.caps.get());
            self.sync_modifiers(&state, vk);
        }
        let _ = self.conn.flush();
    }

    /// Hold the modifiers of `mask`, after their keys went down or up.
    fn set_depressed(&self, mask: u32) {
        self.depressed.set(mask);
        let state = self.state.borrow();
        if let Some(vk) = state.vk.as_ref().filter(|_| !state.keymap.is_empty()) {
            self.sync_modifiers(&state, vk);
            let _ = self.conn.flush();
        }
    }

    fn release_all(&self) {
        let down: Vec<u32> = self.down.borrow().clone();
        for code in down.into_iter().rev() {
            self.key(code, false);
        }
        self.set_depressed(0);
    }
}

// ---- the keyboard window ----------------------------------------------------------

struct KeyWidget {
    key: Key,
    label: gtk::Label,
}

pub struct TouchKeyboard {
    window: gtk::Window,
    clamp: adw::Clamp,
    vk: Rc<VirtualKeyboard>,
    keys: RefCell<Vec<KeyWidget>>,
    /// Modifiers tapped and held until the next key.
    latched: RefCell<Vec<u32>>,
    iso: Cell<Option<bool>>,
    /// Right Alt is AltGr (ISO_Level3_Shift) in the active layout.
    altgr: Cell<bool>,
    key_height: Cell<i32>,
    invalidate: RefCell<Option<(gdk::Monitor, glib::SignalHandlerId)>>,
    /// Shown by a tap on a text field, so it hides when the field loses focus.
    auto_shown: Cell<bool>,
    hide_timer: RefCell<Option<glib::SourceId>>,
}

impl TouchKeyboard {
    pub fn new(app: &adw::Application) -> Option<Rc<TouchKeyboard>> {
        let vk = match VirtualKeyboard::connect() {
            Ok(vk) => vk,
            Err(e) => {
                eprintln!("intide: touch keyboard unavailable: {e}");
                return None;
            }
        };
        let window = gtk::Window::builder().application(app).build();
        layer_window(&window, LayerOptions {
            layer: Layer::Top,
            anchors: &[Edge::Bottom, Edge::Left, Edge::Right],
            namespace: "intide-touch-keyboard",
            keyboard: KeyboardMode::None,
            exclusive: Exclusive::Auto,
            ..Default::default()
        });
        window.add_css_class("touch-keyboard-window");
        let clamp = adw::Clamp::builder().maximum_size(1200).tightening_threshold(1200).build();
        clamp.add_css_class("touch-keyboard");
        window.set_child(Some(&clamp));
        let kb = Rc::new(TouchKeyboard {
            window,
            clamp,
            vk,
            keys: RefCell::new(Vec::new()),
            latched: RefCell::new(Vec::new()),
            iso: Cell::new(None),
            altgr: Cell::new(false),
            key_height: Cell::new(44),
            invalidate: RefCell::new(None),
            auto_shown: Cell::new(false),
            hide_timer: RefCell::new(None),
        });
        let weak = Rc::downgrade(&kb);
        *kb.vk.on_change.borrow_mut() = Some(Box::new(move || {
            if let Some(kb) = weak.upgrade() {
                kb.rebuild();
            }
        }));
        let weak = Rc::downgrade(&kb);
        *kb.vk.on_request.borrow_mut() = Some(Box::new(move |request| {
            if let Some(kb) = weak.upgrade() {
                match request {
                    Request::Show(output) => kb.show_for_tap(&output),
                    Request::Hide => kb.hide_after_tap(),
                }
            }
        }));
        Some(kb)
    }

    pub fn is_visible(&self) -> bool {
        self.window.is_visible()
    }

    /// A tap focused a text field on `output`.
    fn show_for_tap(self: &Rc<Self>, output: &str) {
        self.cancel_hide();
        if !Config::get().bool("touch_keyboard.show_on_tap") || (self.is_visible() && !self.auto_shown.get()) {
            return;
        }
        let monitors = WidgetExt::display(&self.window).monitors();
        let monitor = (0..monitors.n_items())
            .filter_map(|i| monitors.item(i).and_downcast::<gdk::Monitor>())
            .find(|m| m.connector().is_some_and(|c| c == output));
        if let Some(monitor) = monitor {
            self.show(&monitor);
            self.auto_shown.set(true);
        }
    }

    /// The tapped text field lost focus: hide, unless another one takes it.
    fn hide_after_tap(self: &Rc<Self>) {
        if !self.auto_shown.get() || !self.is_visible() {
            return;
        }
        self.cancel_hide();
        let weak = Rc::downgrade(self);
        *self.hide_timer.borrow_mut() = Some(glib::timeout_add_local_once(HIDE_DELAY, move || {
            if let Some(kb) = weak.upgrade() {
                kb.hide_timer.borrow_mut().take();
                kb.hide();
            }
        }));
    }

    fn cancel_hide(&self) {
        if let Some(id) = self.hide_timer.borrow_mut().take() {
            id.remove();
        }
    }

    pub fn toggle(self: &Rc<Self>, monitor: &gdk::Monitor) {
        let here = self.invalidate.borrow().as_ref().is_some_and(|(m, _)| m == monitor);
        if self.is_visible() && here {
            self.hide();
        } else {
            self.show(monitor);
        }
        // Opened by hand, it stays until hidden by hand.
        self.auto_shown.set(false);
    }

    pub fn show(self: &Rc<Self>, monitor: &gdk::Monitor) {
        // Big enough to hit with a finger, small enough to leave room for the app.
        let width = monitor.geometry().width().min(1200);
        self.key_height.set((width as f64 / 15.0 * 0.62).round().clamp(36.0, 52.0) as i32);
        self.window.set_monitor(Some(monitor));
        if let Some((m, id)) = self.invalidate.take() {
            m.disconnect(id);
        }
        let weak = Rc::downgrade(self);
        let id = monitor.connect_invalidate(move |_| {
            if let Some(kb) = weak.upgrade() {
                kb.hide();
            }
        });
        *self.invalidate.borrow_mut() = Some((monitor.clone(), id));
        self.rebuild();
        self.window.present();
    }

    pub fn hide(&self) {
        self.cancel_hide();
        self.auto_shown.set(false);
        self.latched.borrow_mut().clear();
        self.vk.release_all();
        self.window.set_visible(false);
    }

    /// Lay the keys out for the active layout (ISO or ANSI) and label them.
    fn rebuild(self: &Rc<Self>) {
        let layouts = LabwcConfig::open().ok().and_then(|c| c.get("input", "xkb_layout")).unwrap_or_default();
        let active = layouts.split(',').nth(self.vk.group() as usize).unwrap_or("us");
        let iso = is_iso(active);
        let height = self.key_height.get();
        if self.iso.get() != Some(iso) || self.keys.borrow().first().is_some_and(|w| w.label.height_request() != height) {
            self.iso.set(Some(iso));
            let grid = gtk::Grid::builder().column_homogeneous(true).row_spacing(4).column_spacing(4).build();
            let mut keys = Vec::new();
            for (row, line) in layout(iso).into_iter().enumerate() {
                let mut column = 0;
                for key in line {
                    let label = gtk::Label::new(None);
                    label.add_css_class("touch-key");
                    if key.label.is_some() {
                        label.add_css_class("touch-key-special");
                    }
                    label.set_size_request(-1, height * key.rows + 4 * (key.rows - 1));
                    self.connect_key(&label, key.code);
                    grid.attach(&label, column, row as i32, key.cols, key.rows);
                    column += key.cols;
                    // ISO Enter from the row above occupies the end of the home row.
                    if iso && row == 3 && key.code == BACKSLASH {
                        column = COLUMNS;
                    }
                    keys.push(KeyWidget { key, label });
                }
            }
            self.clamp.set_child(Some(&grid));
            *self.keys.borrow_mut() = keys;
        }
        self.relabel();
    }

    fn relabel(&self) {
        let display = WidgetExt::display(&self.window);
        let latched = self.latched.borrow();
        let shift = latched.iter().any(|c| *c == LEFTSHIFT || *c == RIGHTSHIFT);
        let group = self.vk.group() as i32;
        let keyval = |code: u32, level: i32| -> Option<gdk::Key> {
            display.map_keycode(code + 8)?.into_iter()
                .find(|(k, _)| k.group() == group && k.level() == level)
                .map(|(_, v)| v)
        };
        let altgr = keyval(RIGHTALT, 0).is_some_and(|v| v == gdk::Key::ISO_Level3_Shift);
        self.altgr.set(altgr);
        let level = i32::from(shift) + if altgr && latched.contains(&RIGHTALT) { 2 } else { 0 };
        for w in self.keys.borrow().iter() {
            let held = latched.contains(&w.key.code) || (w.key.code == CAPSLOCK && self.vk.caps.get());
            if held {
                w.label.add_css_class("latched");
            } else {
                w.label.remove_css_class("latched");
            }
            let text = match w.key.label {
                Some(_) if w.key.code == RIGHTALT => (if altgr { "AltGr" } else { "Alt" }).to_owned(),
                Some(text) => text.to_owned(),
                None => keyval(w.key.code, level).or_else(|| keyval(w.key.code, 0)).map(|mut v| {
                    // Caps Lock flips letters, as it does on the keyboard.
                    if self.vk.caps.get() && v.is_lower() != v.is_upper() {
                        v = if v.is_lower() { v.to_upper() } else { v.to_lower() };
                    }
                    keyval_label(v)
                }).unwrap_or_default(),
            };
            w.label.set_label(&text);
        }
    }

    fn connect_key(self: &Rc<Self>, widget: &gtk::Label, code: u32) {
        let click = gtk::GestureClick::new();
        let weak: Weak<TouchKeyboard> = Rc::downgrade(self);
        let w = widget.clone();
        click.connect_pressed(move |g, _, _, _| {
            g.set_state(gtk::EventSequenceState::Claimed);
            w.add_css_class("pressed");
            if let Some(kb) = weak.upgrade() {
                kb.press(code);
            }
        });
        // End covers release and cancellation, so no key stays down.
        let weak: Weak<TouchKeyboard> = Rc::downgrade(self);
        let w = widget.clone();
        click.connect_end(move |_, _| {
            w.remove_css_class("pressed");
            if let Some(kb) = weak.upgrade() {
                kb.release(code);
            }
        });
        widget.add_controller(click);
    }

    fn press(&self, code: u32) {
        if code == HIDE {
            self.hide();
            return;
        }
        if MODIFIERS.contains(&code) {
            let mut latched = self.latched.borrow_mut();
            if let Some(i) = latched.iter().position(|c| *c == code) {
                latched.remove(i);
                self.vk.key(code, false);
            } else {
                latched.push(code);
                self.vk.key(code, true);
            }
            self.vk.set_depressed(modifier_mask(&latched, self.altgr.get()));
            drop(latched);
            self.relabel();
            return;
        }
        self.vk.key(code, true);
    }

    fn release(&self, code: u32) {
        if code == HIDE || MODIFIERS.contains(&code) {
            return;
        }
        self.vk.key(code, false);
        let latched = std::mem::take(&mut *self.latched.borrow_mut());
        for modifier in latched.into_iter().rev() {
            self.vk.key(modifier, false);
        }
        self.vk.set_depressed(0);
        self.relabel();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rows_fill_the_grid() {
        for iso in [false, true] {
            let rows = layout(iso);
            assert_eq!(rows.len(), 6);
            for (i, row) in rows.iter().enumerate() {
                let width: i32 = row.iter().map(|k| k.cols).sum();
                // ISO's Enter (5 columns) reaches down into the home row.
                let expected = if iso && i == 3 { COLUMNS - 5 } else { COLUMNS };
                assert_eq!(width, expected, "iso {iso} row {i}");
            }
            let codes: Vec<u32> = rows.iter().flatten().map(|k| k.code).collect();
            for code in &codes {
                assert_eq!(codes.iter().filter(|c| *c == code).count(), 1, "key {code} once");
            }
            assert_eq!(codes.contains(&KEY_102ND), iso);
        }
    }

    #[test]
    fn modifier_masks() {
        assert_eq!(modifier_mask(&[LEFTSHIFT, LEFTCTRL], true), SHIFT_MASK | CONTROL_MASK);
        assert_eq!(modifier_mask(&[RIGHTALT], true), MOD5_MASK);
        assert_eq!(modifier_mask(&[RIGHTALT, LEFTALT], false), MOD1_MASK);
        assert_eq!(modifier_mask(&[LEFTMETA], false), MOD4_MASK);
        assert_eq!(modifier_mask(&[], false), 0);
    }

    #[test]
    fn iso_follows_the_layout() {
        assert!(!is_iso("us"));
        assert!(!is_iso("us(intl)"));
        assert!(!is_iso(""));
        assert!(is_iso("de"));
        assert!(is_iso("gb"));
        assert!(is_iso("fr(azerty)"));
    }
}
