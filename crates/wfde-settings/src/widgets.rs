//! Builders for settings rows bound to the shell config, the labwc profile or GSettings.

use std::cell::{Cell, RefCell};
use std::rc::Rc;
use std::time::Duration;

use adw::prelude::*;
use gtk::{gio, glib};
use wfde_common::config::Config;
use wfde_common::labwc_config::LabwcConfig;

pub fn page(title: Option<&str>, icon: Option<&str>) -> adw::PreferencesPage {
    let p = adw::PreferencesPage::new();
    if let Some(t) = title {
        p.set_title(t);
    }
    if let Some(i) = icon {
        p.set_icon_name(Some(i));
    }
    p
}

pub fn esc(text: &str) -> String {
    glib::markup_escape_text(text).to_string()
}

pub fn group(parent: &adw::PreferencesPage, title: Option<&str>, description: Option<&str>) -> adw::PreferencesGroup {
    let g = adw::PreferencesGroup::new();
    if let Some(t) = title {
        g.set_title(&esc(t));
    }
    if let Some(d) = description {
        g.set_description(Some(&esc(d)));
    }
    parent.add(&g);
    g
}

/// An action row with a plain-text title and subtitle (no markup: SSIDs,
/// device names and "&" show as they are).
pub fn action_row(title: &str, subtitle: Option<&str>) -> adw::ActionRow {
    let r = adw::ActionRow::new();
    r.set_use_markup(false);
    r.set_title(title);
    if let Some(s) = subtitle.filter(|s| !s.is_empty()) {
        r.set_subtitle(s);
    }
    r
}

pub fn nav_row(g: &adw::PreferencesGroup, title: &str, subtitle: Option<&str>, icon: Option<&str>, callback: impl Fn() + 'static) -> adw::ActionRow {
    let r = action_row(title, subtitle);
    r.set_activatable(true);
    if let Some(i) = icon {
        r.add_prefix(&gtk::Image::from_icon_name(i));
    }
    r.add_suffix(&gtk::Image::from_icon_name("go-next-symbolic"));
    r.connect_activated(move |_| callback());
    g.add(&r);
    r
}

pub fn info_row(g: &adw::PreferencesGroup, title: &str, value: &str) -> adw::ActionRow {
    let r = action_row(title, None);
    let l = gtk::Label::builder().label(value).selectable(true).wrap(true).xalign(1.0)
        .natural_wrap_mode(gtk::NaturalWrapMode::None).max_width_chars(48).build();
    l.add_css_class("dim-label");
    r.add_suffix(&l);
    g.add(&r);
    r
}

/// Make a ComboRow with a StringList model filterable by typing (substring match).
pub fn searchable(combo: &adw::ComboRow) {
    combo.set_expression(Some(gtk::PropertyExpression::new(gtk::StringObject::static_type(), None::<gtk::Expression>, "string")));
    combo.set_search_match_mode(gtk::StringFilterMatchMode::Substring);
    combo.set_enable_search(true);
    combo.add_css_class("wide-combo");
    // Adw's default popup rows ellipsize long names; show them in full.
    let factory = gtk::SignalListItemFactory::new();
    factory.connect_setup(|_, item| {
        let item = item.downcast_ref::<gtk::ListItem>().unwrap();
        item.set_child(Some(&gtk::Label::builder().xalign(0.0).wrap(true).max_width_chars(50).build()));
    });
    factory.connect_bind(|_, item| {
        let item = item.downcast_ref::<gtk::ListItem>().unwrap();
        if let (Some(label), Some(obj)) = (item.child().and_downcast::<gtk::Label>(), item.item().and_downcast::<gtk::StringObject>()) {
            label.set_text(&obj.string());
        }
    });
    combo.set_list_factory(Some(&factory));
}

/// Show a toast in the window holding `widget`.
pub fn toast(widget: &impl IsA<gtk::Widget>, text: &str) {
    let Some(root) = widget.root() else { return };
    let Some(overlay) = find_toast_overlay(root.upcast_ref()) else {
        eprintln!("wfde-settings: {text}");
        return;
    };
    overlay.add_toast(adw::Toast::builder().title(text).timeout(3).build());
}

fn find_toast_overlay(widget: &gtk::Widget) -> Option<adw::ToastOverlay> {
    if let Some(o) = widget.downcast_ref::<adw::ToastOverlay>() {
        return Some(o.clone());
    }
    let mut child = widget.first_child();
    while let Some(c) = child {
        if let Some(o) = find_toast_overlay(&c) {
            return Some(o);
        }
        child = c.next_sibling();
    }
    None
}

pub type Error = String;

/// get / set / watch over one stored setting.
pub struct Binding<T> {
    pub available: bool,
    get: Rc<dyn Fn() -> Option<T>>,
    set: Rc<dyn Fn(T) -> Result<(), Error>>,
    watch: Rc<dyn Fn(Box<dyn Fn()>)>,
    /// Keeps watched objects (GSettings) alive with the row.
    _keep: Option<glib::Object>,
}

impl<T: 'static> Binding<T> {
    pub fn new(get: impl Fn() -> Option<T> + 'static, set: impl Fn(T) -> Result<(), Error> + 'static) -> Binding<T> {
        Binding { available: true, get: Rc::new(get), set: Rc::new(set), watch: Rc::new(|_| {}), _keep: None }
    }

    pub fn with_watch(mut self, watch: impl Fn(Box<dyn Fn()>) + 'static) -> Self {
        self.watch = Rc::new(watch);
        self
    }

    pub fn get(&self) -> Option<T> {
        (self.get)()
    }

    pub fn set(&self, v: T) -> Result<(), Error> {
        (self.set)(v)
    }

    pub fn watch(&self, f: impl Fn() + 'static) {
        (self.watch)(Box::new(f))
    }
}

// ---- shell config (shell.json) ------------------------------------------------

fn config_watch(key: &str) -> impl Fn(Box<dyn Fn()>) + 'static {
    let key = key.to_owned();
    move |cb| {
        let key = key.clone();
        Config::get().connect_changed(move |k| {
            if k == key {
                cb();
            }
        });
    }
}

pub fn config_bool(key: &str) -> Binding<bool> {
    let (k1, k2) = (key.to_owned(), key.to_owned());
    Binding::new(move || Config::get().value(&k1).and_then(|v| v.as_bool()), move |v| {
        Config::get().set(&k2, v);
        Ok(())
    })
    .with_watch(config_watch(key))
}

pub fn config_string(key: &str) -> Binding<String> {
    let (k1, k2) = (key.to_owned(), key.to_owned());
    Binding::new(move || Config::get().value(&k1).and_then(|v| v.as_str().map(str::to_owned)), move |v| {
        Config::get().set(&k2, v);
        Ok(())
    })
    .with_watch(config_watch(key))
}

pub fn config_number(key: &str) -> Binding<f64> {
    let (k1, k2) = (key.to_owned(), key.to_owned());
    Binding::new(move || Config::get().value(&k1).and_then(|v| v.as_f64()), move |v: f64| {
        // Integers stay integers in shell.json.
        if v.fract() == 0.0 {
            Config::get().set(&k2, v as i64);
        } else {
            Config::get().set(&k2, v);
        }
        Ok(())
    })
    .with_watch(config_watch(key))
}

/// A numeric config value offered as one of several choices (e.g. timeouts).
pub fn config_choice(key: &str) -> Binding<String> {
    let (k1, k2) = (key.to_owned(), key.to_owned());
    Binding::new(
        move || Config::get().value(&k1).map(|v| match v {
            serde_json::Value::String(s) => s,
            other => other.to_string(),
        }),
        move |v: String| {
            match v.parse::<i64>() {
                Ok(n) => Config::get().set(&k2, n),
                Err(_) => Config::get().set(&k2, v),
            }
            Ok(())
        },
    )
    .with_watch(config_watch(key))
}

// ---- labwc profile -----------------------------------------------------------

fn split(option: &str) -> (String, String) {
    let (s, k) = option.split_once('/').unwrap_or(("", option));
    (s.to_owned(), k.to_owned())
}

fn ini_available(section: &str, key: &str) -> bool {
    LabwcConfig::open().is_ok_and(|c| c.supports(section, key))
}

fn ini_get(section: &str, key: &str) -> Option<String> {
    LabwcConfig::open().ok()?.get(section, key)
}

fn ini_set(section: &str, key: &str, value: String) -> Result<(), Error> {
    let mut c = LabwcConfig::open().map_err(|e| e.to_string())?;
    c.set(section, key, value).map_err(|e| e.to_string())?;
    c.save().map_err(|e| e.to_string())
}

/// A labwc preference, e.g. `ini_bool("input/natural_scroll", false)`.
pub fn ini_bool(option: &str, default: bool) -> Binding<bool> {
    let (s, k) = split(option);
    let (s2, k2) = (s.clone(), k.clone());
    let mut b = Binding::new(
        move || Some(ini_get(&s, &k).map(|v| matches!(v.trim().to_lowercase().as_str(), "true" | "1" | "yes")).unwrap_or(default)),
        move |v| ini_set(&s2, &k2, if v { "true" } else { "false" }.into()),
    );
    let (s, k) = split(option);
    b.available = ini_available(&s, &k);
    b
}

pub fn ini_string(option: &str, default: &str) -> Binding<String> {
    let (s, k) = split(option);
    let (s2, k2) = (s.clone(), k.clone());
    let default = default.to_owned();
    let mut b = Binding::new(move || Some(ini_get(&s, &k).unwrap_or_else(|| default.clone())), move |v| ini_set(&s2, &k2, v));
    let (s, k) = split(option);
    b.available = ini_available(&s, &k);
    b
}

/// Numeric labwc preference; `integer` writes whole numbers, otherwise six decimals.
pub fn ini_number(option: &str, default: f64, integer: bool) -> Binding<f64> {
    let (s, k) = split(option);
    let (s2, k2) = (s.clone(), k.clone());
    let mut b = Binding::new(
        move || Some(ini_get(&s, &k).and_then(|v| v.trim().parse::<f64>().ok()).unwrap_or(default)),
        move |v: f64| ini_set(&s2, &k2, if integer { (v.round() as i64).to_string() } else { format!("{v:.6}") }),
    );
    let (s, k) = split(option);
    b.available = ini_available(&s, &k);
    b
}

// ---- GSettings -----------------------------------------------------------------

fn gsettings(schema: &str, key: &str) -> Option<gio::Settings> {
    let source = gio::SettingsSchemaSource::default()?;
    let s = source.lookup(schema, true)?;
    s.has_key(key).then(|| gio::Settings::new(schema))
}

fn gs_binding<T: 'static>(schema: &str, key: &str, get: fn(&gio::Settings, &str) -> T, set: fn(&gio::Settings, &str, T) -> Result<(), glib::BoolError>) -> Binding<T> {
    let settings = gsettings(schema, key);
    let Some(s) = settings else {
        let mut b = Binding::new(|| None, |_| Err("Setting unavailable".into()));
        b.available = false;
        return b;
    };
    let (k1, k2, k3) = (key.to_owned(), key.to_owned(), key.to_owned());
    let (s1, s2, s3) = (s.clone(), s.clone(), s.clone());
    let mut b = Binding::new(move || Some(get(&s1, &k1)), move |v| set(&s2, &k2, v).map_err(|e| e.to_string()))
        .with_watch(move |cb| {
            s3.connect_changed(Some(&k3), move |_, _| cb());
        });
    b._keep = Some(s.upcast());
    b
}

pub fn gs_bool(schema: &str, key: &str) -> Binding<bool> {
    gs_binding(schema, key, |s, k| s.boolean(k), |s, k, v| s.set_boolean(k, v))
}

pub fn gs_string(schema: &str, key: &str) -> Binding<String> {
    gs_binding(schema, key, |s, k| s.string(k).to_string(), |s, k, v| s.set_string(k, &v))
}

pub fn gs_double(schema: &str, key: &str) -> Binding<f64> {
    gs_binding(schema, key, |s, k| s.double(k), |s, k, v| s.set_double(k, v))
}

pub fn gs_int(schema: &str, key: &str) -> Binding<f64> {
    gs_binding(schema, key, |s, k| s.int(k) as f64, |s, k, v| s.set_int(k, v.round() as i32))
}

pub fn gs_uint(schema: &str, key: &str) -> Binding<f64> {
    gs_binding(schema, key, |s, k| s.uint(k) as f64, |s, k, v| s.set_uint(k, v.max(0.0).round() as u32))
}

// ---- rows ------------------------------------------------------------------------

fn availability(r: &impl IsA<adw::PreferencesRow>, available: bool) {
    if !available {
        r.set_sensitive(false);
        if let Some(a) = r.dynamic_cast_ref::<adw::ActionRow>() {
            a.set_subtitle("Unavailable with this compositor");
        }
    }
}

fn save<T: 'static>(b: &Binding<T>, v: T, widget: &impl IsA<gtk::Widget>) -> bool {
    match b.set(v) {
        Ok(()) => true,
        Err(e) => {
            toast(widget, &e);
            false
        }
    }
}

pub fn switch_row(g: &adw::PreferencesGroup, title: &str, binding: Binding<bool>, subtitle: Option<&str>, on_change: Option<Box<dyn Fn(bool)>>) -> adw::SwitchRow {
    let r = adw::SwitchRow::new();
    r.set_use_markup(false);
    r.set_title(title);
    if let Some(s) = subtitle {
        r.set_subtitle(s);
    }
    availability(&r, binding.available);
    r.set_active(binding.get().unwrap_or(false));
    let binding = Rc::new(binding);
    let busy = Rc::new(Cell::new(false));
    let refresh = {
        let (r, b, busy) = (r.downgrade(), binding.clone(), busy.clone());
        move || {
            if let Some(r) = r.upgrade() {
                busy.set(true);
                r.set_active(b.get().unwrap_or(false));
                busy.set(false);
            }
        }
    };
    let (b, busy2) = (binding.clone(), busy.clone());
    let refresh2 = refresh.clone();
    r.connect_active_notify(move |r| {
        if busy2.get() || r.is_active() == b.get().unwrap_or(false) {
            return;
        }
        if !save(&b, r.is_active(), r) {
            refresh2();
            return;
        }
        if let Some(cb) = &on_change {
            cb(r.is_active());
        }
    });
    binding.watch(refresh);
    g.add(&r);
    r
}

pub fn combo_row(g: &adw::PreferencesGroup, title: &str, binding: Binding<String>, options: &[(&str, &str)], subtitle: Option<&str>, on_change: Option<Box<dyn Fn(&str)>>) -> adw::ComboRow {
    let owned: Vec<(String, String)> = options.iter().map(|(v, l)| (v.to_string(), l.to_string())).collect();
    combo_row_owned(g, title, binding, owned, subtitle, on_change)
}

pub fn combo_row_owned(g: &adw::PreferencesGroup, title: &str, binding: Binding<String>, options: Vec<(String, String)>, subtitle: Option<&str>, on_change: Option<Box<dyn Fn(&str)>>) -> adw::ComboRow {
    let r = adw::ComboRow::new();
    r.set_use_markup(false);
    r.set_title(title);
    if let Some(s) = subtitle {
        r.set_subtitle(s);
    }
    availability(&r, binding.available);
    let labels: Vec<&str> = options.iter().map(|(_, l)| l.as_str()).collect();
    r.set_model(Some(&gtk::StringList::new(&labels)));
    let values: Rc<Vec<String>> = Rc::new(options.iter().map(|(v, _)| v.clone()).collect());
    let binding = Rc::new(binding);
    let busy = Rc::new(Cell::new(false));
    let refresh = {
        let (r, b, busy, values) = (r.downgrade(), binding.clone(), busy.clone(), values.clone());
        move || {
            let Some(r) = r.upgrade() else { return };
            busy.set(true);
            let cur = b.get();
            r.set_selected(cur.and_then(|c| values.iter().position(|v| *v == c)).map(|i| i as u32).unwrap_or(gtk::INVALID_LIST_POSITION));
            busy.set(false);
        }
    };
    refresh();
    let (b, busy2, refresh2) = (binding.clone(), busy.clone(), refresh.clone());
    r.connect_selected_notify(move |r| {
        if busy2.get() {
            return;
        }
        let i = r.selected() as usize;
        if i < values.len() && b.get().as_ref() != Some(&values[i]) {
            if !save(&b, values[i].clone(), r) {
                refresh2();
                return;
            }
            if let Some(cb) = &on_change {
                cb(&values[i]);
            }
        }
    });
    binding.watch(refresh);
    g.add(&r);
    r
}

pub struct ScaleOptions<'a> {
    pub subtitle: Option<&'a str>,
    pub marks: &'a [(f64, Option<&'a str>)],
    pub format: Option<Box<dyn Fn(f64) -> String>>,
    pub digits: i32,
    pub debounce_ms: u64,
}

impl Default for ScaleOptions<'_> {
    fn default() -> Self {
        ScaleOptions { subtitle: None, marks: &[], format: None, digits: 0, debounce_ms: 150 }
    }
}

#[allow(clippy::too_many_arguments)]
pub fn scale_row(g: &adw::PreferencesGroup, title: &str, binding: Binding<f64>, lo: f64, hi: f64, step: f64, o: ScaleOptions<'_>) -> adw::ActionRow {
    let r = action_row(title, o.subtitle);
    availability(&r, binding.available);
    let sc = gtk::Scale::with_range(gtk::Orientation::Horizontal, lo, hi, step);
    sc.set_size_request(260, -1);
    sc.set_valign(gtk::Align::Center);
    sc.set_digits(o.digits);
    sc.set_draw_value(o.format.is_some());
    if let Some(fmt) = o.format {
        sc.set_format_value_func(move |_, v| fmt(v));
        sc.set_value_pos(gtk::PositionType::Left);
    }
    for (v, label) in o.marks {
        sc.add_mark(*v, gtk::PositionType::Bottom, *label);
    }
    sc.set_value(binding.get().unwrap_or(lo));
    let binding = Rc::new(binding);
    let pending: Rc<RefCell<Option<glib::SourceId>>> = Rc::new(RefCell::new(None));
    let digits = o.digits;
    let debounce = o.debounce_ms;
    let row = r.downgrade();
    sc.connect_value_changed(move |sc| {
        if let Some(id) = pending.borrow_mut().take() {
            id.remove();
        }
        let current = binding.get().unwrap_or(lo).clamp(lo, hi);
        if sc.value() == current {
            return;
        }
        let (sc2, b, p, row) = (sc.clone(), binding.clone(), pending.clone(), row.clone());
        let id = glib::timeout_add_local_once(Duration::from_millis(debounce), move || {
            p.borrow_mut().take();
            let v = if digits > 0 { (sc2.value() * 1e6).round() / 1e6 } else { sc2.value().round() };
            if let Err(e) = b.set(v) {
                if let Some(row) = row.upgrade() {
                    toast(&row, &e);
                }
                sc2.set_value(b.get().unwrap_or(lo));
            }
        });
        *pending.borrow_mut() = Some(id);
    });
    r.add_suffix(&sc);
    g.add(&r);
    r
}

pub fn spin_row(g: &adw::PreferencesGroup, title: &str, binding: Binding<f64>, lo: f64, hi: f64, step: f64, subtitle: Option<&str>) -> adw::SpinRow {
    let r = adw::SpinRow::with_range(lo, hi, step);
    r.set_use_markup(false);
    r.set_title(title);
    if let Some(s) = subtitle {
        r.set_subtitle(s);
    }
    r.set_value(binding.get().unwrap_or(lo));
    availability(&r, binding.available);
    r.connect_value_notify(move |r| {
        let current = binding.get().unwrap_or(lo).clamp(lo, hi);
        if r.value() == current {
            return;
        }
        if !save(&binding, r.value().round(), r) {
            r.set_value(binding.get().unwrap_or(lo));
        }
    });
    g.add(&r);
    r
}

pub fn entry_row(g: &adw::PreferencesGroup, title: &str, binding: Binding<String>) -> adw::EntryRow {
    let r = adw::EntryRow::new();
    r.set_use_markup(false);
    r.set_title(title);
    r.set_show_apply_button(true);
    r.set_text(&binding.get().unwrap_or_default());
    availability(&r, binding.available);
    r.connect_apply(move |r| {
        save(&binding, r.text().to_string(), r);
    });
    g.add(&r);
    r
}

pub const TIMEOUTS: &[(&str, &str)] = &[
    ("60", "1 minute"), ("120", "2 minutes"), ("180", "3 minutes"), ("300", "5 minutes"),
    ("600", "10 minutes"), ("900", "15 minutes"), ("1200", "20 minutes"), ("1800", "30 minutes"),
    ("2700", "45 minutes"), ("3600", "1 hour"), ("7200", "2 hours"), ("0", "Never"),
];
