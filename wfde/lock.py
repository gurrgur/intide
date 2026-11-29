"""wfde-lock: the lock screen, Windows 11 style, on top of gtklock.

gtklock does the locking (ext-session-lock) and the password check (PAM).
This wrapper generates its layout and stylesheet from the desktop settings
(wallpaper, accent color, clock format, avatar and name) and starts it:

- At first only the wallpaper, a large clock and the date are shown.
- Any key or click reveals the user's picture, name and password field.
- After 30 seconds without input the form hides again.

Extra arguments are passed on to gtklock (e.g. -p for preview mode).
"""

import html
import os
import shutil
import subprocess
import sys

from gi.repository import Gio, GLib

from wfde.common import theme
from wfde.common.config import Config

FALLBACK_WALLPAPERS = ("/usr/share/backgrounds/gnome/adwaita-d.jpg",
                       "/usr/share/backgrounds/gnome/adwaita-l.jpg",
                       "/usr/share/backgrounds/default.png")


def _css_url(path):
    return 'url("file://' + path.replace("\\", "\\\\").replace('"', '\\"') + '")'


def _wallpaper(cfg):
    path = os.path.expanduser(cfg.lookup("appearance.wallpaper") or "")
    if path and os.path.isfile(path):
        return path
    if path:  # a wallpaper is set but missing: don't guess, use the color
        return None
    return next((p for p in FALLBACK_WALLPAPERS if os.path.isfile(p)), None)


def _avatar():
    user = GLib.get_user_name()
    for p in (f"/var/lib/AccountsService/icons/{user}", os.path.expanduser("~/.face")):
        if os.path.isfile(p) and os.access(p, os.R_OK):
            return p
    return None


def _user_name():
    name = GLib.get_real_name()
    return name if name and name != "Unknown" else GLib.get_user_name()


def _use_24h():
    try:
        return Gio.Settings.new("org.gnome.desktop.interface").get_string("clock-format") != "12h"
    except GLib.Error:
        return True


def _gtk3_theme():
    for name in ("adw-gtk3-dark", "Adwaita-dark"):
        dirs = [os.path.expanduser("~/.themes"), os.path.expanduser("~/.local/share/themes")]
        dirs += [os.path.join(d, "themes") for d in GLib.get_system_data_dirs()]
        if any(os.path.isdir(os.path.join(d, name, "gtk-3.0")) for d in dirs):
            return name
    return "Adwaita"


def layout(name, has_avatar):
    """GtkBuilder (GTK 3) layout. gtklock looks up the widgets by id, so all
    ids and signal handlers of its built-in layout have to be present."""
    initial = html.escape((name or "?")[:1].upper())
    avatar_child = "" if has_avatar else (
        f'<child><object class="GtkLabel" id="avatar-initial"><property name="name">avatar-initial</property>'
        f'<property name="label">{initial}</property><property name="hexpand">1</property>'
        f'<property name="vexpand">1</property></object></child>')
    return f"""<?xml version="1.0" encoding="UTF-8"?>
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
        <property name="label">{html.escape(name)}</property>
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
"""


def stylesheet(wallpaper, color, avatar, accent):
    bg = f"{_css_url(wallpaper)}" if wallpaper else "none"
    avatar_bg = f"background-image: {_css_url(avatar)};" if avatar else ""
    return f"""/* generated by wfde-lock */
window {{
  background-color: {color};
  background-image:
    linear-gradient(to bottom, rgba(0, 0, 0, 0.30), rgba(0, 0, 0, 0.05) 45%, rgba(0, 0, 0, 0.40)),
    {bg};
  background-size: cover;
  background-position: center;
  color: #ffffff;
}}

#window-box {{
  margin: 0;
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
"""


def write_files():
    cfg = Config.get()
    base = os.path.join(GLib.get_user_runtime_dir(), "wfde-lock")
    os.makedirs(base, mode=0o700, exist_ok=True)
    name = _user_name()
    avatar = _avatar()
    accent = theme.ACCENT_HEX.get(theme.accent(), theme.ACCENT_HEX["blue"])
    files = {
        "layout.ui": layout(name, avatar is not None),
        "style.css": stylesheet(_wallpaper(cfg), cfg.lookup("appearance.wallpaper_color") or "#1c3f6e",
                                avatar, accent),
    }
    clock = "%H:%M" if _use_24h() else "%-I:%M"
    files["config.ini"] = "\n".join([
        "[main]",
        f"gtk-theme={_gtk3_theme()}",
        f"style={os.path.join(base, 'style.css')}",
        f"layout={os.path.join(base, 'layout.ui')}",
        f"time-format={clock}",
        "date-format=%A, %B %-d",
        "start-hidden=true",
        "idle-hide=true",
        "idle-timeout=30",
        "follow-focus=true",
        "",
    ])
    for fname, text in files.items():
        with open(os.path.join(base, fname), "w") as f:
            f.write(text)
    return os.path.join(base, "config.ini")


def lock_args(args):
    """gtklock arguments plus the lock-state notifications the shell's sleep
    guard waits for. An explicit -L/-U from the caller wins."""
    if "-p" in args:
        return args  # preview mode must not release a real sleep inhibitor
    has = lambda names: any(a in names or a.startswith(names[1] + "=") for a in args)
    extra = []
    if not has(("-L", "--lock-command")):
        extra += ["-L", f"{shutil.which('wfde-ctl') or 'wfde-ctl'} lock-ready"]
    if not has(("-U", "--unlock-command")):
        extra += ["-U", f"{shutil.which('wfde-ctl') or 'wfde-ctl'} lock-released"]
    return args + extra


def main():
    args = sys.argv[1:]
    if not shutil.which("gtklock"):
        print("wfde-lock: gtklock is not installed", file=sys.stderr)
        return 1
    if "-p" not in args and subprocess.run(["pgrep", "-x", "gtklock"], capture_output=True).returncode == 0:
        return 0  # already locked
    config = write_files()
    args = lock_args(args)
    if "-p" not in args and "-d" not in args and "--daemonize" not in args:
        args = ["-d"] + args
    os.execvp("gtklock", ["gtklock", "-c", config] + args)


if __name__ == "__main__":
    sys.exit(main())
