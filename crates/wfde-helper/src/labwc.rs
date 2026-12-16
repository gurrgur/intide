//! `wfde-helper labwc query|apply`: the single editor of the labwc profile
//! for other processes (the Python Settings app).
//!
//! ```text
//! wfde-helper labwc query [--dir DIR] [--overview yes|no]
//!     → {"revision": "...", "options": {"section/key": "value" | null, ...},
//!        "supported": ["section/key", ...],
//!        "outline_rules": [["pattern", true], ...],
//!        "app_rules": [{"identifier": "...", "frame": "...", "titlebar": "...", "vrr": "...", "tearing": "...",
//!                       "touchpad_scroll": 1.0, "outline_radius": null}, ...],
//!        "tablets": [{"name": "...", "output": "", "rotate": 0, "mouse_emulation": false,
//!                     "relative": false, "sensitivity": 1.0, "min_pressure": 0.0,
//!                     "max_pressure": 1.0}, ...],
//!        "touch_outputs": [["touch device", "output"], ...]}
//! wfde-helper labwc apply [--dir DIR] [--overview yes|no] [--no-reload] [--dry-run]
//!     stdin: {"revision": "...", "set": [["section/key", "value"], ...],
//!             "remove": ["section/key", ...], "outline_rules": [["pattern", true], ...],
//!             "app_rules": [{"identifier": "...", "frame": "outline", ...}, ...]}
//!             "tablets": [{"name": "...", ...}, ...],
//!             "touch_outputs": [["touch device", "output or \"\""], ...]}
//!     (missing app rule settings are "default", a missing touchpad_scroll 1.0,
//!      a missing or null outline_radius the theme's;
//!      "tablets" replaces every per-device entry, missing fields are defaults;
//!      an empty touch output clears the mapping)
//!     → {"result": "ok"} or
//!       {"result": "error", "kind": "invalid|unsupported|missing|io", "error": "..."}
//!
//! `revision` (from `query`) makes `apply` refuse a profile changed since it
//! was read. `--dry-run` validates the request without writing.
//! ```
//!
//! All changes of one `apply` are validated, then written together; a profile
//! changed since it was read is never overwritten.

use std::io::Read;
use std::path::PathBuf;
use std::process::ExitCode;

use serde_json::{Map, Value, json};
use wfde_common::labwc_config::{self, AppRule, Error, LabwcConfig, TabletDevice};

struct Options {
    dir: Option<PathBuf>,
    overview: Option<bool>,
    reload: bool,
    dry_run: bool,
}

fn parse(args: &[&str]) -> Result<Options, String> {
    let mut o = Options { dir: None, overview: None, reload: true, dry_run: false };
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match *a {
            "--dir" => o.dir = Some(PathBuf::from(it.next().ok_or("--dir needs a path")?)),
            "--overview" => {
                o.overview = Some(match *it.next().ok_or("--overview needs yes or no")? {
                    "yes" => true,
                    "no" => false,
                    other => return Err(format!("--overview: expected yes or no, got {other}")),
                })
            }
            "--no-reload" => o.reload = false,
            "--dry-run" => o.dry_run = true,
            other => return Err(format!("unknown argument {other}")),
        }
    }
    Ok(o)
}

fn open(o: &Options) -> Result<LabwcConfig, Error> {
    let dir = o.dir.clone().unwrap_or_else(labwc_config::config_dir);
    LabwcConfig::open_at(&dir, o.overview)
}

fn error_json(e: &Error) -> Value {
    let kind = match e {
        Error::Invalid(_) => "invalid",
        Error::Unsupported(_) => "unsupported",
        Error::Missing(_) => "missing",
        Error::Changed | Error::Io(_) => "io",
    };
    json!({"result": "error", "kind": kind, "error": e.to_string()})
}

fn reply(v: Value, ok: bool) -> ExitCode {
    println!("{v}");
    if ok { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}

fn query(o: &Options) -> Result<Value, Error> {
    let c = open(o)?;
    let mut options = Map::new();
    let mut supported = Vec::new();
    for (section, key) in LabwcConfig::option_keys() {
        let name = format!("{section}/{key}");
        if c.supports(section, key) {
            supported.push(Value::String(name.clone()));
        }
        options.insert(name, c.get(section, key).map(Value::String).unwrap_or(Value::Null));
    }
    let rules: Vec<Value> = c.outline_rules()?.into_iter().map(|(p, e)| json!([p, e])).collect();
    let app_rules: Vec<Value> = c
        .app_rules()?
        .into_iter()
        .map(|r| {
            let mut m = Map::new();
            m.insert("identifier".into(), Value::String(r.identifier.clone()));
            for (f, v) in &r.values {
                m.insert(f.clone(), Value::String(v.clone()));
            }
            m.insert("touchpad_scroll".into(), json!(r.touchpad_scroll));
            m.insert("outline_radius".into(), json!(r.outline_radius));
            Value::Object(m)
        })
        .collect();
    let tablets: Vec<Value> = c
        .tablets()
        .into_iter()
        .map(|d| {
            json!({"name": d.name, "output": d.output, "rotate": d.rotate, "mouse_emulation": d.mouse_emulation,
                   "relative": d.relative, "sensitivity": d.sensitivity, "min_pressure": d.min_pressure,
                   "max_pressure": d.max_pressure})
        })
        .collect();
    let touch: Vec<Value> = c.touch_outputs().into_iter().map(|(d, o)| json!([d, o])).collect();
    Ok(json!({"revision": c.revision(), "options": options, "supported": supported, "outline_rules": rules,
              "app_rules": app_rules, "tablets": tablets, "touch_outputs": touch}))
}

fn split(name: &str) -> Result<(&str, &str), Error> {
    name.split_once('/').ok_or_else(|| Error::Invalid(format!("Expected section/key, got {name}")))
}

fn apply(o: &Options, request: &Value) -> Result<(), Error> {
    let mut c = open(o)?;
    let invalid = |m: &str| Error::Invalid(m.to_owned());
    if let Some(revision) = request.get("revision").and_then(Value::as_str) {
        if revision != c.revision() {
            return Err(Error::Io("Labwc configuration changed; reopen Settings and retry".into()));
        }
    }
    if let Some(set) = request.get("set") {
        for item in set.as_array().ok_or_else(|| invalid("set: expected a list"))? {
            let (Some(name), Some(value)) = (item.get(0).and_then(Value::as_str), item.get(1)) else {
                return Err(invalid("set: expected [\"section/key\", value] pairs"));
            };
            let value = match value {
                Value::String(s) => s.clone(),
                Value::Bool(b) => b.to_string(),
                Value::Number(n) => n.to_string(),
                _ => return Err(invalid("set: values must be strings, numbers or booleans")),
            };
            let (section, key) = split(name)?;
            c.set(section, key, value)?;
        }
    }
    if let Some(remove) = request.get("remove") {
        for name in remove.as_array().ok_or_else(|| invalid("remove: expected a list"))? {
            let (section, key) = split(name.as_str().ok_or_else(|| invalid("remove: expected names"))?)?;
            c.remove(section, key)?;
        }
    }
    if let Some(rules) = request.get("outline_rules") {
        let rules: Vec<(String, bool)> = rules
            .as_array()
            .ok_or_else(|| invalid("outline_rules: expected a list"))?
            .iter()
            .map(|r| match (r.get(0).and_then(Value::as_str), r.get(1).and_then(Value::as_bool)) {
                (Some(p), Some(e)) => Ok((p.to_owned(), e)),
                _ => Err(invalid("outline_rules: expected [\"pattern\", enabled] pairs")),
            })
            .collect::<Result<_, _>>()?;
        c.set_outline_rules(&rules)?;
    }
    if let Some(rules) = request.get("app_rules") {
        let mut parsed = Vec::new();
        for r in rules.as_array().ok_or_else(|| invalid("app_rules: expected a list"))? {
            let obj = r.as_object().ok_or_else(|| invalid("app_rules: expected objects"))?;
            let id = obj.get("identifier").and_then(Value::as_str).ok_or_else(|| invalid("app_rules: every rule needs an identifier"))?;
            let mut rule = AppRule::new(id);
            for (k, v) in obj {
                if k == "identifier" {
                    continue;
                }
                if k == "touchpad_scroll" {
                    rule.touchpad_scroll = v.as_f64().ok_or_else(|| invalid("app_rules: touchpad_scroll must be a number"))?;
                    continue;
                }
                if k == "outline_radius" {
                    rule.outline_radius = match v {
                        Value::Null => None,
                        v => Some(v.as_u64().and_then(|r| u32::try_from(r).ok())
                            .ok_or_else(|| invalid("app_rules: outline_radius must be a whole number or null"))?),
                    };
                    continue;
                }
                let v = v.as_str().ok_or_else(|| invalid("app_rules: settings must be strings"))?;
                rule.set(k, v);
            }
            parsed.push(rule);
        }
        c.set_app_rules(&parsed)?;
    }
    if let Some(tablets) = request.get("tablets") {
        let parsed = tablets
            .as_array()
            .ok_or_else(|| invalid("tablets: expected a list"))?
            .iter()
            .map(parse_tablet)
            .collect::<Result<Vec<_>, _>>()?;
        c.set_tablets(&parsed)?;
    }
    if let Some(touch) = request.get("touch_outputs") {
        for item in touch.as_array().ok_or_else(|| invalid("touch_outputs: expected a list"))? {
            match (item.get(0).and_then(Value::as_str), item.get(1).and_then(Value::as_str)) {
                (Some(device), Some(output)) => c.set_touch_output(device, output)?,
                _ => return Err(invalid("touch_outputs: expected [\"device\", \"output\"] pairs")),
            }
        }
    }
    if o.dry_run {
        return Ok(());
    }
    c.save_with(o.reload)
}

fn parse_tablet(v: &Value) -> Result<TabletDevice, Error> {
    let invalid = |m: String| Error::Invalid(m);
    let obj = v.as_object().ok_or_else(|| invalid("tablets: expected objects".into()))?;
    let name = obj.get("name").and_then(Value::as_str).ok_or_else(|| invalid("tablets: every tablet needs a name".into()))?;
    let mut d = TabletDevice::new(name);
    for (k, v) in obj {
        let wrong = |kind: &str| invalid(format!("tablets: {k} must be {kind}"));
        match k.as_str() {
            "name" => {}
            "output" => d.output = v.as_str().ok_or_else(|| wrong("a string"))?.to_owned(),
            "rotate" => {
                d.rotate = v.as_u64().and_then(|r| u16::try_from(r).ok()).ok_or_else(|| wrong("0, 90, 180 or 270"))?
            }
            "mouse_emulation" => d.mouse_emulation = v.as_bool().ok_or_else(|| wrong("a boolean"))?,
            "relative" => d.relative = v.as_bool().ok_or_else(|| wrong("a boolean"))?,
            "sensitivity" => d.sensitivity = v.as_f64().ok_or_else(|| wrong("a number"))?,
            "min_pressure" => d.min_pressure = v.as_f64().ok_or_else(|| wrong("a number"))?,
            "max_pressure" => d.max_pressure = v.as_f64().ok_or_else(|| wrong("a number"))?,
            _ => return Err(invalid(format!("tablets: unknown setting {k}"))),
        }
    }
    Ok(d)
}

pub fn run(args: &[&str]) -> ExitCode {
    let Some((command, rest)) = args.split_first() else {
        eprintln!("usage: wfde-helper labwc query|apply [--dir DIR] [--overview yes|no] [--no-reload]");
        return ExitCode::from(2);
    };
    let o = match parse(rest) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("wfde-helper labwc: {e}");
            return ExitCode::from(2);
        }
    };
    match *command {
        "query" => match query(&o) {
            Ok(v) => reply(v, true),
            Err(e) => reply(error_json(&e), false),
        },
        "apply" => {
            let mut input = String::new();
            if let Err(e) = std::io::stdin().read_to_string(&mut input) {
                return reply(error_json(&Error::Io(e.to_string())), false);
            }
            let request: Value = match serde_json::from_str(&input) {
                Ok(v @ Value::Object(_)) => v,
                _ => return reply(error_json(&Error::Invalid("Expected a JSON object on stdin".into())), false),
            };
            match apply(&o, &request) {
                Ok(()) => reply(json!({"result": "ok"}), true),
                Err(e) => reply(error_json(&e), false),
            }
        }
        other => {
            eprintln!("wfde-helper labwc: unknown command {other}");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn query_and_apply() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join("rc.xml"), "<labwc_config/>").unwrap();
        let o = Options { dir: Some(dir.path().to_owned()), overview: Some(false), reload: false, dry_run: false };
        apply(&o, &json!({"set": [["labwc/corner_radius", 6], ["input/tap_to_click", true], ["input/xkb_layout", "us,de"]],
                          "outline_rules": [["code", true]]})).unwrap();
        let q = query(&o).unwrap();
        assert_eq!(q["options"]["labwc/corner_radius"], "6");
        assert_eq!(q["options"]["input/tap_to_click"], "true");
        assert_eq!(q["options"]["input/xkb_layout"], "us,de");
        assert!(q["options"]["overview/enabled"].is_null());
        assert!(!q["supported"].as_array().unwrap().contains(&json!("overview/enabled")));
        assert_eq!(q["outline_rules"], json!([["code", true]]));
        apply(&o, &json!({"remove": ["labwc/corner_radius"]})).unwrap();
        assert!(query(&o).unwrap()["options"]["labwc/corner_radius"].is_null());
        let e = apply(&o, &json!({"set": [["labwc/switcher_style", "bogus"]]})).unwrap_err();
        assert_eq!(error_json(&e)["kind"], "invalid");
        let e = apply(&o, &json!({"set": [["core/nope", 1]]})).unwrap_err();
        assert_eq!(error_json(&e)["kind"], "unsupported");
        // A stale revision is refused.
        let revision = query(&o).unwrap()["revision"].as_str().unwrap().to_owned();
        std::fs::write(dir.path().join("environment"), "A=b\n").unwrap();
        assert!(apply(&o, &json!({"revision": revision, "set": [["labwc/corner_radius", 4]]})).is_err());
        // A dry run writes nothing.
        let dry = Options { dry_run: true, ..o };
        apply(&dry, &json!({"set": [["labwc/corner_radius", 4]]})).unwrap();
        let o = Options { dry_run: false, ..dry };
        assert!(query(&o).unwrap()["options"]["labwc/corner_radius"].is_null());
        // A failed batch writes nothing.
        let e = apply(&o, &json!({"set": [["labwc/corner_radius", 3], ["core/nope", 1]]}));
        assert!(e.is_err());
        assert!(query(&o).unwrap()["options"]["labwc/corner_radius"].is_null());
    }

    #[test]
    fn tablets_and_touch_outputs() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join("rc.xml"), "<labwc_config/>").unwrap();
        let o = Options { dir: Some(dir.path().to_owned()), overview: Some(false), reload: false, dry_run: false };
        apply(&o, &json!({"tablets": [{"name": "Pen", "output": "DP-2", "rotate": 90, "max_pressure": 0.75}],
                          "touch_outputs": [["Finger", "DP-2"]]}))
        .unwrap();
        let q = query(&o).unwrap();
        assert_eq!(q["tablets"][0]["name"], "Pen");
        assert_eq!(q["tablets"][0]["output"], "DP-2");
        assert_eq!(q["tablets"][0]["rotate"], 90);
        assert_eq!(q["tablets"][0]["max_pressure"], 0.75);
        assert_eq!(q["tablets"][0]["min_pressure"], 0.0);
        assert_eq!(q["touch_outputs"], json!([["Finger", "DP-2"]]));
        for bad in [json!({"tablets": [{"name": "Pen", "rotate": 45}]}), json!({"tablets": [{"name": "Pen", "bogus": 1}]}),
                    json!({"tablets": [{"rotate": 0}]}), json!({"touch_outputs": [["Finger"]]})] {
            assert_eq!(error_json(&apply(&o, &bad).unwrap_err())["kind"], "invalid");
        }
        apply(&o, &json!({"tablets": [], "touch_outputs": [["Finger", ""]]})).unwrap();
        let q = query(&o).unwrap();
        assert_eq!(q["tablets"], json!([]));
        assert_eq!(q["touch_outputs"], json!([]));
    }
}
