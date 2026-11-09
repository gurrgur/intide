# WFDE snapping

`snapping` replaces **stock `move` only**. Keep `grid`: it owns tiling geometry,
Super+arrows/keypad bindings and WM tile requests. Keep `windeco`, `kinetic`,
`resize`, and other plugin IDs unchanged. Do not load `move` alongside `snapping`;
`snapping` refuses initialization if `move` appears in `core/plugins`.

## Why restoration used to miss the pointer

Wayfire 0.11 move normalizes both grab axes against the **render bounding box**.
A maximized windeco frame has no shadow reach. Restoring it introduces shadow
padding and a different height; retaining that fraction can put the actual
frame *below* the cursor. The disposable SSD regression measured frame top
**302** at cursor Y **260** (42 logical pixels below), rather than frame top 248
for a titlebar point grabbed 12 pixels below its top.

The controller records the original raw pointer/touch press, not the later
client/SSD move-request position. It measures horizontal fraction and fixed
vertical distance in **WM frame coordinates**, excluding shadows. For a tiled
window it holds the frame until the snap-off threshold, protects WM restore
storage, requests untile through the default WM, and checks actual current
untiled state every 16ms only while restoring. An idle callback then lets
decoration application finish before measuring restored frame/shadow bounds. It
converts that frame anchor to the explicit shared-drag render anchor.

Normal move and monitor crossing reuse Wayfire's shared drag implementation;
release uses its output/workspace placement contract. Edge/corner selection is
WFDE-owned, in output-local logical coordinates, avoiding upstream `calc_slot`'s
`g.x`/`g.y` bottom-edge typo. Geometry and tiling transitions still go through
`grid` and the default WM. Half/quarter rounding remains stock grid behavior.

Kinetic's normal maximize/tile/fullscreen animations remain enabled. Its one
narrow integration checks the transient `wfde-snapping-restore` view property:
interactive untile does not animate geometry (and stops any preceding geometry
animation), so the restored titlebar/shadow bounds cannot drift under the grab.
With this skip absent, the same runtime test restored SSD frame Y=180 instead
of 248 with kinetic enabled. The property is cleared on restore completion,
unmap, cancellation, or output teardown.

A release before transaction application records the **release position**;
later cursor motion cannot move the eventual drop. Destination edge selection
runs from shared drag motion after focus transfer, including an immediate drop
on another output with no second pointer event. Unmap, plugin cancellation,
and output removal disconnect pending callbacks and release protected WM/input
state. Fullscreen windows stay fullscreen while moved, matching Wayfire's
contract; they are not edge-snapped or automatically unfullscreened.

## Existing configurations: automatic migration

WFDE manages its Wayfire plugin set. At session startup it backs up and migrates
existing preferences, including supported `[move]` options to `[snapping]`.
Existing `[snapping]` values take precedence; display/input preferences and grid
shortcuts are preserved. No manual INI editing or plugin selection is required.

The managed backend enforces the packaged plugin set on startup and reload;
stock `move` cannot be enabled alongside `snapping` through WFDE configuration.
Kinetic owns state animation, not grid's independent geometry transformer.
Install the updated package and start a new WFDE session to use the new backend.
See [managed configuration](managed-config.md).

`wfde-migrate-plugins` remains a separate recovery-backed cleanup tool for obsolete
user-local libraries/XML files, not a prerequisite for selecting WFDE's plugins.

Supported options and actual metadata defaults:

| Option | Default |
| --- | --- |
| `activate` | `<super> BTN_LEFT` |
| `enable_snap` | `true` |
| `enable_snap_off` | `true` |
| `snap_threshold` | `10` logical pixels |
| `quarter_snap_threshold` | `50` logical pixels |
| `snap_off_threshold` | `10` logical pixels |
| `preview_base_color` | `#7F7F7F17` |
| `preview_base_border` | `#8080803D` |
| `preview_border_width` | `1` |

Settings' two Snap switches now write `snapping/enable_snap` and
`snapping/enable_snap_off`. Disabling edge snap does not disable keyboard grid
bindings; disabling snap-off keeps tiled windows tiled when dragged. Stock
`move/join_views` and `move/workspace_switch_after` have no replacement option;
independent dialog movement and no edge-hover workspace switching are the WFDE
defaults. Third-party `grid_handle_move_signal` preview overrides are not used.

## Build and tests

The target is `build/plugin/libsnapping.so`; metadata is
`plugin/metadata/snapping.xml`. Both follow the existing `wayfire_plugindir` and
`wayfire_metadatadir` overrides. The upstream notice installs to
`share/licenses/wfde/Wayfire-snapping` (under the configured data directory).
No stock move library is needed. Module symbols are hidden except Wayfire's two
loader entry points, preventing interposition against another drag-helper copy.

```sh
meson setup build
meson compile -C build
meson test -C build snapping-geometry --print-errorlogs
python tests/snapping.py
python tests/snapping.py --scale 1.25 --negative-origin
# Expected failure: demonstrates the original rendered SSD titlebar bug.
python tests/snapping.py --stock
```

`--build-dir /path/to/build` supports an isolated build tree. The headless test
requires Wayfire's IPC/rules/stipc plugins, foot, grim, Pillow, GTK4 Python
bindings, and a C++ compiler plus Wayfire development headers/pkg-config. It
compiles `tests/snapping_transaction_fixture.cpp` into its temporary directory;
this test-only plugin is neither installed nor exposed in production. It uses private runtime/config directories and synthetic clients,
checks mapped module paths, and never connects to the desktop. Screenshots are
only of the disposable compositor and are deleted with its temporary directory.

Coverage: actual rendered SSD **with shadows and kinetic enabled**, GTK CSD,
fixed titlebar anchor, normal movement, half/corner-quarter/top-maximize edge
flows, complete windowed geometry restoration, Super+arrows, fullscreen
restoration, half-tile snap-off, below-threshold release, both switches, forced
restore transaction timeout plus early release/subsequent cursor motion,
indirect multi-object transaction replacement without the original applied
signal (including saved release position and successful subsequent movement),
cross-output movement, direct destination-edge/immediate-release drops (also
before restore commits), unload/reload during a delayed restore followed by a
successful move, and pending-restore output-removal/unmap cleanup. The
second run covers a negative monitor origin and 1.25 scale. Pure C++ regressions
also cover distinct workarea X/Y origins and asymmetric CSD/SSD shadow extents.

`tests/snapping_settings_gtk4.py` adds metadata/default/persistence checks on top
of the existing isolated bundled-settings fixture. Run with the same disposable
Broadway setup used by `tests/test_bundled_plugin_settings.py`, selecting this
script instead. It does not change user configuration.

Not covered on physical hardware: touch input, wobbly/other third-party view
transformers, Xwayland applications, or mixed-DPI physical monitor handoffs.
The headless cross-output run covers differing logical output sizes/scales;
workarea reservation offsets are covered by pure math, not a live layer panel.

Completion does not depend on transaction identity or applied signals: pending
transactions can be absorbed and destroyed without those signals, and the
replacement's new-transaction event can precede its acquisition of the view.
The short state watch runs only during asynchronous restoration, never abandons
a still-committing restore on a deadline, and is disconnected on completion or
cleanup. The compositor-side test fixture holds committed blocker C(V,H), adds U
to pending restore A(V,U), then schedules B(U). It verifies B absorbed V and
applied while A never emitted its applied signal; restoration must still finish
at the captured release position and release its grab. No production IPC or
shared drag-helper changes are required.

## Pinned reusable upstream source

`plugin/snapping/src/move-drag-interface.cpp` is **unchanged** from Wayfire
**v0.11.0**, commit `d39902379c5737eebe1dc3a830659fa3f0fa22e0`:

- https://raw.githubusercontent.com/WayfireWM/wayfire/v0.11.0/plugins/common/move-drag-interface.cpp
- https://raw.githubusercontent.com/WayfireWM/wayfire/v0.11.0/LICENSE
- SHA-256: `ddb9a6040b06991e874ba0e0d750de97504d11a3b1c09d0a081010e9fee4d536`

Its MIT copyright/permission notice is preserved in
`plugin/snapping/LICENSE.wayfire`. This helper is not exported by the compositor;
stock plugins compile their own copy. Vendoring the helper avoids loading the
conflicting stock move controller and avoids forking all of move or grid.
