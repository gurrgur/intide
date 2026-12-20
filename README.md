# Intide

A Windows-style desktop environment built on GTK 4 and libadwaita, running on a fork of [labwc](https://labwc.github.io/).

**Status: experimental preview.** Intide requires its patched `labwc-intide` compositor from this repository; stock labwc runs the shell with Task View and overview-specific features disabled. See [port status and limitations](docs/labwc-port.md) and [CHANGELOG.md](CHANGELOG.md).

## Features

Intide supplies the taskbar, Start menu, notification server and calendar,
StatusNotifier tray, quick settings, wallpaper, lock-screen styling and Settings.
Existing NetworkManager, BlueZ, WirePlumber, UPower, logind and MPRIS integration
remains in the shell. Applications are not bundled.

**Caffeine** pauses automatic lock, screen-off and idle suspend through swayidle's
logind idle-inhibitor support. Manual locking, sleep and lid-close policy stay
unchanged. It stays on across session restarts and reboots until turned off. It
requires swayidle 1.9.1+ and does not cancel commands already dispatched.

Window control uses labwc's native foreign-toplevel Wayland protocol. Taskbar windows can be grouped, activated, minimized and closed.
Monitor membership is available; per-window workspace membership is not.
Current-desktop filtering must not hide windows based on invented metadata.

Compositor-rendered taskbar previews are unavailable. The local compositor fork supplies a native, gesture-driven Task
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
the bundled *Intide Light* / *Intide Dark*, matching libadwaita) and whether the
accent color recolors selections and focus. The header area of KDE apps (Dolphin's toolbar, with the Breeze style)
takes the window frame's title bar colors, active and inactive, so frame and
toolbar read as one surface for every frame style and mode. The shell copies the active scheme
into `~/.config/kdeglobals` (as Plasma does) and broadcasts Plasma's palette
change signal. Qt apps read the same file through Intide's own Qt platform theme
(`QT_QPA_PLATFORMTHEME=intide`, built and installed with Intide), so no Plasma
desktop is needed: the session selects it unless the login manager or
`~/.config/intide/environment` chooses another platform theme. The plugin also
keeps KDE apps' KColorSchemeManager from swapping in Breeze and makes KDE code
re-read kdeglobals after a change, so running KDE apps such as Dolphin follow
light/dark, accent and font changes completely; a color scheme picked inside an
app stays. kdeglobals is shared with
Plasma, so a Plasma session sees the last colors intide applied.
Qt apps get their file dialogs from Qt itself (or from
`xdg-desktop-portal` with `QT_QPA_PLATFORMTHEME=xdgdesktopportal`), not from
KDE's KIO dialogs.

**Intide Win11** is Intide's managed Qt Widgets style when
[KDE Union](https://github.com/KDE/union) and its Breeze base are installed
alongside Intide. It uses the same KDE palette, with connected rounded tabs,
compact toolbars, neutral menu hovers, and softly tinted selections. Intide
sets the style at login; `~/.config/intide/environment` cannot override
`QT_STYLE_OVERRIDE`, `UNION_STYLE_NAME` or `QT_QUICK_CONTROLS_STYLE`. Qt Quick
and Kirigami apps use Union's Qt Quick output (`org.kde.union`) with the same
style. Without Union (including on stock Ubuntu 26.04), Intide leaves Qt's
default widget style in place and still applies the KDE palette.

## Install

Packages are attached to GitHub releases (`labwc-intide`, `intide`, and the Ubuntu `.deb`s). No distribution repository is provided yet.

### Arch Linux (from source)

The compositor build pins stable labwc 0.20.2 and wlroots 0.20.2 with local rounding, decoration, outline, animation and overview patches. Private wlroots is statically linked; the system wlroots is not replaced. See [fractional geometry](docs/labwc-fractional-scaling.md) for the rendering contract.

```sh
cd packaging/arch-labwc
makepkg
```

**Installing `labwc-intide` replaces stock `labwc`; keep a working alternative session available.** Then, after installing the compositor package and Intide's dependencies (`packaging/DEPENDENCIES.md`):

```sh
cd ../arch
makepkg
```

Install the resulting Intide package and choose **intide** at the login screen. Do not switch compositor binaries underneath a running session. Package reference: [labwc-intide README](packaging/arch-labwc/README.md); release notes: [CHANGELOG.md](CHANGELOG.md).

### Ubuntu

See [packaging/ubuntu/README.md](packaging/ubuntu/README.md).

### Build from source

Requires Meson, Ninja, Cargo, a C compiler, Wayland development files and `wayland-scanner`, plus the libraries listed in `packaging/arch/PKGBUILD`: GTK 4, gtk4-layer-shell, libadwaita, WirePlumber, Python/PyGObject (Settings), json-c, cairo, pango, librsvg. `wlopm` and `kanshi` power output and display profiles; `gtklock` locks the session.

```sh
meson setup build-labwc --prefix=/usr
meson compile -C build-labwc
# Optional, after reviewing the staged files:
DESTDIR="$PWD/stage" meson install -C build-labwc
```

The shell, lock screen and session helper are Rust (`crates/`, built through cargo); Settings is Python. A new login is required after installation.

## Session and configuration

- `intide-session` starts labwc with `~/.config/intide/labwc` as its private config
  directory; it does not overwrite `~/.config/labwc`.
- Labwc autostart publishes the session environment and starts
  `intide-session.target`, shell, polkit agent and private kanshi controller.
  Logout stops the services.
- Confirmed display profiles live in `~/.config/intide/labwc/outputs.kanshi`;
  the user's normal kanshi config is untouched. Managed kanshi stops during
  previews, then resumes after Keep or verified rollback.
- Shell preferences remain in `~/.config/intide/shell.json`; desktop light/dark
  appearance uses GSettings as before.
- `~/.config/intide/environment` accepts one `NAME=VALUE` per line, optional quotes
  and `$VAR`/`${VAR}` expansion. It is parsed, never executed. Compositor-owned
  variables cannot be overridden there.
- GTK/Chromium/Gecko session styling remains session-scoped; existing user styles
  are preserved. See [GTK 3 styling notes](docs/gtk3-mousepad.md).

`INTIDE_LABWC_CONFIG` names the owned config directory. A new login is required after installation.

## Tides wallpaper

Fresh installations use **Lowrise** by default. Change it in **Settings → Background → Tides**. Lunation centers the Sun by day and the Moon by night. Lowrise keeps them nearer the water. Almanac maps both bodies onto a 360° panorama (east on the left, south in the middle, west on the right). Disk sizes are illustrative. Light, moon phase and orientation follow the real sky, so a moonless night is possible.

The default location is an offline estimate from the time zone’s representative city. If unavailable, Intide uses the equator and UTC offset. For local sunrise and moonrise, enter latitude and longitude in degrees (north and east positive). Coordinates are saved in `~/.config/intide/shell.json`.

Only **Live** weather contacts [Open-Meteo](https://open-meteo.com/), using `curl` with coordinates rounded to 0.1°. It refreshes every 30 minutes while visible, shares results across displays and falls back to clear after two hours without data. Clear, Overcast, Rain and Snow are offline.

**Automatic** slows movement on battery and stops it at 20% or below, in power-saver mode or with GTK animations disabled. **Static** keeps the sky in sync without animation.

## Shortcuts

Bindings live in `data/labwc/rc.xml` (copied once into the session config).
`intide-ctl ACTION` also invokes shell actions over D-Bus.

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

## Tests

```sh
python3 -m unittest discover -s tests -v   # headless Python tests
cargo test --workspace                      # Rust shell, lock and helper
meson setup build-labwc --prefix=/usr && meson compile -C build-labwc
meson test -C build-labwc --print-errorlogs # native helper and Python checks
```

A passing unit suite does not prove animation, multi-monitor hardware behavior or display recovery; see [labwc-port.md](docs/labwc-port.md) for status and limitations.

## License

Intide is MIT licensed; see [LICENSE](LICENSE). The vendored `labwc/` fork and the changes in `packaging/arch-labwc/0001-intide.patch` are GPL-2.0. Third-party notices are in [NOTICE](NOTICE); contribution guidelines in [CONTRIBUTING.md](CONTRIBUTING.md).
