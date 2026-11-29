# Labwc features backported to Wayfire

The `initial-desktop` branch keeps Wayfire 0.11 and its managed plugin backend.
These changes adapt the designs from `experimental/labwc`; they do not merge the
labwc fork, its session, native helper, or kanshi controller.

## Window motion

Kinetic's default opening is a 250 ms, 20 logical-pixel upward entrance, without
zoom. Motion follows CSS `cubic-bezier(0.1, 0.9, 0.2, 1)`; opacity independently
follows `sqrt(p * (2 - p))`. Closing moves down 6 logical pixels over 120 ms,
fading along `cubic-bezier(0, 0, 0.58, 1)`.

`open_offset` / `close_offset` expose the vertical distances; existing scale,
duration and curve settings remain supported. Explicit user overrides survive.
The curve names are `window-open` and `window-close`. Existing reduced-motion,
frozen close snapshots and overview ownership remain unchanged.

Wayfire's taskbar-directed minimize/restore, geometry crossfade and overview
renderer remain in place. Labwc's unscaled maximize/unmaximize snapshot pair,
solid theme-colored overview backdrop and wlroots renderer optimizations are
not part of this backport.

## Monitors

Settings prefers `wfde/list-outputs`, enumerating connected heads including
disabled heads, advertised/current modes, exact refresh rates, physical sizes,
positions, transforms and hardware adaptive-sync capability. `wlr-randr` remains
a discovery fallback for older plugins. Applying changes still requires the
native Wayfire transaction: verified hardware state, a 20-second compositor
watchdog, connection-owned rollback, and confirmation before persistence.
All eight orientations, including mirrored rotations, are selectable. VRR and
HDR are disabled in the UI when the native backend reports no support: HDR
checks BT.2020 primaries, an ST2084 PQ transfer function and a renderer with
output color transforms, and switches the output to a 10-bit format
(`depth = 10`), which is persisted beside `hdr` in the managed INI.

After **Keep changes**, Settings atomically saves the full connected layout in
`~/.config/wfde/wayfire.ini.outputs.json` (beside the selected managed INI when
overridden). Saving replaces only the matching connector combination, retaining
standalone and docked layouts separately. The plugin restores matching profiles
at startup, on topology changes and after unrelated INI reloads. It never
restores profiles over an active display preview. Unknown combinations retain
Wayfire's normal configuration and existing all-displays-off recovery.

Profiles are saved only after hardware confirmation. A failed profile save
reports that the current layout was kept but automatic recall was not saved;
it does not attempt to roll back already-confirmed hardware. Malformed files
are not silently overwritten. Remove or edit a topology in the JSON file to
stop recalling it; it takes effect on the next topology change or INI reload.
Manual output INI edits for a saved topology are overridden by that profile.

Identity uses connector names, as in the labwc implementation, not EDID: two
different monitors on the same connector share a profile. Saved modes must
still be advertised (or already active custom modes); rejected restoration is
logged and native rollback/all-displays-off recovery remain available. Hardware
failures can still prevent rollback; this is not an atomic DRM guarantee.

## Validation

```sh
meson compile -C build
meson test -C build --print-errorlogs
python -m unittest discover -s tests -p 'test_*.py'
python tests/display_profiles_headless.py build
python tests/display_fallback.py build
python tests/kinetic_input.py build
```

Headless tests exercise native discovery, disabled-head enumeration, startup,
dock/undock profile restoration, INI reloads, all-displays-off recovery and
animation input behavior at 1x/1.5x. Real DRM modesetting, monitor hotplug,
hardware VRR and visual animation quality require a physical-session check.
Install the updated build and start a new session to load the native changes.
