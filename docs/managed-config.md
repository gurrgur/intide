# WFDE-managed Wayfire configuration

WFDE enables its features automatically. Users never need to edit a Wayfire
plugin list, enable plugins, copy a new default profile, or run a migration command.
Log out and start a new WFDE session after installing an updated package.

## Preferences and automatic upgrades

The profile remains `$XDG_CONFIG_HOME/wfde/wayfire.ini` (normally
`~/.config/wfde/wayfire.ini`). `WFDE_WAYFIRE_CONFIG` points Settings and session
services to that same file. WFDE does not replace an existing profile with defaults.
At every session start, before launching Wayfire, WFDE:

- Reads the installed `wayfire.ini` template and existing profile strictly. A
  missing/unreadable template, unreadable profile, or invalid UTF-8 stops startup
  without replacing existing settings.
- Backs up an existing profile **before** changing it, beside the profile as
  `wayfire.ini.pre-wfde-<unique suffix>`. Backups contain the original bytes and
  have private permissions. Unchanged profiles are not rewritten or backed up.
- Copies legacy `[move]` options into `[snapping]`, keeping any explicit existing
  `[snapping]` value when both exist. Original legacy headers/options remain as
  `# WFDE migrated:` comments, including conflicting values; backups retain the
  exact original file. No manual migration is required.
- Sets `grid/type = none` when migrating a legacy `[move]` section, because old
  grid geometry animations compete with kinetic. Grid shortcuts and other grid
  preferences survive. This is a migration compatibility correction, not an
  additional permanently protected editor option.
- Normalizes WFDE-owned `core/plugins` and `workarounds/auto_reload_config` and
  fills missing template preferences without replacing existing user values.
  Hardware output sections, per-device input settings, keybindings, comments,
  unknown sections/options, and other existing preferences survive.

Migration writes through a temporary file and atomic replacement, retaining a
recovery backup. Concurrent profile changes detected before replacement stop
startup rather than overwrite the newer settings. Symlinked profiles are refused
rather than silently replaced. Backups can contain personal commands/preferences;
keep them private. Failed migrations print an error instead of starting with a
fresh default profile.

## Fixed plugin policy

WFDE is a managed desktop, not an arbitrary Wayfire plugin platform.
`data/wayfire.ini` is the build-time canonical plugin list. The packaged native
configuration backend enforces that compiled list before configuration observers
run, including file reload and IPC writes. `workarounds/auto_reload_config` stays
true, so normal Settings changes remain live. Legacy profile plugin lists do not
add or remove WFDE features. The Python editor (`WayfireIni`, `IniKey`, and
`set_options`) rejects attempts to set/remove either protected option.

The session launcher uses a **fixed absolute** packaged
`libwfde-config-backend.so` path and the fixed WFDE profile path. It rejects
configuration/backend arguments, including attached/equal/combined forms, and
ignores `WFDE_DATA_DIR`, `WAYFIRE_CONFIG_FILE`,
`WAYFIRE_DEFAULT_CONFIG_BACKEND`, `WAYFIRE_PLUGIN_PATH`, and
`WAYFIRE_PLUGIN_XML_PATH` as policy overrides. Only individual documented Wayfire
debug/legacy-DRM flags are forwarded; help/version exit before migration or
session cleanup. Arbitrary arguments and combined short flags are rejected. No stock-backend fallback is supported.
The native backend prioritizes packaged plugin modules over old user-local copies
and refuses startup if a required packaged module is missing.

This is a supported WFDE session policy, **not a same-UID security sandbox**.
It does not prevent someone from modifying their own programs or launching raw
Wayfire outside WFDE. Trusted native code already running inside the compositor
can use wf-config's nonvirtual typed setters; that API is outside this policy
boundary. The guarded string setters used by file loading and IPC reject plugin
changes before observers run. Packaged-module selection prevents supported WFDE
configuration paths from loading arbitrary native plugins.

## Live Settings and display safety

There is no second generated runtime profile and no asynchronous file-copy daemon.
Normal `IniKey` preferences still write the same profile Wayfire watches. Display
previews still use native `wfde/configure-outputs` transactions: preview without
saving, verify hardware before persistence, save only on Keep, then verify the
compositor state. Failure/timeout rollback restores only affected output keys and
native state; unrelated settings and unknown output values survive.

The native output transaction helper does not persist a second config file.
`WAYFIRE_CONFIG_FILE` exported by the native backend and
`WFDE_WAYFIRE_CONFIG` used by Settings refer to the same profile. Do not redirect
one to a generated profile independently of the other.

## Development checks

All checks below use temporary profiles and mocked IPC/launcher commands; they do
not write, reload, install, or test changes on a live desktop:

```sh
python3 -m unittest discover -s tests -p test_managed_config.py -v
python3 -m unittest discover -s tests -p test_display.py -v
sh -n bin/wfde-session
```

The managed suite also reruns the existing display safe-commit/rollback checks on
an automatically migrated legacy profile. Native backend enforcement has separate
compiled checks; Python migration alone is not the live plugin-policy boundary.

## Turning off what a plugin does

The plugin list itself cannot be edited: changes to `[core] plugins` are ignored
and logged (`WFDE manages core/plugins …`). For troubleshooting, each bundled
plugin's effect can be switched off with its own options in
`~/.config/wfde/wayfire.ini`; they apply as soon as the file is saved.

| Plugin | Options | Effect |
|---|---|---|
| kinetic | `[kinetic] maximize_duration = 0`, `fullscreen_duration = 0` | no maximize/tile/fullscreen animations |
| kinetic | `[kinetic] enabled_for = none` | no window animations at all |
| windeco | `[windeco] ignore_views = all` | no window frames or outlines |
| snapping | `[snapping] enable_snap = false`, `enable_snap_off = false` | no edge snapping, no drag-to-restore |

Delete the lines again to return to the defaults.
