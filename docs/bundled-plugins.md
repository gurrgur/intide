# Bundled window-management plugins

WFDE builds and installs its compositor bridge plus seven plugins in one package:

| Plugin ID | Original project | Purpose |
| --- | --- | --- |
| `wfde` | WFDE | Shell IPC, taskbar actions and native previews |
| `kinetic` | wf-animations | Window and popup animations |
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
`wayfire_metadatadir` overrides apply to all eight modules. `-Dplugin=false`
disables all compositor modules, not just the shell bridge.

Do not run `move`, `animate`, `decoration`, `switcher`/`fast-switcher` or `expo` alongside
the corresponding WFDE replacement. The packaged session configuration already
selects the bundled modules and wires `wfde:taskview` to overview. Existing
configurations are not replaced on upgrades, so custom bindings, displays,
keyboard layouts and input settings survive.

## Settings

- **Personalization → Themes & fonts → Window frames:** Win10/Win11 style,
  automatic/light/dark frame colors, shadows.
- **System → Multitasking:** Alt+Tab thumbnails/icons, delay and workspace scope;
  Task View minimized windows, middle-click close and swipe behavior.
  Animation durations and easing are intentionally not exposed in Settings.
- Edge-clamp and menu-focus have no metadata options; no artificial controls
  are added for these interaction fixes. Advanced plugin settings remain in
  their existing sections of `~/.config/wfde/wayfire.ini`. `snapping` replaces the
stock `move` controller; stock `grid` and its keyboard bindings remain in use.
Existing profiles must replace `move` with `snapping` in `[core] plugins` and
rename `[move]` to `[snapping]` while the session is stopped. Preserve option
values; do not enable both controllers.

## Replace an older local installation

On Arch, build/install from this checkout:

```sh
cd packaging/arch
makepkg -si
```

The unified package must be installed **before** removing local libraries.
After installation, review and apply the user-local cleanup:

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
```

The integration check launches a disposable headless Wayfire with a private
runtime/configuration and verifies that all eight modules load from this build,
not an older system or user-local installation. It never reloads the live
session or changes physical display modes. Interactive hardware gestures and
rendering still require desktop testing.
