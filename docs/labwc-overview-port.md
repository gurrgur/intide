# Overview port plan (labwc)

Port of the Wayfire `overview` plugin (`plugin/overview/src/overview.cpp` +
`stage.cpp/hpp`, options in `plugin/metadata/overview.xml`) into the labwc-based
WFDE session. The Wayfire plugin stays in the tree as reference; it is not loaded.

Status: **plan only. Nothing here is implemented or installed.**

## Decision: compositor-side, as fork patch `0011-overview`

The overview needs per-window live geometry and transforms, workspace trees below
the top layer, and ownership of libinput swipes. In this fork all three are
compositor data:

- Views and desktops: `labwc/src/workspaces.c`, `view_move_to_workspace`
  (`include/view.h:582`), `workspaces_switch_to` (`include/workspaces.h:25`).
- Rendering hooks: 0001 clip/rounded, 0003 antialiased corners, 0005 snapshot +
  `render_suppressed`, 0009 fractional geometry, 0010 corner reuse.
- Gestures: `labwc/src/input/gestures.c` receives begin/update/end and only
  forwards them to the pointer-focused client.

Rejected alternatives:

- **GTK layer-shell overview.** Foreign-toplevel exposes no geometry or workspace
  membership (`native/README.md`), so windows cannot be placed; previews would
  need per-window screencopy and gestures are not deliverable to an arbitrary
  client. It would add a private protocol and a capture cost for a worse result.
- **Client-side gesture tracker.** libinput gestures are compositor-only;
  pointer-gestures-v1 reaches only the focused client.

Consequence: the overview cannot degrade into a shell feature. When the running
compositor lacks it, WFDE must say so and keep native Alt+Tab (`wfde/shell/`),
exactly like the other labwc gaps in `docs/labwc-port.md`.

## Wayfire to labwc mapping

| Wayfire | labwc fork |
|---|---|
| `stage_node_t` offscreen workspace cards (`stage.cpp:35`) | snapshot proxy per card, or a scale field on a scene tree (to be chosen in M1) |
| `view_2d_transformer_t` per view (`overview.cpp:983`) | proxy buffer + `wlr_scene_buffer_set_dest_size` + `set_position`, live tree `render_suppressed` (0005) |
| WORKSPACE-layer input grab (`overview.cpp:769`) | new `LAB_INPUT_STATE_OVERVIEW`, modelled on `LAB_INPUT_STATE_CYCLE` (`labwc.h:22`, `cursor.c:1003`, `keyboard.c:541`) |
| workspace grid | single row of desktops; drop `y` and grid-size calls |
| neighbour workspaces shown by coordinate offset | hidden desktop trees are disabled (`workspaces.c:449`); enable during the overview or proxy them |
| `move_to_workspace` by screen offsets (`overview.cpp:1832`) | `view_move_to_workspace` |
| `workspace_changed` / `workarea_changed` signals | hook `workspaces_switch_to` / `output_update_usable_area` directly |
| panels copy + `show_panels` (`overview.cpp:781`) | top layer `output->layer_tree[2]`; labwc does not hide it for fullscreen, so the copy and fade are probably unnecessary |
| wallpaper blur by repeated halving (`stage.cpp:286`) | new downsample blit chain (gles2/pixman, and vulkan or an explicit skip) |
| pango title texture (`overview.cpp:1506`) | existing labwc OSD font rendering |
| exit tails above tiers (0006) | must stay above proxies when re-enabled |

Exit animations from 0005 must be finished on enter; two owners of
`render_suppressed`/`visual_revision` is the most likely regression.

## Milestones

Each milestone is a separable commit series (`feat(labwc-fork)` +
`test(labwc-fork)` + `smoke`), building and passing on its own. `pkgrel` bumps
happen once per milestone that changes the shipped patch set.

### M1 — scaled live-window proxy
Choose the cheaper of: (a) per-view snapshot proxy with `dest_size`, or (b) a
scale factor on scene trees. Prefer (a); it reuses 0005/0009 without teaching
every consumer about scale. Current desktop only, no animation, toggle via a new
`ToggleOverview` action bound to a key in the private rc.xml.
Tests: new `test-overview-proxy.c` (model: `test-window-animation.c`), one
`smoke-overview.py` case on a private headless compositor.
Exit: key opens a static, correctly scaled card of the current desktop; closing
restores exact geometry, focus and stacking.

### M2 — core state and rc.xml contract
`src/overview.c`: state (`active`, progress, per-view target/current), layout port
of `layout_workspace` (rows, spacing, outer margin, max scale), open/close
animation sharing the motion policy.
Config: `<core><overview>` fields only for behavior (`enabled`, `includeMinimized`,
`middleClickClose`, `fingers`, `invert`, `workspaceSwipe`), validated in
`rcxml.c`; everything visual is theme-derived. Physics constants stay internal
(see below).
Tests: extend `tests/test_labwc_config.py` mapping/validation cases; the existing
"not implemented" expectation at line 234 changes for the supported keys.
Exit: toggle from the action animates open/close; `windowAnimations=no` skips it.

### M3 — input mode
`LAB_INPUT_STATE_OVERVIEW` with explicit routing: hover highlight, left
release-on-same-target activates/unminimizes/raises, middle click closes when
enabled, arrow-key nearest-direction selection, Enter/Space activate, Escape
dismisses. Reuse `seat_focus_override_begin/end` (`seat.c:912`) for focus
suppression/restore.
Tests: `smoke-overview.py` with virtual pointer and keyboard (pattern:
`tests/kinetic_input.py`); assert no input leaks to underlying views.
Exit: keyboard and pointer behaviour matches the Wayfire list; no focus loss on
dismiss.

### M4 — appearance
Wallpaper capture, blur and dim, hover frame with occluders and the derived corner
radius, optional title label, palette from the active theme (light/dark, accent).
Unsupported output formats fall back to unrounded live proxies rather than failing.
Tests: `test-overview-blur.c` pixel checksum; extend
`test-antialiased-corners.c` for card corners; headless screenshot smoke for both
themes.
Exit: visually matches the Wayfire overview within the documented theme limits.

### M5 — desktops
Neighbour cards on the current row, click a non-current card to switch and close,
drag a window between cards via `view_move_to_workspace` (8-unit drag threshold,
shrink to 256px, 100/255 opacity over 250ms), edge resistance at the row ends.
Tests: `smoke-overview.py` two-desktop case; drag/drop case with geometry
unchanged after cancellation.
Exit: crossing desktops leaves window geometry and focus identical to pre-overview
state.

### M6 — gestures
Compositor-side swipe tracker: axis lock, velocity window, projection with
decimation, soft zone, overshoot, invert, release duration clamp. Consumed for
overview open/close and horizontal desktop switching; a claimed swipe must also
cancel the forwarded pointer-gestures sequence.
Tests: pure tracker unit test (extracted math, all boundaries and reversals);
virtual-event injection for swipes, since virtual-pointer cannot inject them.
Exit: 3-finger up/down/horizontal behaves like the Wayfire plugin on a touchpad;
nothing is sent to the focused client.

### M7 — session, shell, docs
- `wfde/common/labwc_config.py`: mapping/validation for the supported core fields
  and the `ToggleOverview` binding; `supports()` false when the action is absent.
- `bin/wfde-migrate-plugins`: idempotent import of `[overview]` keys — translate
  the six behavior keys and the toggle binding, preserve custom bindings, back up
  before writing, record unsupported keys as reported-not-applied.
- Settings → Multitasking: restore only the Wayfire controls we actually support
  (include minimized, middle-click close, fingers, invert, desktop swipe) when the
  capability is present; keep the current honest "unavailable" copy otherwise.
- `docs/labwc-port.md`: move overview out of "Remaining gaps"; record limits
  (capture trees, HDR/Vulkan rounding fallback, physical touchpad untested).

## Physics constants (internal, not settings)

`VELOCITY_WINDOW_MS 150`, `DRAG_THRESHOLD 16` (`4` while active),
`MIN/MAX_RELEASE_MS 100/400`, duration multiplier `3`, base velocity `0.002`,
swipe distances `300`/`400`, threshold `0.5`, deceleration `0.997`, soft zone
`0.15`, overshoot `0.04`, DND threshold `8`/`256px`/`100/255`/`250ms`.
They encode GNOME-derived behaviour; exposing them was noise. Old INI values are
preserved in the source config and reported, never silently rewritten.

## Risks and rollback

1. **Animation/suppression collision** (0005, 0006) — highest risk; finish
   animations on enter, add a regression case for map/unmap during the overview.
2. **Non-SDR outputs** — snapshots refuse HDR/Vulkan (0003/0005); fallback path
   must be explicit, and corner quality there is documented as reduced.
3. **Cost** — per-frame snapshots allocate; watch the 0010 bench and corner
   caches. Budget: no measurable regression in the existing interactive-move
   benchmark.
4. **Capture trees** — screencopy/ext-image may record proxies or blanked live
   trees while the overview is open. Document; do not claim capture parity.
5. **Fractional seams** — 0009 physical phase; verify scaled proxies at 125/150/
   175% and all eight transforms.
6. **Packaging** — a shipped `0011` replaces the compositor binary; keep pkgrel 22
   and a second session available, as `packaging/arch-labwc/README.md` already
   requires.

## Open questions

- Multi-output: Wayfire is per-output; keep per-output and document that a swipe
  only affects the pointer's output.
- Should panels stay interactive while the overview is open? Default: no.
- Does the overview need to force the top layer visible when a fullscreen view is
  focused? Default: no.
