//! Session environment variables from `~/.config/wfde/environment`.
//!
//! wfde-session loads the file before starting the compositor, so the
//! variables reach the compositor (e.g. `WLR_RENDERER=vulkan`) and, through
//! wfde-session-start, the session services and the apps started from the
//! shell.
//!
//! Format, one variable per line:
//!
//! ```text
//! # comment
//! WLR_RENDERER=vulkan
//! export MOZ_ENABLE_WAYLAND=1        # "export" is optional
//! PATH=$HOME/.local/bin:${PATH}      # $VAR and ${VAR} are expanded
//! GREETING="hello world"             # quotes are removed
//! LITERAL='$NOT_EXPANDED'            # single quotes: no expansion
//! ```
//!
//! Nothing is executed: the file is parsed and printed as shell-quoted export
//! statements for wfde-session to evaluate. Variables the session itself owns
//! are refused with a warning (shown in the journal).

use std::collections::HashMap;

use regex::{Captures, Regex};

/// The session sets these, or they select WFDE's policy; overriding them breaks the session.
const RESERVED: &[&str] = &[
    "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_SESSION_ID", "DBUS_SESSION_BUS_ADDRESS",
    "WFDE_WAYFIRE_CONFIG", "WFDE_LABWC_CONFIG", "WFDE_COMPOSITOR", "WFDE_SESSION_VARS", "WAYFIRE_SOCKET",
    "QT_STYLE_OVERRIDE", "UNION_STYLE_NAME", "QT_QUICK_CONTROLS_STYLE",
];
const RESERVED_PREFIXES: &[&str] = &["WAYFIRE_", "LABWC_"];

fn reserved(name: &str) -> bool {
    RESERVED.contains(&name) || RESERVED_PREFIXES.iter().any(|p| name.starts_with(p))
}

/// `(variables, warnings)` for the file's contents, expanding against `environ`.
pub fn parse(text: &str, environ: &HashMap<String, String>) -> (Vec<(String, String)>, Vec<String>) {
    let name_re = Regex::new(r"^[A-Za-z_][A-Za-z0-9_]*$").unwrap();
    let var_re = Regex::new(r"\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))").unwrap();
    let mut env = environ.clone();
    let mut result = Vec::new();
    let mut warnings = Vec::new();
    for (index, raw) in text.lines().enumerate() {
        let number = index + 1;
        let mut line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if let Some(rest) = line.strip_prefix("export ") {
            line = rest.trim_start();
        }
        let Some((name, value)) = line.split_once('=') else {
            warnings.push(format!("line {number}: expected NAME=VALUE, ignored"));
            continue;
        };
        let (name, mut value) = (name.trim(), value.trim().to_owned());
        if !name_re.is_match(name) {
            warnings.push(format!("line {number}: expected NAME=VALUE, ignored"));
            continue;
        }
        if reserved(name) {
            warnings.push(format!("line {number}: {name} is managed by the wfde session, ignored"));
            continue;
        }
        let quoted = |v: &str, q: char| v.len() >= 2 && v.starts_with(q) && v.ends_with(q);
        if quoted(&value, '\'') {
            value = value[1..value.len() - 1].to_owned();
        } else {
            if quoted(&value, '"') {
                value = value[1..value.len() - 1].to_owned();
            }
            value = var_re
                .replace_all(&value, |c: &Captures<'_>| {
                    let var = c.get(1).or_else(|| c.get(2)).unwrap().as_str();
                    env.get(var).cloned().unwrap_or_default()
                })
                .into_owned();
        }
        env.insert(name.to_owned(), value.clone());
        result.push((name.to_owned(), value));
    }
    (result, warnings)
}

/// POSIX shell quoting (Python's `shlex.quote`).
pub fn shell_quote(value: &str) -> String {
    if !value.is_empty()
        && value.chars().all(|c| c.is_ascii_alphanumeric() || "@%+=:,./-_".contains(c))
    {
        return value.to_owned();
    }
    format!("'{}'", value.replace('\'', "'\"'\"'"))
}

/// Shell statements exporting the variables, plus WFDE_SESSION_VARS listing them.
pub fn shell(variables: &[(String, String)]) -> String {
    let mut lines: Vec<String> =
        variables.iter().map(|(n, v)| format!("export {n}={}", shell_quote(v))).collect();
    let mut names: Vec<&str> = Vec::new();
    for (n, _) in variables {
        if !names.contains(&n.as_str()) {
            names.push(n);
        }
    }
    lines.push(format!("export WFDE_SESSION_VARS={}", shell_quote(&names.join(" "))));
    lines.join("\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_and_quotes() {
        let env: HashMap<String, String> = [("HOME".to_owned(), "/home/u".to_owned()), ("PATH".to_owned(), "/bin".to_owned())].into();
        let text = "# c\nWLR_RENDERER=vulkan\nexport A=\"x y\"\nPATH=$HOME/bin:${PATH}\nL='$HOME'\nbad line\nLABWC_X=1\nA=again\n";
        let (vars, warnings) = parse(text, &env);
        assert_eq!(vars, vec![
            ("WLR_RENDERER".into(), "vulkan".into()),
            ("A".into(), "x y".into()),
            ("PATH".into(), "/home/u/bin:/bin".into()),
            ("L".into(), "$HOME".into()),
            ("A".into(), "again".into()),
        ]);
        assert_eq!(warnings.len(), 2);
        let out = shell(&vars);
        assert!(out.contains("export A='x y'"));
        assert!(out.contains("export L='$HOME'"));
        assert!(out.ends_with("export WFDE_SESSION_VARS='WLR_RENDERER A PATH L'"));
        assert_eq!(shell_quote("it's"), "'it'\"'\"'s'");
    }
}
