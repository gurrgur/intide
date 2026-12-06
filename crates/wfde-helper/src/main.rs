//! `wfde-helper`: session-side tools run by wfde-session, its autostart and
//! systemd units, and Settings' display preview.
//!
//! ```text
//! wfde-helper session-env FILE              print export statements
//! wfde-helper qt-has-platformtheme          exit 0 if the Qt plugin is installed
//! wfde-helper theme-init-labwc              labwc palette/font from GSettings (no reload)
//! wfde-helper theme-sync-labwc              the same, then reconfigure labwc
//! wfde-helper labwc query|apply ...         read/edit the labwc profile (see labwc.rs)
//! wfde-helper session-styles enable DATADIR | disable
//! wfde-helper display-init                  create the session's kanshi profiles
//! wfde-helper run-kanshi                    display profile supervisor
//! wfde-helper display-worker                Settings' preview transaction
//! wfde-helper display-profile               kanshi profile for outputs JSON on stdin
//! wfde-helper session-lifetime COMMAND...   run the compositor, own fallback services
//! wfde-helper session-register              (autostart) register with the launcher
//! wfde-helper compositor-priority           (autostart) raise labwc's priority via rtkit
//! ```

mod labwc;
mod lifetime;
mod priority;

use std::collections::HashMap;
use std::path::Path;
use std::process::ExitCode;

use wfde_common::{display, qt_theme, session_env, session_styles, theme};

fn usage() -> ExitCode {
    eprintln!(
        "usage: wfde-helper session-env FILE | qt-has-platformtheme | theme-init-labwc | theme-sync-labwc |\n\
         \x20      labwc query|apply [--dir DIR] [--overview yes|no] [--no-reload] |\n\
         \x20      session-styles enable DATADIR | session-styles disable |\n\
         \x20      display-init | run-kanshi | display-worker | display-profile |\n\
         \x20      session-lifetime COMMAND... | session-register | compositor-priority"
    );
    ExitCode::from(2)
}

fn session_env_cmd(file: &str) -> ExitCode {
    let text = match std::fs::read(file) {
        Ok(bytes) => match String::from_utf8(bytes) {
            Ok(t) => t,
            Err(e) => {
                eprintln!("wfde-session: cannot read {file}: {e}");
                String::new()
            }
        },
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(e) => {
            eprintln!("wfde-session: cannot read {file}: {e}");
            String::new()
        }
    };
    let environ: HashMap<String, String> = std::env::vars().collect();
    let (variables, warnings) = session_env::parse(&text, &environ);
    for w in warnings {
        eprintln!("wfde-session: {file}: {w}");
    }
    println!("{}", session_env::shell(&variables));
    ExitCode::SUCCESS
}

fn errors_to_code(errors: Vec<String>) -> ExitCode {
    for e in &errors {
        eprintln!("wfde: session styling: {e}");
    }
    if errors.is_empty() { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    match args.as_slice() {
        ["session-env", file] => session_env_cmd(file),
        ["qt-has-platformtheme"] => {
            if qt_theme::platform_theme_available() { ExitCode::SUCCESS } else { ExitCode::FAILURE }
        }
        ["theme-init-labwc"] => match theme::initialize_labwc_palette() {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("WFDE labwc palette initialization failed: {e}");
                ExitCode::FAILURE
            }
        },
        ["theme-sync-labwc"] => match theme::sync_labwc(theme::is_dark(), true) {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("WFDE labwc theme sync failed: {e}");
                ExitCode::FAILURE
            }
        },
        ["labwc", rest @ ..] => labwc::run(rest),
        ["session-styles", "enable", datadir] => {
            if !Path::new(datadir).is_dir() {
                return errors_to_code(vec![format!("{datadir} not found")]);
            }
            errors_to_code(session_styles::enable(Path::new(datadir), None, None, None))
        }
        ["session-styles", "disable"] => errors_to_code(session_styles::disable(None, None)),
        ["display-init"] => match display::init(false) {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("wfde: display profiles: {e}");
                ExitCode::FAILURE
            }
        },
        ["run-kanshi"] => match display::run_kanshi() {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("wfde: display controller: {e}");
                ExitCode::FAILURE
            }
        },
        ["display-profile"] => {
            let mut input = String::new();
            let _ = std::io::Read::read_to_string(&mut std::io::stdin(), &mut input);
            let outputs: Vec<serde_json::Value> = match serde_json::from_str(&input) {
                Ok(o) => o,
                Err(e) => {
                    eprintln!("wfde-helper display-profile: {e}");
                    return ExitCode::from(2);
                }
            };
            match display::profile(&outputs) {
                Ok((_, text)) => {
                    print!("{text}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("wfde-helper display-profile: {e}");
                    ExitCode::FAILURE
                }
            }
        }
        ["display-worker"] => {
            display::worker();
            ExitCode::SUCCESS
        }
        ["session-register"] => match lifetime::register() {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("wfde-session: {e}");
                ExitCode::FAILURE
            }
        },
        ["compositor-priority"] => match priority::run() {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                // Best effort: without rtkit labwc runs at normal priority.
                eprintln!("wfde: compositor priority: {e}");
                ExitCode::FAILURE
            }
        },
        ["session-lifetime", command @ ..] if !command.is_empty() => lifetime::supervise(command),
        _ => usage(),
    }
}
