# WFDE — experimental labwc desktop

This branch (`experimental/labwc`) ports WFDE's Windows-style GTK 4 / libadwaita
desktop from Wayfire to [labwc](https://labwc.github.io/).
**The port is experimental and not feature-equivalent yet.** See
[port status and limitations](docs/labwc-port.md) before installing.

## Desktop

WFDE supplies the taskbar, Start menu, notification server and calendar,
StatusNotifier tray, quick settings, wallpaper, lock-screen styling and Settings.
Existing NetworkManager, BlueZ, WirePlumber, UPower, logind and MPRIS integration
remains in the shell. Applications are not bundled.

**Caffeine** pauses automatic lock, screen-off and idle suspend through swayidle's
logind idle-inhibitor support. Manual locking, sleep and lid-close policy stay
unchanged. It stays on across session restarts and reboots until turned off. It
requires swayidle 1.9.1+ and does not cancel commands already dispatched.

Window control uses labwc's native foreign-toplevel Wayland protocol rather than
Wayfire's IPC. Taskbar windows can be grouped, activated, minimized and closed.
Monitor membership is available; per-window workspace membership is not.
Current-desktop filtering must not hide windows based on invented metadata.

The old Wayfire plugins are retained as reference, **not loaded by labwc**.
Compositor-rendered taskbar previews and custom Wayfire snapping remain
unavailable. The local compositor fork supplies a native, gesture-driven Task
View; [overview behavior, configuration and limits](docs/labwc-overview-port.md)
are documented separately. Stock/older compositors keep Task View disabled. Hovering a running taskbar icon instead opens a scrollable list of
its windows: click a title to restore/focus it, or its Close button to close it.
It retains the 300ms opening delay, 200ms app-switch dwell and 400ms leave grace.
Native labwc decorations are rounded Win11 frames with Win11 metrics and SVG
captions; selected CSD apps can get outline-only frames, and windows animate as
they open, close, minimize and maximize. Alt+Tab uses a themed thumbnail
switcher. Display management uses native output previews plus private kanshi
profiles; recovery limits are documented rather than hidden.

## Qt and KDE apps

Qt and KDE apps follow light/dark mode too, while they run. Settings → Colors →
*Qt and KDE apps* picks the KDE color scheme for each mode (any `.colors` file
in `~/.local/share/color-schemes` or `/usr/share/color-schemes`; default:
the bundled *WFDE Light* / *WFDE Dark*, matching libadwaita) and whether the
accent color recolors selections and focus. The header area of KDE apps (Dolphin's toolbar, with the Breeze style)
takes the window frame's title bar colors, active and inactive, so frame and
toolbar read as one surface for every frame style and mode. The shell copies the active scheme
into `~/.config/kdeglobals` (as Plasma does) and broadcasts Plasma's palette
change signal. Qt apps read the same file through WFDE's own Qt platform theme
(`QT_QPA_PLATFORMTHEME=wfde`, built and installed with WFDE), so no Plasma
desktop is needed: the session selects it unless the login manager or
`~/.config/wfde/environment` chooses another platform theme. The plugin also
keeps KDE apps' KColorSchemeManager from swapping in Breeze and makes KDE code
re-read kdeglobals after a change, so running KDE apps such as Dolphin follow
light/dark, accent and font changes completely; a color scheme picked inside an
app stays. kdeglobals is shared with
Plasma, so a Plasma session sees the last colors wfde applied.
Qt apps get their file dialogs from Qt itself (or from
`xdg-desktop-portal` with `QT_QPA_PLATFORMTHEME=xdgdesktopportal`), not from
KDE's KIO dialogs.

**WFDE Win11** is WFDE's managed Qt Widgets style when
[KDE Union](https://github.com/KDE/union) and its Breeze base are installed
alongside WFDE. It uses the same KDE palette, with connected rounded tabs,
compact toolbars, neutral menu hovers, and softly tinted selections. WFDE
sets the style at login; `~/.config/wfde/environment` cannot override
`QT_STYLE_OVERRIDE`, `UNION_STYLE_NAME` or `QT_QUICK_CONTROLS_STYLE`. Qt Quick
and Kirigami apps use Union's Qt Quick output (`org.kde.union`) with the same
style. Without Union (including on stock Ubuntu 26.04), WFDE leaves Qt's
default widget style in place and still applies the KDE palette.

## Build local Arch packages

The compositor build pins stable labwc 0.20.2 and wlroots 0.20.2, with local
rounding, decoration, outline, animation and overview patches.
Private wlroots is statically linked; system shared wlroots is not replaced.
See [fractional geometry](docs/labwc-fractional-scaling.md)
for the rendering contract and isolated regression commands.

```sh
cd packaging/arch-labwc
makepkg
```

See [package notes](packaging/arch-labwc/README.md) for exact pins and local
patches.
Building does not install anything. **Installing this package replaces
stock labwc or the earlier `labwc-pr3767` package; keep a working alternative
session available.** Local patches remain experimental.

After deliberately installing the compositor package and WFDE's dependencies:

```sh
cd ../arch
makepkg
```

Install the resulting WFDE package and choose **wfde** at the login screen.
Do not switch compositor binaries underneath a running session.

Generic source build from the repository root (requires Meson, Ninja, C/C++ compiler, Wayland development
files and `wayland-scanner`):

```sh
meson setup build-labwc --prefix=/usr -Dplugin=false
meson compile -C build-labwc
# Optional, after reviewing the staged files:
DESTDIR="$PWD/stage" meson install -C build-labwc
```

The shell, lock screen and session helper are Rust (`crates/`, built by meson
through cargo); Settings is Python. Building needs cargo. Runtime dependencies
are listed in `packaging/arch/PKGBUILD`: GTK 4, gtk4-layer-shell, libadwaita,
WirePlumber and Python/PyGObject (Settings) are required. `wlopm` supplies output
power control for swayidle; `kanshi` manages confirmed display profiles;
`gtklock` performs session locking/PAM authentication.
Old Ubuntu/Wayfire packaging is historical and has not been ported on this branch.

## Session and configuration

- `wfde-session` starts labwc with `~/.config/wfde/labwc` as its private config
  directory; it does not overwrite `~/.config/labwc` or migrate `wayfire.ini`.
- Labwc autostart publishes the session environment and starts
  `wfde-session.target`, shell, polkit agent and private kanshi controller.
  Logout stops the services.
- Confirmed display profiles live in `~/.config/wfde/labwc/outputs.kanshi`;
  the user's normal kanshi config is untouched. Managed kanshi stops during
  previews, then resumes after Keep or verified rollback.
- Shell preferences remain in `~/.config/wfde/shell.json`; desktop light/dark
  appearance uses GSettings as before.
- `~/.config/wfde/environment` accepts one `NAME=VALUE` per line, optional quotes
  and `$VAR`/`${VAR}` expansion. It is parsed, never executed. Compositor-owned
  variables cannot be overridden there.
- GTK/Chromium/Gecko session styling remains session-scoped; existing user styles
  are preserved. See [GTK 3 styling notes](docs/gtk3-mousepad.md).

`WFDE_COMPOSITOR=labwc` selects the native backend. `WFDE_LABWC_CONFIG` names the
owned config directory. A new login is required after installation.

## Shortcuts

Bindings live in `data/labwc/rc.xml` (copied once into the session config).
`wfde-ctl ACTION` also invokes shell actions over D-Bus.

| Shortcut | Action |
| --- | --- |
| Super | Start |
| Super+S / A / N | Search / Quick settings / Notification center |
| Super+R / I / L | Run / Settings / Lock |
| Super+E, Ctrl+Alt+T | File manager, terminal |
| Alt+Tab / Alt+Shift+Tab | Native labwc window switching |
| Alt+F4 | Close |
| Super+D | Native show desktop |
| Super+Left / Right | Native edge snapping |
| Super+Up / Down | Maximize / Unmaximize |
| Super+Ctrl+Left / Right | Switch desktop |
| Print / Super+Shift+S | Screenshot / region screenshot |
| Volume / brightness / media keys | Shell actions with OSD |

## Checks

See [input-to-presentation latency findings](docs/labwc-latency.md) for the
current labwc/wlroots scheduling investigation and measurement limits.

```sh
python3 -m unittest discover -s tests -v
meson compile -C build-labwc
meson test -C build-labwc --print-errorlogs
```

Old `native_task_preview.py`, Wayfire rendering tests and bundled-plugin checks
test the retained Wayfire implementation, not labwc. A passing unit suite does
not prove animation, multi-monitor hardware behavior or display recovery.
