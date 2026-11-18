# Bundled window-management plugins

WFDE builds and installs its compositor bridge and plugins in one package:

| Plugin ID | Original project | Purpose |
| --- | --- | --- |
| `wfde` | WFDE | Shell IPC, taskbar actions and native previews |
| `kinetic` | wf-animations | Window and popup animations |
| `wfde-splash` | WFDE | Animate the startup logo, then fade into the desktop and taskbar |
| `edge-clamp` | wf-edge-clamp | Window edge interaction |
| `overview` | wf-overview | Task View and workspace gestures |
| `alttab` | wf-switcher | Window switching |
| `menu-focus` | wf-whiskermenu | Preserve menu focus during shell interactions |
| `windeco` | wf-win10-decoration | Windows 10/11 frames and outlines |
| `snapping` | WFDE | Window dragging and edge snapping with titlebar-anchored restore |

Sources, headers and original curve/layout tests live under `plugin/<id>/`.
Metadata lives under `plugin/metadata/`. Existing attribution and the layer-shell
protocol copyright/license notice are retained. The sibling repositories are
not build dependencies and are not deleted by this migration.

All modules are built into `build/plugin/`, including the existing `libwfde.so`.
This keeps `dev/run-nested.sh` self-contained. Meson installs modules and metadata
into Wayfire's configured directories; `wayfire_plugindir` and
`wayfire_metadatadir` overrides apply to all compositor modules. The managed
configuration backend installs alongside them. `-Dplugin=false` disables the
compositor modules and backend, not just the shell bridge.

WFDE owns plugin selection, including compatible stock modules. The managed
backend prevents profile/reload/IPC changes from enabling conflicting or custom
plugins. It uses the packaged libraries instead of user-local shadow copies.
The session also wires `wfde:taskview` to overview. Existing profiles are backed
up and migrated automatically at startup; custom bindings, displays, keyboard
layouts and input settings survive. See [managed configuration](managed-config.md).

## Settings

- **Personalization → Themes & fonts → Window frames:** Win10/Win11 style,
  automatic/light/dark frame colors, shadows.
- **System → Multitasking:** Alt+Tab thumbnails/icons, delay and workspace scope;
  Task View minimized windows, middle-click close and swipe behavior.
  Animation durations and easing are intentionally not exposed in Settings.
- Edge-clamp and menu-focus have no metadata options; no artificial controls
  are added for these interaction fixes. Advanced plugin settings remain in
  their existing sections of `~/.config/wfde/wayfire.ini`; plugin selection itself
  is not user-configurable. Existing `[move]` preferences are migrated to
  `[snapping]` automatically, preserving existing `[snapping]` values and grid
  keyboard shortcuts.

## Replace an older local installation

On Arch, build/install from this checkout:

```sh
cd packaging/arch
makepkg -si
```

The unified package must be installed **before** removing local libraries.
The managed backend ignores user-local shadow copies. For recovery-backed cleanup
of an older standalone installation, review and apply:

```sh
wfde-migrate-plugins
wfde-migrate-plugins --apply
```

The helper validates all six installed libraries and metadata files. On Arch,
the replacement files must belong to the `wfde` package. It refuses cleanup
when replacements are missing. It only targets the six matching libraries in
`$XDG_DATA_HOME/wayfire/plugins/` and their XML files in
`$XDG_DATA_HOME/wayfire/metadata/` (default `~/.local/share`). Unrelated Wayfire
plugins and all source repositories remain untouched.

Old files are backed up under `$XDG_STATE_HOME/wfde/plugin-migration/` (default
`~/.local/state`). Existing WFDE compositor/shell configurations are backed up
but not modified or deleted. There are no separate plugin-specific config files
to remove: their sections remain part of the unified Wayfire configuration.
Other desktop configurations, including XFCE's Wayfire configuration, are not
migration targets.

Log out and back into WFDE after installing and cleaning up. Do not reload or
restart the compositor in a working session to test replacement libraries.
An already-running compositor continues to use its mapped old code until exit.

## Validation

```sh
meson setup build --prefix=/usr
meson compile -C build
meson test -C build --print-errorlogs
python3 -m unittest discover -s tests
python3 tests/bundled_plugins.py
python3 tests/wfde_splash.py build/wfde-splash.png
```

The integration checks launch disposable headless Wayfire sessions with private
configuration, not the live desktop. The splash check captures a screenshot,
verifies that the logo spins and crossfades after both shell surfaces map, and
tests the five-second fallback when the shell does not start.
