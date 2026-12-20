//! intide-lock: the lock screen, Windows 11 style, on top of gtklock.
//!
//! gtklock does the locking (ext-session-lock) and the password check (PAM).
//! This wrapper generates its layout and stylesheet from the desktop settings
//! (wallpaper, accent color, clock format, avatar and name) and starts it:
//!
//! - At first only the wallpaper, a large clock and the date are shown.
//! - Any key or click reveals the user's picture, name and password field.
//! - After 30 seconds without input the form hides again.
//!
//! Extra arguments are passed on to gtklock (e.g. -p for preview mode).

use std::os::unix::fs::DirBuilderExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode, Stdio};

use gio::prelude::*;
use intide_common::config::Config;
use intide_common::{paths, theme};

const FALLBACK_WALLPAPERS: &[&str] = &[
    "/usr/share/backgrounds/gnome/adwaita-d.jpg",
    "/usr/share/backgrounds/gnome/adwaita-l.jpg",
    "/usr/share/backgrounds/default.png",
];

fn css_url(path: &str) -> String {
    format!("url(\"file://{}\")", path.replace('\\', "\\\\").replace('"', "\\\""))
}

fn escape(text: &str) -> String {
    glib::markup_escape_text(text).to_string()
}

fn wallpaper(config: &Config) -> Option<String> {
    // Never flash a previously selected picture while Tides is rendering.
    if config.bool("appearance.wallpaper_solid") || intide_tides::mode(config).is_some() {
        return None;
    }
    let raw = config.string("appearance.wallpaper");
    let path = match raw.strip_prefix('~') {
        Some(rest) => format!("{}{rest}", paths::home().display()),
        None => raw.clone(),
    };
    if !path.is_empty() {
        // A wallpaper is set but missing: don't guess, use the color.
        return Path::new(&path).is_file().then_some(path);
    }
    FALLBACK_WALLPAPERS.iter().find(|p| Path::new(p).is_file()).map(|p| p.to_string())
}

fn avatar() -> Option<String> {
    let user = glib::user_name().to_string_lossy().into_owned();
    [format!("/var/lib/AccountsService/icons/{user}"), paths::home().join(".face").to_string_lossy().into_owned()]
        .into_iter()
        .find(|p| std::fs::File::open(p).is_ok() && Path::new(p).is_file())
}

fn user_name() -> String {
    let real = glib::real_name().to_string_lossy().into_owned();
    if real.is_empty() || real == "Unknown" { glib::user_name().to_string_lossy().into_owned() } else { real }
}

fn use_24h() -> bool {
    theme::settings().map_or(true, |s| s.string("clock-format") != "12h")
}

fn gtk3_theme() -> &'static str {
    let mut dirs = vec![paths::home().join(".themes"), paths::xdg_data_home().join("themes")];
    dirs.extend(glib::system_data_dirs().into_iter().map(|d| d.join("themes")));
    for name in ["adw-gtk3-dark", "Adwaita-dark"] {
        if dirs.iter().any(|d| d.join(name).join("gtk-3.0").is_dir()) {
            return name;
        }
    }
    "Adwaita"
}

/// GtkBuilder (GTK 3) layout. gtklock looks up the widgets by id, so all ids
/// and signal handlers of its built-in layout have to be present.
pub fn layout(name: &str, has_avatar: bool) -> String {
    let initial = escape(&name.chars().next().map(|c| c.to_uppercase().to_string()).unwrap_or_else(|| "?".into()));
    let avatar_child = if has_avatar {
        String::new()
    } else {
        format!(
            "<child><object class=\"GtkLabel\" id=\"avatar-initial\"><property name=\"name\">avatar-initial</property>\
             <property name=\"label\">{initial}</property><property name=\"hexpand\">1</property>\
             <property name=\"vexpand\">1</property></object></child>"
        )
    };
    let name = escape(name);
    format!(r#"<?xml version="1.0" encoding="UTF-8"?>
<interface>
 <object class="GtkBox" id="window-box">
  <property name="name">window-box</property>
  <property name="orientation">vertical</property>
  <property name="hexpand">1</property>
  <property name="vexpand">1</property>
  <child>
   <object class="GtkBox" id="info-box">
    <property name="name">info-box</property>
    <property name="orientation">vertical</property>
    <property name="halign">center</property>
    <property name="valign">start</property>
    <child>
     <object class="GtkBox" id="time-box">
      <property name="name">time-box</property>
      <property name="orientation">vertical</property>
      <property name="halign">center</property>
      <child><object class="GtkLabel" id="clock-label"><property name="name">clock-label</property></object></child>
      <child><object class="GtkLabel" id="date-label"><property name="name">date-label</property></object></child>
     </object>
    </child>
   </object>
  </child>
  <child>
   <object class="GtkRevealer" id="body-revealer">
    <!-- Map the entry before gtklock forwards the wake-up key, not on an animation frame. -->
    <property name="transition-type">none</property>
    <property name="reveal-child">0</property>
    <property name="halign">center</property>
    <property name="valign">center</property>
    <property name="vexpand">1</property>
    <child>
     <object class="GtkBox" id="login-box">
      <property name="name">login-box</property>
      <property name="orientation">vertical</property>
      <property name="halign">center</property>
      <child>
       <object class="GtkBox" id="avatar">
        <property name="name">avatar</property>
        <property name="halign">center</property>
        {avatar_child}
       </object>
      </child>
      <child>
       <object class="GtkLabel" id="user-name">
        <property name="name">user-name</property>
        <property name="label">{name}</property>
        <property name="halign">center</property>
       </object>
      </child>
      <child>
       <object class="GtkGrid" id="body-grid">
        <property name="name">body-grid</property>
        <property name="halign">center</property>
        <property name="row-spacing">10</property>
        <property name="column-spacing">6</property>
        <child>
         <object class="GtkLabel" id="input-label">
          <property name="name">input-label</property>
          <property name="label">Password</property>
          <property name="no-show-all">1</property>
          <property name="visible">0</property>
         </object>
         <packing><property name="left-attach">0</property><property name="top-attach">3</property></packing>
        </child>
        <child>
         <object class="GtkEntry" id="input-field">
          <property name="name">input-field</property>
          <property name="width-request">272</property>
          <property name="visibility">0</property>
          <property name="caps-lock-warning">0</property>
          <property name="input-purpose">password</property>
          <property name="placeholder-text">Password</property>
          <property name="secondary-icon-name">view-reveal-symbolic</property>
          <signal name="icon-release" handler="window_pw_toggle_vis"/>
          <signal name="activate" handler="window_pw_check"/>
         </object>
         <packing><property name="left-attach">0</property><property name="top-attach">0</property></packing>
        </child>
        <child>
         <object class="GtkButton" id="unlock-button">
          <property name="name">unlock-button</property>
          <property name="tooltip-text">Sign in</property>
          <signal name="clicked" handler="window_pw_check"/>
          <child><object class="GtkImage"><property name="icon-name">go-next-symbolic</property></object></child>
         </object>
         <packing><property name="left-attach">1</property><property name="top-attach">0</property></packing>
        </child>
        <child>
         <object class="GtkRevealer" id="message-revealer">
          <property name="transition-type">none</property>
          <property name="no-show-all">1</property>
          <child>
           <object class="GtkScrolledWindow" id="message-scrolled-window">
            <property name="hscrollbar-policy">never</property>
            <property name="max-content-height">256</property>
            <property name="propagate-natural-height">1</property>
            <child><object class="GtkViewport"><child>
             <object class="GtkBox" id="message-box">
              <property name="orientation">vertical</property>
              <property name="homogeneous">1</property>
             </object>
            </child></object></child>
           </object>
          </child>
         </object>
         <packing><property name="left-attach">0</property><property name="top-attach">1</property><property name="width">2</property></packing>
        </child>
        <child>
         <object class="GtkBox">
          <property name="halign">center</property>
          <property name="orientation">vertical</property>
          <child><object class="GtkLabel" id="warning-label"><property name="name">warning-label</property></object></child>
          <child><object class="GtkLabel" id="error-label"><property name="name">error-label</property></object></child>
         </object>
         <packing><property name="left-attach">0</property><property name="top-attach">2</property><property name="width">2</property></packing>
        </child>
       </object>
      </child>
     </object>
    </child>
   </object>
  </child>
 </object>
</interface>
"#)
}

pub fn stylesheet(wallpaper: Option<&str>, color: &str, avatar: Option<&str>, accent: &str) -> String {
    let bg = wallpaper.map(css_url).unwrap_or_else(|| "none".into());
    let avatar_bg = avatar.map(|a| format!("background-image: {};", css_url(a))).unwrap_or_default();
    format!(r#"/* generated by intide-lock */
window {{
  background-color: {color};
  background-image: {bg};
  background-size: cover;
  background-position: center;
  color: #ffffff;
}}

#window-box {{
  margin: 0;
  background-image: linear-gradient(to bottom, rgba(0, 0, 0, 0.30), rgba(0, 0, 0, 0.05) 45%, rgba(0, 0, 0, 0.40));
}}

window.focused:not(.hidden) #window-box {{
  background-color: rgba(0, 0, 0, 0.42);
}}

/* Keep the total height small: the lock surface must match the output size
 * exactly, and content taller than the screen is a protocol error. All of
 * this fits in 600 logical pixels. */
#info-box {{
  margin-top: 56px;
}}

#clock-label {{
  font-size: 104px;
  font-weight: 600;
  color: #ffffff;
  text-shadow: 0 2px 16px rgba(0, 0, 0, 0.35);
}}

#date-label {{
  font-size: 24px;
  font-weight: 500;
  color: #ffffff;
  text-shadow: 0 1px 8px rgba(0, 0, 0, 0.45);
}}

#window-box.compact #info-box {{ margin-top: 16px; }}
#window-box.compact #clock-label {{ font-size: 68px; }}
#window-box.compact #date-label {{ font-size: 18px; }}

#login-box {{
  margin-bottom: 24px;
}}

#avatar {{
  min-width: 148px;
  min-height: 148px;
  border-radius: 9999px;
  background-color: rgba(255, 255, 255, 0.18);
  {avatar_bg}
  background-size: cover;
  background-position: center;
  box-shadow: 0 6px 24px rgba(0, 0, 0, 0.35);
  margin-bottom: 14px;
}}

#avatar-initial {{
  font-size: 72px;
  font-weight: 300;
  color: #ffffff;
}}

#user-name {{
  font-size: 28px;
  font-weight: 600;
  color: #ffffff;
  text-shadow: 0 1px 8px rgba(0, 0, 0, 0.45);
  margin-bottom: 18px;
}}

#input-field {{
  min-height: 38px;
  padding: 0 12px;
  border-radius: 6px;
  border: 1px solid rgba(255, 255, 255, 0.16);
  border-bottom: 2px solid {accent};
  background-color: rgba(28, 28, 28, 0.62);
  color: #ffffff;
  caret-color: #ffffff;
  box-shadow: none;
  font-size: 15px;
}}

#input-field:focus {{
  background-color: rgba(20, 20, 20, 0.78);
}}

#input-field image {{
  color: rgba(255, 255, 255, 0.7);
}}

#unlock-button {{
  min-width: 38px;
  min-height: 38px;
  padding: 0;
  border-radius: 6px;
  border: none;
  background-image: none;
  background-color: {accent};
  color: #ffffff;
  box-shadow: none;
}}

#unlock-button:hover {{
  background-image: linear-gradient(rgba(255, 255, 255, 0.12), rgba(255, 255, 255, 0.12));
}}

#unlock-button:active {{
  background-image: linear-gradient(rgba(0, 0, 0, 0.12), rgba(0, 0, 0, 0.12));
}}

#error-label {{
  color: #ffffff;
  font-weight: 600;
  text-shadow: 0 1px 8px rgba(0, 0, 0, 0.6);
}}

#warning-label {{
  color: #fce100;
  text-shadow: 0 1px 8px rgba(0, 0, 0, 0.6);
}}

#message-box label {{
  color: #ffffff;
}}
"#)
}

fn write_files() -> std::io::Result<PathBuf> {
    let config = Config::get();
    let base = glib::user_runtime_dir().join("intide-lock");
    std::fs::DirBuilder::new().recursive(true).mode(0o700).create(&base)?;
    let name = user_name();
    let avatar = avatar();
    let accent = theme::accent_hex(&theme::accent());
    let color = config.string("appearance.wallpaper_color");
    let color = if color.is_empty() { "#1c3f6e".to_owned() } else { color };
    std::fs::write(base.join("layout.ui"), layout(&name, avatar.is_some()))?;
    std::fs::write(base.join("style.css"), stylesheet(wallpaper(&config).as_deref(), &color, avatar.as_deref(), accent))?;
    let clock = if use_24h() { "%H:%M" } else { "%-I:%M" };
    let ini = [
        "[main]".to_owned(),
        format!("gtk-theme={}", gtk3_theme()),
        format!("style={}", base.join("style.css").display()),
        format!("layout={}", base.join("layout.ui").display()),
        format!("time-format={clock}"),
        "date-format=%A, %B %-d".into(),
        "start-hidden=true".into(),
        "idle-hide=true".into(),
        "idle-timeout=30".into(),
        "follow-focus=true".into(),
        String::new(),
    ]
    .join("\n");
    let path = base.join("config.ini");
    std::fs::write(&path, ini)?;
    Ok(path)
}

/// gtklock arguments plus the lock-state notifications the shell's sleep
/// guard waits for. An explicit -L/-U from the caller wins.
pub fn lock_args(mut args: Vec<String>) -> Vec<String> {
    if args.iter().any(|a| a == "-p") {
        return args; // preview mode must not release a real sleep inhibitor
    }
    let has = |short: &str, long: &str| args.iter().any(|a| a == short || a == long || a.starts_with(&format!("{long}=")));
    let ctl = paths::which("intide-ctl").map(|p| p.to_string_lossy().into_owned()).unwrap_or_else(|| "intide-ctl".into());
    let (lock, unlock) = (has("-L", "--lock-command"), has("-U", "--unlock-command"));
    if !lock {
        args.extend(["-L".into(), format!("{ctl} lock-ready")]);
    }
    if !unlock {
        args.extend(["-U".into(), format!("{ctl} lock-released")]);
    }
    args
}

fn tides_module() -> Option<PathBuf> {
    const MODULE: &str = "libintide_lock_tides.so";
    let path = if option_env!("INTIDE_INSTALLED_LIBEXEC_DIR").is_none() && std::env::var_os("INTIDE_LIBEXEC_DIR").is_none() {
        // Plain Cargo builds put the module next to the executable.
        std::env::current_exe().ok()?.with_file_name(MODULE)
    } else {
        paths::libexec_dir().join(MODULE)
    };
    (path.is_absolute() && path.is_file()).then_some(path)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    // For tests: the GtkBuilder layout gtklock would get, without locking.
    if args.first().map(String::as_str) == Some("--print-layout") {
        print!("{}", layout(args.get(1).map(String::as_str).unwrap_or("User"), false));
        return ExitCode::SUCCESS;
    }
    if paths::which("gtklock").is_none() {
        eprintln!("intide-lock: gtklock is not installed");
        return ExitCode::FAILURE;
    }
    let preview = args.iter().any(|a| a == "-p");
    if !preview && Command::new("pgrep").args(["-x", "gtklock"]).stdout(Stdio::null()).status().is_ok_and(|s| s.success()) {
        return ExitCode::SUCCESS; // already locked
    }
    let config = match write_files() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("intide-lock: {e}");
            return ExitCode::FAILURE;
        }
    };
    let mut args = lock_args(args);
    if !preview && !args.iter().any(|a| a == "-d" || a == "--daemonize") {
        args.insert(0, "-d".into());
    }
    let mut lock = Command::new("gtklock");
    if intide_tides::mode(&Config::get()).is_some() {
        // Scope the GTK3 module to this process, not gtklock's child commands.
        if let Some(module) = tides_module() {
            lock.arg(format!("--gtk-module={}", module.display()));
        } else {
            eprintln!("intide-lock: Tides module unavailable, using the background color");
        }
    }
    let err = lock.arg("-c").arg(&config).args(&args).exec();
    eprintln!("intide-lock: cannot run gtklock: {err}");
    ExitCode::FAILURE
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn args() {
        let a = lock_args(vec![]);
        assert!(a.contains(&"-L".to_owned()) && a.contains(&"-U".to_owned()));
        assert_eq!(lock_args(vec!["-p".into()]), vec!["-p"]);
        let a = lock_args(vec!["--lock-command=x".into()]);
        assert!(!a.contains(&"-L".to_owned()));
    }

    #[test]
    fn templates() {
        let l = layout("Ana <B>", false);
        assert!(l.contains("Ana &lt;B&gt;"));
        assert!(l.contains("avatar-initial"));
        assert!(l.contains("id=\"input-field\""));
        let c = stylesheet(Some("/a \"b\".png"), "#123456", None, "#3584e4");
        assert!(c.contains("url(\"file:///a \\\"b\\\".png\")"));
        assert!(c.contains("border-bottom: 2px solid #3584e4;"));
    }
}
