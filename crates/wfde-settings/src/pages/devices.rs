//! Bluetooth & devices: Bluetooth, mouse, touchpad, keyboard.
//! Input preferences go to the labwc profile.

use std::cell::{Cell, RefCell};
use std::collections::BTreeMap;
use std::rc::Rc;

use adw::prelude::*;
use gtk::glib;
use wfde_common::ipc::Labwc;
use wfde_common::labwc_config;
use wfde_common::xml::Element;
use wfde_services::bluetooth::{Bluetooth, Device};

use crate::widgets::{self as w, Binding, ScaleOptions};

const SAVED_NOTE: &str = "Saved labwc preferences; device support and acceptance are not verified.";

pub fn bluetooth() -> adw::PreferencesPage {
    let bt = Bluetooth::get();
    let p = w::page(None, None);
    let g = w::group(&p, None, None);
    let power = adw::SwitchRow::new();
    power.set_title("Bluetooth");
    power.add_prefix(&gtk::Image::from_icon_name("bluetooth-symbolic"));
    g.add(&power);
    let busy = Rc::new(Cell::new(false));
    let b = busy.clone();
    power.connect_active_notify(move |r| {
        if !b.get() {
            Bluetooth::get().set_powered(r.is_active());
        }
    });
    let paired_g = w::group(&p, Some("Devices"), None);
    let found_g = w::group(&p, Some("Add a device"), Some("Put your device in pairing mode. It shows up here."));
    let scan = gtk::Button::builder().label("Search").valign(gtk::Align::Center).build();
    scan.connect_clicked(|_| {
        let bt = Bluetooth::get();
        if bt.discovering() { bt.stop_discovery() } else { bt.start_discovery() }
    });
    let spinner = adw::Spinner::builder().visible(false).build();
    let suffix = gtk::Box::new(gtk::Orientation::Horizontal, 8);
    suffix.append(&spinner);
    suffix.append(&scan);
    found_g.set_header_suffix(Some(&suffix));
    let rows: Rc<RefCell<Vec<(adw::PreferencesGroup, adw::ActionRow)>>> = Rc::new(RefCell::new(Vec::new()));
    let page = p.downgrade();
    let dev_row = {
        let rows = rows.clone();
        move |d: &Device, group: &adw::PreferencesGroup| {
            let bt = Bluetooth::get();
            let r = w::action_row(&d.name(), None);
            let icon = gtk::Image::from_icon_name(d.icon());
            icon.set_pixel_size(24);
            r.add_prefix(&icon);
            let busy_dev = bt.busy.borrow().contains(&d.path);
            let mut parts = vec![if busy_dev { "Connecting…" } else if d.connected() { "Connected" } else if d.paired() { "Paired" } else { "Not paired" }.to_owned()];
            if let Some(b) = d.battery() {
                parts.push(format!("{b}% battery"));
            }
            r.set_subtitle(&parts.join(" · "));
            if d.paired() {
                let b = gtk::Button::builder().label(if d.connected() { "Disconnect" } else { "Connect" }).valign(gtk::Align::Center).sensitive(!busy_dev).build();
                let (dev, page) = (d.clone(), page.clone());
                b.connect_clicked(move |_| {
                    let bt = Bluetooth::get();
                    if dev.connected() {
                        bt.disconnect_device(&dev, None);
                    } else {
                        let page = page.clone();
                        bt.connect_device(&dev, Some(Box::new(move |err| {
                            if let (Some(err), Some(p)) = (err, page.upgrade()) {
                                w::toast(&p, &format!("Couldn't connect: {err}"));
                            }
                        })));
                    }
                });
                r.add_suffix(&b);
                let rm = gtk::Button::builder().icon_name("user-trash-symbolic").valign(gtk::Align::Center).tooltip_text("Remove device").build();
                rm.add_css_class("flat");
                let dev = d.clone();
                rm.connect_clicked(move |_| Bluetooth::get().remove_device(&dev));
                r.add_suffix(&rm);
            } else {
                let b = gtk::Button::builder().label("Pair").valign(gtk::Align::Center).sensitive(!busy_dev).build();
                b.add_css_class("suggested-action");
                let (dev, page) = (d.clone(), page.clone());
                b.connect_clicked(move |_| {
                    let (name, page) = (dev.name(), page.clone());
                    Bluetooth::get().connect_device(&dev, Some(Box::new(move |err| {
                        if let Some(p) = page.upgrade() {
                            w::toast(&p, &match err {
                                Some(e) => format!("Couldn't pair: {e}"),
                                None => format!("{name} is ready"),
                            });
                        }
                    })));
                });
                r.add_suffix(&b);
            }
            group.add(&r);
            rows.borrow_mut().push((group.clone(), r));
        }
    };
    let refresh = {
        let (power, busy, rows, paired_g, found_g, scan, spinner) = (power.clone(), busy.clone(), rows.clone(), paired_g.clone(), found_g.clone(), scan.clone(), spinner.clone());
        Rc::new(move || {
            let bt = Bluetooth::get();
            busy.set(true);
            power.set_active(bt.powered());
            power.set_sensitive(bt.available());
            busy.set(false);
            for (g, r) in rows.borrow_mut().drain(..) {
                g.remove(&r);
            }
            paired_g.set_description(if bt.available() { None } else { Some("No Bluetooth adapter found.") });
            let on = bt.powered();
            paired_g.set_visible(on || !bt.available());
            found_g.set_visible(on);
            let devices = bt.devices();
            for d in devices.iter().filter(|d| d.paired()) {
                dev_row(d, &paired_g);
            }
            // Unnamed devices show their address as alias: not worth listing.
            for d in devices.iter().filter(|d| !d.paired() && !d.name().contains(':')) {
                dev_row(d, &found_g);
            }
            scan.set_label(if bt.discovering() { "Stop" } else { "Search" });
            spinner.set_visible(bt.discovering());
        })
    };
    let r = refresh.clone();
    let id = bt.changed.connect(move |_| r());
    p.connect_destroy(move |_| {
        let bt = Bluetooth::get();
        bt.changed.disconnect(id);
        bt.stop_discovery();
    });
    refresh();
    if bt.powered() {
        bt.start_discovery();
    }
    p
}

/// A labwc boolean offered as a two-way choice.
fn ini_bool_choice(option: &str, default: bool) -> Binding<String> {
    let b = w::ini_bool(option, default);
    let available = b.available;
    let b = Rc::new(b);
    let b2 = b.clone();
    let mut out = Binding::new(move || b.get().map(|v| v.to_string()), move |v: String| b2.set(v == "true"));
    out.available = available;
    out
}

fn precise(digits: i32, mark: f64) -> ScaleOptions<'static> {
    let marks: &'static [(f64, Option<&'static str>)] = if mark == 0.0 { &[(0.0, None)] } else { &[(1.0, None)] };
    ScaleOptions { digits, marks, ..Default::default() }
}

pub fn mouse() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, None, Some(SAVED_NOTE));
    w::combo_row(&g, "Primary mouse button", ini_bool_choice("input/left_handed_mode", false), &[("false", "Left"), ("true", "Right")], None, None);
    w::scale_row(&g, "Mouse pointer speed", w::ini_number("input/mouse_cursor_speed", 0.0, false), -1.0, 1.0, 0.05, precise(2, 0.0));
    w::combo_row(&g, "Enhance pointer precision", w::ini_string("input/mouse_accel_profile", "default"),
        &[("default", "Default"), ("adaptive", "On (adaptive)"), ("flat", "Off (flat)")], None, None);
    let g2 = w::group(&p, Some("Scrolling"), None);
    w::scale_row(&g2, "Scroll speed", w::ini_number("input/mouse_scroll_speed", 1.0, false), 0.1, 3.0, 0.05, precise(2, 1.0));
    w::switch_row(&g2, "Natural scrolling", w::ini_bool("input/mouse_natural_scroll", false), Some("Content moves with the wheel direction"), None);
    w::switch_row(&g2, "Middle click emulation", w::ini_bool("input/middle_emulation", false), Some("Press left and right buttons together"), None);
    p
}

pub fn touchpad() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let g = w::group(&p, None, Some(SAVED_NOTE));
    w::switch_row(&g, "Disable touchpad while typing", w::ini_bool("input/disable_touchpad_while_typing", false), None, None);
    w::switch_row(&g, "Disable touchpad when a mouse is connected", w::ini_bool("input/disable_touchpad_while_mouse", false), None, None);
    w::scale_row(&g, "Cursor speed", w::ini_number("input/touchpad_cursor_speed", 0.0, false), -1.0, 1.0, 0.05, precise(2, 0.0));
    w::combo_row(&g, "Acceleration", w::ini_string("input/touchpad_accel_profile", "default"),
        &[("default", "Default"), ("adaptive", "Adaptive"), ("flat", "Flat")], None, None);
    let g2 = w::group(&p, Some("Taps"), None);
    w::switch_row(&g2, "Tap with a single finger to single-click", w::ini_bool("input/tap_to_click", true), None, None);
    w::switch_row(&g2, "Tap twice and drag to multi-select", w::ini_bool("input/tap_and_drag", true), None, None);
    w::switch_row(&g2, "Drag lock", w::ini_bool("input/drag_lock", false), Some("Lifting the finger briefly doesn't end a tap-drag"), None);
    w::combo_row(&g2, "Right click", w::ini_string("input/click_method", "default"),
        &[("default", "Device default"), ("clickfinger", "Press with two fingers"), ("button-areas", "Press the lower right corner")], None, None);
    let g3 = w::group(&p, Some("Scroll & zoom"), Some("GTK 4 apps add kinetic scrolling on top of this. Scroll speed applies to all apps."));
    w::scale_row(&g3, "Scroll speed", w::ini_number("input/touchpad_scroll_speed", 1.0, false), 0.1, 2.0, 0.05, precise(2, 1.0));
    w::switch_row(&g3, "Natural scrolling", w::ini_bool("input/natural_scroll", true), Some("Content follows your fingers"), None);
    w::combo_row(&g3, "Scroll method", w::ini_string("input/scroll_method", "default"),
        &[("default", "Device default"), ("two-finger", "Two fingers"), ("edge", "Edge"), ("none", "Off")], None, None);
    let g4 = w::group(&p, Some("Gestures"), None);
    w::combo_row(&g4, "Three-finger drag", w::ini_string("input/3fg_drag", "default"),
        &[("default", "Device default"), ("3fg-drag-enabled-3fg", "Drag with three fingers"), ("3fg-drag-enabled-4fg", "Drag with four fingers"), ("3fg-drag-disabled", "Off")], None, None);
    let update = {
        let g4 = g4.downgrade();
        move || {
            let Some(g4) = g4.upgrade() else { return };
            let ipc = Labwc::get();
            g4.set_description(Some(if ipc.supports("overview") && ipc.supports("taskview") {
                "Configure overview swipes in System → Multitasking."
            } else {
                "Overview swipes are unavailable or disabled in the running compositor."
            }));
        }
    };
    update();
    let id = Labwc::get().connect_capabilities_changed(update);
    p.connect_destroy(move |_| Labwc::get().disconnect_handler(id));
    p
}

// ---- keyboard ---------------------------------------------------------------

/// (layout, variant, description) from the XKB registry (evdev.xml and
/// evdev.extras.xml), sorted by description.
fn xkb_layouts() -> Vec<(String, String, String)> {
    let mut out: BTreeMap<(String, String), String> = BTreeMap::new();
    for name in ["evdev.xml", "evdev.extras.xml"] {
        let Ok(bytes) = std::fs::read(format!("/usr/share/X11/xkb/rules/{name}")) else { continue };
        let Ok(root) = Element::parse(&bytes) else { continue };
        for layout in root.find_all("layoutList/layout") {
            let Some(ci) = layout.find("configItem") else { continue };
            let Some(lname) = ci.find_text("name").map(|n| n.trim().to_owned()) else { continue };
            let desc = ci.find_text("description").map(|d| d.trim().to_owned()).unwrap_or_else(|| lname.clone());
            out.entry((lname.clone(), String::new())).or_insert(desc);
            for var in layout.find_all("variantList/variant") {
                let Some(vci) = var.find("configItem") else { continue };
                let Some(vname) = vci.find_text("name").map(|n| n.trim().to_owned()) else { continue };
                let vdesc = vci.find_text("description").map(|d| d.trim().to_owned()).unwrap_or_else(|| vname.clone());
                out.entry((lname.clone(), vname)).or_insert(vdesc);
            }
        }
    }
    if out.is_empty() {
        return vec![("us".into(), String::new(), "English (US)".into())];
    }
    let mut list: Vec<(String, String, String)> = out.into_iter().map(|((l, v), d)| (l, v, d)).collect();
    list.sort_by_key(|(_, _, d)| d.to_lowercase());
    list
}

/// One xkb option group (e.g. `grp:`) inside input/xkb_options.
fn xkb_option(prefix: &'static str) -> Binding<String> {
    let options = || -> Vec<String> {
        w::ini_string("input/xkb_options", "").get().unwrap_or_default().split(',').filter(|o| !o.is_empty()).map(str::to_owned).collect()
    };
    Binding::new(move || Some(options().into_iter().find(|o| o.starts_with(prefix)).unwrap_or_default()), move |v: String| {
        let mut opts: Vec<String> = options().into_iter().filter(|o| !o.starts_with(prefix)).collect();
        if !v.is_empty() {
            opts.push(v);
        }
        w::ini_string("input/xkb_options", "").set(opts.join(","))
    })
}

fn current_layouts() -> Vec<(String, String)> {
    let layouts = w::ini_string("input/xkb_layout", "us").get().unwrap_or_else(|| "us".into());
    let variants = w::ini_string("input/xkb_variant", "").get().unwrap_or_default();
    let ls: Vec<String> = layouts.split(',').map(|x| x.trim().to_owned()).collect();
    let mut vs: Vec<String> = variants.split(',').map(|x| x.trim().to_owned()).collect();
    vs.resize(ls.len(), String::new());
    ls.into_iter().zip(vs).collect()
}

pub fn keyboard() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let layouts = Rc::new(xkb_layouts());
    let g = w::group(&p, Some("Keyboard layouts"), Some(
        "The first layout is the default. Switch with the shortcut below. \
         Labwc preferences are saved and reconfigure is requested; hardware acceptance is not verified."));
    let rows: Rc<RefCell<Vec<gtk::Widget>>> = Rc::new(RefCell::new(Vec::new()));
    let refresh: Rc<RefCell<Option<Rc<dyn Fn()>>>> = Rc::new(RefCell::new(None));
    let save = {
        let (page, refresh) = (p.downgrade(), refresh.clone());
        Rc::new(move |pairs: Vec<(String, String)>| {
            let result = labwc_config::set_options(&[
                ("input/xkb_layout", pairs.iter().map(|(l, _)| l.as_str()).collect::<Vec<_>>().join(",")),
                ("input/xkb_variant", pairs.iter().map(|(_, v)| v.as_str()).collect::<Vec<_>>().join(",")),
            ]);
            if let (Err(e), Some(p)) = (result, page.upgrade()) {
                w::toast(&p, &e.to_string());
            }
            if let Some(r) = refresh.borrow().clone() {
                r();
            }
        })
    };
    let do_refresh: Rc<dyn Fn()> = {
        let (g, rows, layouts, save) = (g.clone(), rows.clone(), layouts.clone(), save.clone());
        Rc::new(move || {
            for r in rows.borrow_mut().drain(..) {
                g.remove(&r);
            }
            let pairs = current_layouts();
            let desc = |l: &str, v: &str| layouts.iter().find(|(a, b, _)| a == l && b == v).map(|(_, _, d)| d.clone()).unwrap_or_else(|| format!("{l} {v}").trim().to_owned());
            for (i, (l, v)) in pairs.iter().enumerate() {
                let subtitle = if v.is_empty() { l.clone() } else { format!("{l}({v})") };
                let r = w::action_row(&desc(l, v), Some(&subtitle));
                if i > 0 {
                    let up = gtk::Button::builder().icon_name("go-up-symbolic").valign(gtk::Align::Center).tooltip_text("Make default").build();
                    up.add_css_class("flat");
                    let (save, pairs) = (save.clone(), pairs.clone());
                    up.connect_clicked(move |_| {
                        let mut p = pairs.clone();
                        let item = p.remove(i);
                        p.insert(0, item);
                        save(p);
                    });
                    r.add_suffix(&up);
                }
                if pairs.len() > 1 {
                    let rm = gtk::Button::builder().icon_name("list-remove-symbolic").valign(gtk::Align::Center).tooltip_text("Remove").build();
                    rm.add_css_class("flat");
                    let (save, pairs) = (save.clone(), pairs.clone());
                    rm.connect_clicked(move |_| {
                        let mut p = pairs.clone();
                        p.remove(i);
                        save(p);
                    });
                    r.add_suffix(&rm);
                }
                g.add(&r);
                rows.borrow_mut().push(r.upcast());
            }
            let add = adw::ComboRow::new();
            add.set_title("Add a layout");
            w::searchable(&add);
            let mut names = vec!["Choose…".to_owned()];
            names.extend(layouts.iter().map(|(_, _, d)| d.clone()));
            let refs: Vec<&str> = names.iter().map(String::as_str).collect();
            add.set_model(Some(&gtk::StringList::new(&refs)));
            add.set_selected(0);
            let (save, layouts, pairs) = (save.clone(), layouts.clone(), pairs.clone());
            add.connect_selected_notify(move |a| {
                let i = a.selected() as usize;
                if i == 0 {
                    return;
                }
                let (l, v, _) = layouts[i - 1].clone();
                if !pairs.contains(&(l.clone(), v.clone())) {
                    let (save, mut p) = (save.clone(), pairs.clone());
                    p.push((l, v));
                    glib::idle_add_local_once(move || save(p));
                }
            });
            g.add(&add);
            rows.borrow_mut().push(add.upcast());
        })
    };
    *refresh.borrow_mut() = Some(do_refresh.clone());
    do_refresh();

    let g2 = w::group(&p, Some("Typing"), None);
    w::combo_row(&g2, "Switch layouts with", xkb_option("grp:"),
        &[("", "No shortcut"), ("grp:alt_shift_toggle", "Alt+Shift"), ("grp:ctrl_shift_toggle", "Ctrl+Shift"), ("grp:win_space_toggle", "Win+Space"), ("grp:caps_toggle", "Caps Lock")], None, None);
    w::combo_row(&g2, "Caps Lock key", xkb_option("caps:"),
        &[("", "Caps Lock"), ("caps:escape", "Escape"), ("caps:ctrl_modifier", "Ctrl"), ("caps:backspace", "Backspace"), ("caps:none", "Disabled")], None, None);
    w::combo_row(&g2, "Compose key", xkb_option("compose:"),
        &[("", "None"), ("compose:ralt", "Right Alt"), ("compose:rctrl", "Right Ctrl"), ("compose:menu", "Menu"), ("compose:caps", "Caps Lock")], None, None);
    w::scale_row(&g2, "Repeat delay", w::ini_number("input/kb_repeat_delay", 600.0, true), 150.0, 1000.0, 10.0, ScaleOptions {
        format: Some(Box::new(|v| format!("{} ms", v as i64))),
        ..Default::default()
    });
    w::scale_row(&g2, "Repeat rate", w::ini_number("input/kb_repeat_rate", 25.0, true), 5.0, 80.0, 1.0, ScaleOptions {
        format: Some(Box::new(|v| format!("{}/s", v as i64))),
        ..Default::default()
    });
    w::switch_row(&g2, "Num Lock on at sign-in", w::ini_bool("input/kb_numlock_default_state", false), Some("Applies to newly recognized keyboards"), None);
    let test = adw::EntryRow::builder().title("Type here to test").build();
    g2.add(&test);
    let g3 = w::group(&p, Some("Shortcuts"), None);
    w::nav_row(&g3, "Keyboard shortcuts", Some("View and customize keyboard shortcuts"), None, || crate::push_page("shortcuts"));
    p
}
