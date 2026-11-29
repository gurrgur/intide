# wfde — a Windows-style desktop on Wayfire

A desktop environment for [Wayfire](https://wayfire.org) 0.11 that works like
Windows 10 and looks like Windows 11: a taskbar with Start, window buttons,
tray and quick settings, plus a Settings app. Apps (file manager, terminal,
...) are not part of it; use whatever you like.

Everything you see is GTK 4 + libadwaita, so scrolling with a touchpad feels
like any GTK 4 app: kinetic, at the speed set in Settings.

[Labwc design backports](docs/wayfire-backports.md) bring updated open/close
motion and per-monitor-combination layout recall to this Wayfire branch.
Optional [render budgets](docs/render-budgets.md) schedule client callbacks and
composition ahead of the same presentation target.
[Event tracing](docs/event-tracing.md) records client callbacks/commits and
compositor activity, including pointer/cursor updates, as a Perfetto timeline.

## What's in it

**Session** — `wfde` in the login screen's session list. It starts Wayfire
with its own config (`~/.config/wfde/wayfire.ini`), publishes the session
environment to systemd and D-Bus, and starts the session services as systemd
user units (`wfde-session.target`): the shell, a polkit agent and the XDG
autostart apps. Portals: GTK for dialogs and settings, wlr for screenshots and
screen sharing (`wfde-portals.conf`). Logging out stops it all.

Session environment variables go in `~/.config/wfde/environment`, one
`NAME=VALUE` per line (`#` comments, optional quotes, `$VAR`/`${VAR}` expanded,
single quotes literal). They apply to Wayfire and to everything started in the
session, from the next login on, without touching other desktops:

```sh
# ~/.config/wfde/environment
WLR_RENDERER=vulkan
PATH=$HOME/.local/bin:$PATH
```

The file is parsed, never executed. Variables the session owns
(`WAYLAND_DISPLAY`, `DBUS_SESSION_BUS_ADDRESS`, `WAYFIRE_*`, …) are refused
with a warning in the journal.

**Taskbar** (one per monitor). Every item reaches the screen edges (Fitts'
law): push the pointer into the bottom edge and click, or into the bottom-left
corner for Start and the bottom-right corner for Show desktop.
Over a fullscreen window the taskbar is hidden; Super (or any flyout: quick
settings, notification center, Win+X, Run) brings it back with the flyout,
like on Windows.
- Start button with a theme-aware matte Wayfire mark (or distribution logo),
  Task View button (Wayfire overview)
- Window buttons: pinned and running apps grouped per app, Windows 11 style
  running/active indicator. Single-window buttons toggle focus/restore and
  minimize; clicking a multi-window group cycles through its open windows.
  Middle click or Shift+click opens a
  new window. Right click: jump list with the app's actions, pin/unpin, close.
  Drag pinned buttons to reorder. Minimize/restore animate into the button
  (with the `kinetic` plugin), except while Task View is active.
- Hover any running app button for 300 ms to see live, compositor-rendered window
  cards; click a card to restore/focus that window. A 400 ms grace period bridges
  the button-to-preview gap. With a preview open, resting on another running-app
  button for 200 ms switches to it (reusing the open popup and animating its
  position/size); merely crossing a button on the way to the cards does not.
  Resting on an icon with no running windows animates the popup closed.
  Cards that do not fit the screen width scroll horizontally (mouse wheel or
  touchpad; 64 windows maximum), with a scrollbar below them. Minimized windows
  show their last contents at reduced opacity, as in Task View, and stay
  minimized until their card is clicked; windows without contents show a generic
  window icon. Previews are hover-controlled: clicking a running-app button neither
  opens nor dismisses them, for single windows and groups alike.
  Previews require the updated `wfde` compositor plugin and a **new session**
  after installation; restarting only the shell does not load the new endpoint.
  Cards follow the shell's light/dark flyout palette, rounded borders and shadow,
  with matching 250 ms opening / 120 ms dismissal motion (disabled with GTK animations).
  Each card has a separate close button; closing requests only that window and updates
  remaining cards/pages in place. Forced cancellation, lock, disconnect and output
  teardown remain immediate. Textures stay bounded and scale-aware.
- Option: never combine (one button per window, with titles), centered icons,
  buttons only on the monitor/desktop where the window is.
- System tray (StatusNotifierItem) with the ^ overflow, app menus included.
- Network / volume / battery icons → **quick settings**: Wi-Fi (network list,
  password entry), Bluetooth (devices), airplane mode, power mode, night
  light, **dark mode**, do not disturb, **Caffeine**; brightness and volume
  sliders, output device and per-app volume, media controls, battery.
- Clock → **notification center + calendar**. Notifications are a full
  `org.freedesktop.Notifications` server: banners bottom-right (paused while
  hovered, suppressed for fullscreen apps and do-not-disturb), actions, images,
  history.
- Show desktop strip at the far right.

**Start menu** — all apps A–Z (click a letter to jump), pinned apps grid
(right click to pin/unpin, drag to reorder), typing searches apps, settings
pages and offers to run the text as a command; the best match shows its
actions. User menu (lock, sign out), folders, settings, power (sleep,
hibernate, shut down, restart).

**Caffeine** in the taskbar tray's **Quick Settings** popup temporarily prevents
automatic screen-off, idle locking and idle suspend. Manual lock,
Sleep/Hibernate and lid-close policy remain unchanged; no power settings are
saved. Turning it off or exiting the shell releases its inhibitors. Errors
leave the toggle off and show a message. Requires the updated `wfde` compositor
plugin to be loaded (an older running plugin reports Caffeine unavailable).
It uses a connection-owned Wayfire idle inhibitor and a logind **idle-only**
inhibitor, not a blanket sleep/lid inhibitor.

**Wayfire 0.11 limitation:** changing idle/display-off settings, hotplugging
outputs, or reloading the idle plugin can recreate display timers despite an
existing inhibitor. Toggle Caffeine off and on afterward; its On state does
not guarantee display inhibition across those compositor changes.

**Also**: Win+X power user menu (also right click on Start), Run dialog,
volume/brightness OSD, wallpaper with desktop right-click menu, Bluetooth
pairing prompts, idle lock/suspend (swayidle), night light (gammastep).

**Lock screen** (`wfde-lock`) — Windows 11 style: your wallpaper with a
large clock and the date; any key or click shows your picture, name and the
password field, which hides again after 30 seconds. It's gtklock (which does
the locking and the PAM password check) with a generated layout and
stylesheet that follow the wallpaper, accent color and clock format.

While a lock is pending, the compositor covers the desktop with an opaque
blank and takes input away from it; the lock surfaces draw on top. A sleep
request waits (logind delay inhibitor) until the locker reports the session
locked, so resuming from sleep cannot reveal the desktop before the lock
screen.

**Settings app** (`wfde-settings [page]`)

| | |
|---|---|
| System | Display (drag to arrange monitors, resolution, refresh rate, scale, orientation, VRR, HDR, "Keep these display settings?" countdown, night light), Sound (devices, volumes, app mixer), Notifications, Power & battery, Multitasking, About |
| Bluetooth & devices | Bluetooth (pair, connect, remove), Mouse, Touchpad (tap, scroll speed, natural scrolling, ...), Keyboard (layouts, repeat, Caps Lock, compose) |
| Network & internet | Wi-Fi (networks, known networks), status, Ethernet, airplane mode, VPN |
| Personalization | Background, Colors (light/dark, accent color, transparency, Qt/KDE color schemes), Themes & fonts (with outline-only apps: pick a window to give apps with their own title bar just the outline, rounded corners and shadow), Taskbar, Start |
| Apps | Default apps, Startup apps |
| Accounts, Time & language, Accessibility | name and picture, time zone, clock format, language, text size, pointer size |

Input settings use Wayfire's live config reload. Display changes instead use
verified native output IPC: hardware rejection (including unsupported VRR or
HDR) is reported, not treated as success. *High dynamic range* switches the
output to a 10-bit BT.2020/PQ signal for HDR video; SDR windows are
tone-mapped onto it, and the switch stays unavailable where the display or
renderer reports no HDR support. **Keep changes** saves accepted settings to
`~/.config/wfde/wayfire.ini`; Revert, the countdown, or client disconnection
restores the previous native output state. The compositor also enforces a
20-second preview timeout. Display control requires the updated `wfde` plugin;
after installing it, start a new session rather than reloading a running
compositor during a display change. `wlr-randr` is used only to read monitors.
Mirrored/sleeping outputs must be unmirrored/awakened before editing them.

Shell settings live in `~/.config/wfde/shell.json`. Light/dark mode and the accent color are the
standard GNOME settings, so GTK, libadwaita, Firefox, Chromium/Electron and
the Wayfire window decorations follow them.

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
`~/.config/wfde/environment` chooses another platform theme. KDE apps also need
`[UiSettings] ColorScheme` in kdeglobals, pointing at a `.colors` file with the
same accent and title bar colors; the shell generates that file, so
KColorSchemeManager does not fall back to Breeze. kdeglobals is shared with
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

### Application appearance

Settings uses an app-local palette and caption glyphs matching windeco's Win11
style: 46px-wide controls as tall as the headerbar, like Windows 11's tall title
bars. Window and Close-button corners use an 8px radius when
floating; maximized corners are square. Native headerbar metrics, system
light/dark mode and accent colors are retained; high contrast uses libadwaita's
original styling. No global GTK CSS is installed for other apps.

GTK 3 and GTK 4 / libadwaita apps that draw their own title bar get Windows 11
caption buttons and corners (`gtk3-session.css`, `gtk4-session.css`): 46px wide
and as tall as the headerbar (like Windows 11's tall title bars, Chrome and
Firefox), no gaps, flush with the top-right corner, 10px glyphs centred in the
headerbar's text colour, 10%/20% hover/press, red Close hover, and 8px window
corners (square when maximized, tiled or fullscreen; GTK 3 rounds only the top,
since its apps don't clip their content to a rounded bottom). GTK's caption-only
titlebar shrinks to 30px (23px maximized). GTK 3 centres its window buttons in
code, so there they take the standard 46px headerbar height.

Chromium and Google Chrome (Appearance → Mode: **GTK**, "Use system title bar"
off) get Windows 11 caption buttons: 45px wide, 1px apart, flush right, as tall as
the tab strip, 10px glyphs, red Close hover. Chromium can't round its bottom
corners (hard-coded), so its own frame is made square with no border or shadow,
and windeco's outline mode (`outline_views`, which lists Chromium and Chrome's
stable, beta and dev app IDs on Wayland and XWayland) rounds all four corners and
draws the outline and shadow. Chromium-based browsers paint their frame from GTK
style contexts, GTK 4 on Wayland and GTK 3 on X11/XWayland (or with
`--gtk-version=3`); `chromium.css` is imported for both, and its rules only match
nodes with Chromium's `.chromium` class, which real GTK widgets never carry.

Installed web apps (app IDs like `chrome-<id>-Default`, `msedge-…`, `brave-…`)
are outlined by prefix rules in `outline_views`. Their title bar is lower than
the tab strip, so Chromium scales the caption buttons down to fit; the glyphs
stay centred. Web apps that use Window Controls Overlay (Teams, Outlook) are
drawn without GTK by Chromium, so their own caption buttons stay. With vertical
tabs the buttons sit in the taller toolbar row, centred with a few pixels above
and below: Chromium styles both layouts from the same GTK nodes.

Firefox and Thunderbird keep their own frame (no windeco) and get the same
caption buttons, following Firefox on Windows: 46px wide, no gaps, as tall as
the tab strip (`mozilla-chrome.css`, via each profile's `userChrome.css`).
Their window corners come from the GTK 3 theme, so `gtk3-session.css` gives GTK 3
CSD windows 8px top corners, and `widget.gtk.rounded-bottom-corners.enabled` makes
Gecko round its bottom corners with the same radius.

Zotero is Gecko too, but ignores both `userChrome.css` and `user.js` (tested with
Zotero 10), so its own round caption buttons stay. It is in `outline_views`:
windeco draws its outline and rounds its bottom corners.

All of this applies only inside a WFDE session (`wfde.common.session_styles`).
`wfde-session` writes `gtk-4.0.css`, `gtk-3.0.css` and `mozilla.css` into
`$XDG_RUNTIME_DIR/wfde/`, each importing an installed stylesheet, and removes them
when the session ends. Apps reach them through one marked `@import` at the top of:

- `~/.config/gtk-{3,4}.0/gtk.css`: added at login, removed at logout. After a
  crash the import points at a runtime file that no longer exists, so other
  desktops get only a GTK warning until the next WFDE login cleans it up.
- `chrome/userChrome.css` of every profile listed in Firefox's and Thunderbird's
  `profiles.ini`: kept, since Gecko silently skips the missing file elsewhere.
  Their `user.js` gets two marked prefs: `userChrome.css` support and rounded
  bottom corners. The latter also applies in other desktops, with their radius.

Other lines are kept; symlinked files are left alone. Restart apps to pick up
changes. Snap and Flatpak builds of Firefox can't read the runtime directory.

Preview Settings from this checkout (close any already running Settings instance first):

```sh
WFDE_DATA_DIR="$PWD/data" bin/wfde-settings
```

For a real GTK3 example, `wfde-mousepad [FILES...]` launches Mousepad with a
temporary WFDE theme based on adw-gtk3. Existing Mousepad windows and global GTK
settings are untouched. Your existing font, DPI and scale settings are preserved;
opened and saved documents are real files. Appearance is selected at launch.
From this checkout:

```sh
WFDE_DATA_DIR="$PWD/data" bin/wfde-mousepad
```

Requires Mousepad and adw-gtk3. See [GTK3 styling notes](docs/gtk3-mousepad.md).

Runtime chrome checks use a disposable headless Wayfire compositor:
`python tests/settings_chrome_gtk4.py`. They check native headerbar heights,
large fonts, 1×/2× scaling, and maximized corner widget picking.

## Keyboard shortcuts

| | |
|---|---|
| Super | Start |
| Super+S | Search |
| Super+A / Super+N | Quick settings / notification center |
| Super+X / Super+R / Super+I | Power user menu / Run / Settings |
| Super+L, Super+D, Super+E | Lock, show desktop, file manager |
| Super+Tab | Task View (also 3-finger swipe up) |
| Alt+Tab | Switch windows |
| Super+←/→/↑/↓ | Snap left/right, maximize, restore |
| Super+Ctrl+←/→ | Switch desktop (Shift: take the window along) |
| Super+Shift+←/→ | Move the window to the next monitor |
| Print / Super+Shift+S | Screenshot / snip an area (clipboard + Pictures/Screenshots) |
| Ctrl+Shift+Esc, Ctrl+Alt+T | Task manager, terminal |
| Volume, brightness, media keys | with on-screen display |

All of them are in the `[wfde]` and `[command]` sections of `wayfire.ini`.
`wfde-ctl ACTION` triggers the same actions from scripts.

## How it fits together

```
wayfire ──ipc──▶ wfde-shell (Python, GTK 4, gtk4-layer-shell, libadwaita)
   │                ├─ taskbar / start / flyouts / notifications / tray / OSD
   │                └─ services: NetworkManager, BlueZ, WirePlumber, UPower,
   │                   power-profiles-daemon, logind, MPRIS
   └─ libwfde.so (plugin): minimize targets for taskbar buttons, activate /
      minimize / show desktop, Super-key bindings as IPC events, "wfde:NAME"
      bindings to trigger other plugins (Task View → overview), log out
wfde-settings (libadwaita) ──▶ wayfire.ini, shell.json, GSettings, D-Bus
```

The window manager plugins are bundled in this repository and installed by the
WFDE package: `windeco` (Windows 10/11 frames), `kinetic` (animations), `alttab`,
`overview` (Task View), `edge-clamp`, `menu-focus`, and WFDE's `snapping` move
controller. The imported plugins retain their existing IDs and configuration
sections; no sibling checkout or separate install is needed. `snapping` replaces
stock `move`, while stock `grid` remains responsible for keyboard tiling. WFDE
manages this plugin set; custom plugin selection is not supported.

Settings → Personalization → Themes & fonts exposes frame style, colors and
shadows. Settings → System → Multitasking includes Alt+Tab presentation, Task
View gestures and behavior. `edge-clamp` and `menu-focus`
are interaction fixes with no configurable options.

See [bundled plugins and migration](docs/bundled-plugins.md) before removing an
older user-local plugin installation. Existing profiles are backed up and
migrated automatically at the next WFDE session start; no INI edits are needed.
The [managed configuration backend](docs/managed-config.md) keeps the packaged
plugin set fixed while Settings continues to apply user preferences live.

## Build and install

See [package dependencies](packaging/DEPENDENCIES.md) for required runtime
packages, build tools, and optional integrations on Arch and Ubuntu.

Arch Linux:

```sh
cd packaging/arch-wayfire && makepkg -si   # Wayfire with wfde's patches (replaces wayfire)
cd ../arch && makepkg -si
```

The Wayfire patches live in `packaging/patches/wayfire`; the Ubuntu build applies them too.

Ubuntu 26.04 (builds the Wayfire 0.11 stack too, see
[packaging/ubuntu](packaging/ubuntu/README.md)):

```sh
cd packaging/ubuntu && ./build.sh
sudo apt install ./out/wfde_*.deb ./out/wayfire_*.deb ./out/libwf-config1_*.deb \
    ./out/libwf-utils0t64_*.deb ./out/libwlroots-0.20_*.deb
```

Anywhere else:

```sh
meson setup build --prefix=/usr
ninja -C build
sudo meson install -C build
```

Then pick **wfde** on the login screen.

## Development

Safe display regression checks (synthetic outputs/mocked IPC; no modesets):

```sh
python3 -m unittest discover -s tests -v
meson compile -C build
meson test -C build --print-errorlogs
python3 tests/bundled_plugins.py
python3 tests/snapping.py
python3 tests/snapping.py --scale 1.25 --negative-origin
python3 tests/view_picker.py
python3 tests/display_fallback.py
python3 tests/fractional_scale.py
python3 tests/alttab_large_windows.py
python3 tests/restore_geometry.py   # needs the patched Wayfire; Chromium part if installed
```

Native task-preview integration checks launch their own disposable headless
Wayfire with synthetic terminals (requires foot, grim, Pillow, wayland-scanner,
a C compiler and wayland-client development files):

```sh
python3 tests/native_task_preview.py
```

This test uses an exact private runtime/socket, validates synthetic thumbnail
pixels, activation/restore, pagination, ownership/stale requests and session-lock
cancellation. It never captures or reloads the running desktop. Preview frames
stay compositor-local: the IPC exchanges IDs and logical output-local anchors,
not images. The scene node sits below LOCK and is removed synchronously on
plugin cancellation/inhibition. The session-lock plugin blanks all outputs as
soon as a lock starts, so no ordinary compositor UI (including this preview)
can be seen or clicked while the session is locked.

These do not prove a particular monitor/backend supports VRR or a modeset.
The GTK3 lock and GTK4 Start integration checks require separate isolated
Broadway displays and otherwise skip.

`dev/restart-nested.sh` runs the whole thing in a nested Wayfire window with
its own session bus, straight from the source tree (`dev/nested.log` has the
output). `dev/drive.py` clicks, types and takes screenshots in it through
Wayfire's `stipc` plugin, e.g. `dev/drive.py click 30 695`,
`dev/drive.py key KEY_LEFTMETA`, `dev/drive.py shot /tmp/x.png`.
