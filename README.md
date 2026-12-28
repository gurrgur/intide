# Intide

A familiar and elegant Wayland desktop built on GTK 4, libadwaita, and a patched fork of [labwc](https://labwc.github.io/).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/desktop-dark.webp">
  <source media="(prefers-color-scheme: light)" srcset="docs/media/desktop-light.webp">
  <img src="docs/media/desktop-dark.webp" alt="Intide desktop with the Start menu open">
</picture>

**Experimental preview.** Requires the patched `labwc-intide` compositor from this repo; stock `labwc` runs with Task View and overview features disabled. See [port status](docs/labwc-port.md) and [CHANGELOG.md](CHANGELOG.md).

## Features

Intide ships the taskbar, Start menu, quick settings, notification center and calendar, StatusNotifier tray, wallpaper, lock-screen styling, and Settings (with NetworkManager, BlueZ, WirePlumber, UPower, logind, and MPRIS integration). Applications are not bundled.

The `labwc-intide` fork adds rounded Win11 frames with SVG captions, opt-in outline frames for CSD apps, window animations, a themed thumbnail Alt+Tab switcher, [fractional scaling](docs/labwc-fractional-scaling.md), and a native gesture-driven [Task View](docs/labwc-overview-port.md). It also ships latency patches across labwc and its private wlroots: opt-in late repaint scheduling (`compositorRenderBudget`, `clientRenderBudget`), opt-in independent DRM cursor updates (`WLR_DRM_ASYNC_CURSOR=1`), and best-effort `rtkit` priority for the compositor. Taskbar window control uses foreign-toplevel (hovering a running icon opens a window list); display profiles use private `kanshi` configs; Caffeine inhibits idle lock and suspend via `swayidle` 1.9.1+ and persists across reboots.

![Native Task View](docs/media/overview.webp)

## Qt and KDE apps

Qt and KDE apps follow light/dark mode, accent color, and fonts live without Plasma. Intide writes `~/.config/kdeglobals` and runs its own Qt platform theme (`QT_QPA_PLATFORMTHEME=intide`), matching KDE header toolbars to the active window frame. With [KDE Union](https://github.com/KDE/union) installed, Intide applies its **Intide Win11** style to Qt Widgets and Qt Quick/Kirigami apps; without it (including stock Ubuntu 26.04), Qt keeps its default style with the KDE palette.

## Icons

The **Intide** icon theme has thin symbolic icons for the shell, Settings and common app actions. It is the default in Intide sessions unless you have chosen another one, which you can do in Settings under Themes & fonts. **Intide-Dark** has the same drawings and follows dark mode by itself. Qt and KDE apps get the same drawings in toolbars and menus. App icons and names they lack come from Papirus or Adwaita; folders and the icon of Dolphin are the pale orange ones of Papirus. To change a drawing, edit [`tools/icon-theme/glyphs.py`](tools/icon-theme/glyphs.py) and run `tools/icon-theme/build.py` (needs Inkscape, rsvg-convert and Pillow); the result is checked in.

## Install

Prebuilt Arch and Ubuntu `.deb` packages are on [GitHub Releases](https://github.com/gurrgur/intide/releases).

### Arch Linux (from source)

`labwc-intide` pins `labwc` 0.20.2 with a statically linked `wlroots` 0.20.2 (system `wlroots` is untouched). **Installing it replaces stock `labwc`**, so keep a fallback session and don't swap binaries under a running session.

```sh
cd packaging/arch-labwc && makepkg   # build compositor; install with sudo pacman -U
cd ../arch && makepkg                # after installing compositor + deps, build intide and install with sudo pacman -U
```

See [packaging/DEPENDENCIES.md](packaging/DEPENDENCIES.md) and [packaging/arch-labwc/README.md](packaging/arch-labwc/README.md).

### Ubuntu

See [packaging/ubuntu/README.md](packaging/ubuntu/README.md).

### Build from source

Requires Meson, Ninja, Cargo, a C/C++ compiler, Wayland dev files, and the libraries in [packaging/DEPENDENCIES.md](packaging/DEPENDENCIES.md) (including Qt 6 private headers for the Qt platform theme).

```sh
meson setup build-labwc --prefix=/usr
meson compile -C build-labwc
DESTDIR="$PWD/stage" meson install -C build-labwc   # optional staging
```

The shell, lock screen, and session helper are Rust (`crates/`); Settings is Python. Log out and back in after installing.

## Configuration

- `~/.config/intide/labwc` (`INTIDE_LABWC_CONFIG`): private `labwc` config; `~/.config/labwc` is untouched.
- `~/.config/intide/labwc/outputs.kanshi`: saved display profiles, separate from your own `kanshi` config.
- `~/.config/intide/shell.json`: shell preferences (light/dark mode uses GSettings).
- `~/.config/intide/environment`: `NAME=VALUE` session overrides (parsed, never executed).
- GTK, Chromium, and Gecko styles are session-scoped; see [GTK 3 styling notes](docs/gtk3-mousepad.md).

## Shortcuts

Defined in [`data/labwc/rc.xml`](data/labwc/rc.xml); shell actions also run via `intide-ctl ACTION`.

| Shortcut | Action |
| --- | --- |
| `Super` | Start menu |
| `Super+S` / `A` / `N` | Search / Quick settings / Notification center |
| `Super+W` / `Super+Tab` | Task View |
| `Super+R` / `I` / `L` | Run / Settings / Lock |
| `Super+E`, `Ctrl+Alt+T` | File manager, terminal |
| `Ctrl+Shift+Escape` | Task manager |
| `Super+Ctrl+O` | Touch keyboard |
| `Ctrl+Alt+Delete` | Power menu |
| `Alt+Tab` / `Alt+Shift+Tab` | Window switcher |
| `Alt+F4` | Close window |
| `Super+D` | Show desktop |
| `Super+Left` / `Right` | Edge snap |
| `Super+Up` / `Down` | Maximize / Unmaximize |
| `Super+Ctrl+Left` / `Right` | Switch desktop |
| `Print` / `Super+Shift+S` | Screenshot / region |
| Volume / brightness / media | Shell actions with OSD |

## Tests

```sh
python3 -m unittest discover -s tests -v
cargo test --workspace
meson test -C build-labwc --print-errorlogs
```

## License

MIT ([LICENSE](LICENSE)). The vendored `labwc/` fork and [`packaging/arch-labwc/0001-intide.patch`](packaging/arch-labwc/0001-intide.patch) are GPL-2.0. See [NOTICE](NOTICE), [CONTRIBUTING.md](CONTRIBUTING.md), and [SECURITY.md](SECURITY.md).
