# Changelog — labwc-intide

Release notes for the patched labwc fork (`packaging/arch-labwc`), newest first.
The package's reference documentation is in
[`packaging/arch-labwc/README.md`](packaging/arch-labwc/README.md).

## Steady outline around Intty (pkgrel 81)

At fractional scales the outline of an outline-only window whose titlebar is a
separate subsurface, like Intty's, changed between one and two pixels while the
window moved. It now follows the window's own pixels, as it already did for
windows drawn into one buffer.

## Rounder desktops in the overview (pkgrel 80)

Desktop cards in the overview are rounded by twice the theme's `cornerRadius`,
16 px instead of 8 with the Intide themes. Their shadow and edge follow. Windows
keep their radius, and themes with square windows keep square cards.

## Windows turn inactive under popups and the overview (pkgrel 79)

Opening the start menu, another taskbar popup or menu, or the overview takes the
keyboard from the active window. Qt apps then drew themselves inactive under a
titlebar that stayed active. Wayland windows are now shown inactive as a whole,
frame and content, until they get the keyboard back. The taskbar keeps marking
the window as active. X11 windows are not told about the focus change and stay
active, as before. `smoke-unfocused-view.sh` checks it headless.

## libdisplay-info 0.4 rebuild (pkgrel 78)

Rebuilt for Arch's libdisplay-info 0.4: release 77 links `libdisplay-info.so.3`,
which that update removed, so the session did not start. The package now depends
on the exact library soname, so pacman refuses an incompatible update instead of
installing it. The compositor source is unchanged.

## Outline flush with right and bottom edges (pkgrel 70)

At fractional scales the outline of Chromium/Electron windows met their
right and bottom edges only at some sizes, and stepped out of phase with the
content while resizing. Those edges now follow the client's own rounding:
round(size * scale) pixels from its rounded geometry inset.

## Outline colours below 2x (pkgrel 70)

`window.*.border.thin.color` (inherits `window.*.border.color`) and
`window.*.border.inner.thin.color` (unset: no highlight) apply where the
border is 1 device pixel, below scale 2: the border is drawn whole and the
highlight covers the window's edge pixel beside it, with the shadow reaching
the border. 1.5x now counts as below 2x for border and highlight alike.

## Touch keyboard on tapped text fields (pkgrel 69)

The private `intide-osk-v1` protocol tells Intide's touch keyboard when a touch
or pen tap focused a text field (text-input-v3) and when that field lost
focus. While the keyboard is bound, text inputs get focus as they do with an
input method.

## Outline radius window rule (pkgrel 68)

`<windowRule outlineRadius="0-32">` rounds the outline around an app's own
frame (`outlineFrame`) with its own radius instead of `<theme><cornerRadius>`,
to match the corners the app draws itself. Windows with a titlebar keep the
theme radius. Intide Settings sets it per app in App rules.

## Outline highlight on the window edge (pkgrel 67)

`window.*.border.inner.color` is now a highlight over the window's own edge
pixels at 2x and up; the border keeps its half next to the window and the
shadow reaches it. Release 64 drew the highlight outside the window, where
it showed as a gap.

## Pen in the overview (pkgrel 66)

The overview takes pen input as a mouse (hover, tap to click, drag); it was
ignored before.

## Window bounds follow the output (pkgrel 65)

`xdg_toplevel.configure_bounds` is resent whenever a window's output or its
usable area changes; GTK 4 windows no longer stay capped at the size of a
display they left (or that was disconnected). Also fixes an abort when a
window rule maximizes a window before its first buffer.

## Two-tone outlines (pkgrel 64)

`window.active.border.inner.color` / `window.inactive.border.inner.color`
colour the inner half of a border that is 2+ device pixels thick (1 px at
2x); the outer half keeps `window.*.border.color`. Replaces release 63's
lighter outlines, which are reverted.

## Tearing window rule (pkgrel 61, values in 62)

`<windowRule allowTearing="no|fullscreen|always">` decides tearing for an app
whatever `<core><allowTearing>` says and whether or not it asks: no never
tears, fullscreen tears while the active window is fullscreen, always also
outside fullscreen. "yes" (release 61) reads as fullscreen. ToggleTearing
still wins.

## Return the pointer after pen and touch (pkgrel 60)

`<core><returnPointer>` (default yes): after a pen or touchscreen moved the
cursor, the next mouse or touchpad input puts it back where that device left
it (Settings → Bluetooth & devices → Pen & tablet → Pointer).

## Outline flush with window edges (pkgrel 59)

At 1.25x the outline frame around Chromium/Electron windows left a one-pixel
gap at the left and top edges: the window geometry inset was scaled by the
buffer's pixel ratio instead of the output scale the client drew at.

## Sharp fractional scales (pkgrel 58)

Output scales are snapped to the 1/120 steps of wp_fractional_scale_v1, so
clients render at exactly the output scale and composite 1:1. A neighbouring
step that gives a whole-number logical size wins: `wlr-randr --scale 1.33` on
1920x1080 applies 4/3 (1440x810) instead of 1.328125, which blurred windows.

## Per-device tablet settings (pkgrel 57)

`<tablet><device name="...">` entries override the global `<tablet>` and
`<tabletTool>` settings for one tablet, matched by its libinput name
(Settings → Bluetooth & devices → Pen & tablet). `mapToOutput` (tablets and
touchscreens) also accepts "make model serial" or the output description
without " (connector)", so a pen display stays mapped across ports.

## Per-app touchpad scroll speed (pkgrel 56)

Window rule attribute `touchpadScrollFactor` scales touchpad scrolling over
matching windows (Settings → App rules → Touchpad scroll speed).

## Run-queue wait and input lag in the perf trace (pkgrel 55)

The perf trace's summary reports how long the main thread waited for a CPU
and how old input events were when handled, for measuring responsiveness
under load (`intide-perf bench --load`).

## Menus, app rules, VRR and render budget (pkgrel 54)

Rounded, shaded menus following the titlebar colors; window rules for a
light or dark titlebar and for keeping adaptive sync off in fullscreen;
fullscreen adaptive sync per output by default; an automatic compositor
render budget; app icons and rounded highlights in the overview; panels
over fullscreen until it is activated; shm pools released off the main
loop and reused snapshot buffers.

## Vulkan animations and GPU timers (pkgrel 53)

The overview and maximize animations run on the Vulkan renderer (snapshots
were disabled there), Vulkan reports composite GPU time to the trace, and
`labwc-intide-input capture SECONDS` records like a screencast.

## Performance trace (pkgrel 52)

`LABWC_PERF=<file>` or `kill -USR2 $LABWC_PID` traces main-loop stalls,
composite CPU/GPU time and missed refreshes; `labwc-intide-input` (in /usr/lib)
drives `intide-perf bench` scenarios. See Intide's docs/performance.md.

## Rounded workspace switcher, switcher hover (pkgrel 51)

The workspace switcher popup follows `cornerRadius`; the Alt+Tab switcher
highlights the item under the pointer.

## Usable taskbar in the overview (pkgrel 50)

The taskbar and other panels above the overview take pointer input, and a start
menu opened from it gets the keyboard.

## Rounded window switcher (pkgrel 49)

The Alt+Tab switcher's panel, highlight and thumbnails follow `cornerRadius`.

## Panels over fullscreen windows (pkgrel 48)

Pressing Super over a fullscreen window shows the start menu together with the
taskbar, like Windows; the overview fades the taskbar in as it opens. Otherwise a
fullscreen window still hides the top layer.

## Rounded frames and animations again (pkgrel 47)

Rounded corners, the outline and drop-shadows are drawn from analytic
rounded-rect shapes by one GLES2 shader in the normal output pass; only corner
squares and the outline/shadow ring are shaded, so a rounded window costs what a
square one does (intide-move-bench; resize about 5x faster than release 30's
rounded frames). `outlineFrame` window rules are back. Window animations return,
advanced once per repaint; opening windows animate live without snapshots and
the maximize crossfade renders nothing offscreen. Without GLES2 frames are square
and shadowless. pkgrel 45 and 46 were used by another branch.

## Faster window switcher (pkgrel 44)

Alt+Tab no longer stalls the main loop (and with it the cursor). With eight
windows, opening the thumbnail switcher took about 27 ms and now takes about
1.4 ms: rendered icons are kept for reuse (until reconfigure), the OSD is built
while hidden, and thumbnails show the client buffers scaled instead of copying
each window into a new GPU buffer. The very first opening still pays for the
cold icon lookups.

This release drops the composite timing, frame statistics overlay and
per-client callback pacing of pkgrel 38-43; pkgrel 44 follows 43 so it
upgrades over it.

## Late clients no longer delay the output (pkgrel 37)

Surface commits are applied only once their buffer has finished rendering.
Explicit-sync commits wait for the acquire point to signal (previously only to
materialize); implicit-sync dmabuf commits wait for their exported write fences.
A client whose GPU work runs late keeps its previous buffer on screen for that
frame instead of making the composite miss vblank. SIGHUP prints
`labwc-buffer-ready held=… avg_us=… max_us=…`.

## Render budgets (pkgrel 36)

`<core><maxRenderTime>` is renamed `<compositorRenderBudget>`: milliseconds
before the predicted vblank at which compositing starts. The old name still
parses, with a deprecation warning. The new `<core><clientRenderBudget>` holds
frame callbacks until that many milliseconds before compositing starts, so
clients get them compositor + client budget before vblank. 0 keeps callbacks at
frame start. Older sections below use the old name.

## Floored decoration thickness (pkgrel 35)

Borders, the caption bar and caption-button backgrounds are whole device pixels,
rounded down and at least 1: a 1px border is 1px at 1.0 and 1.75, 2px at 2.0.
The caption band and the top border above it are floored separately.

## Basics first (pkgrel 34)

The patch series is now a single `0001-intide.patch`, exported from the in-tree
fork (`labwc/` in the Intide repository, whose git history keeps one commit per
change): `git diff <vendor commit> HEAD --relative=labwc -- labwc`. Earlier
numbered patches below describe history; they are no longer build inputs.

Removed: rounded corners and their antialiased corner masks, corner caches and
rounded-texture shader; rounded shadows; outline-only frames for client-decorated
windows (`outlineFrame` rule); window open/close/minimize/maximize animations;
the output-pixel frame coverage rings. Every window renders directly into the
output pass; the overview's window snapshots, while it is open, are the only
offscreen rendering.

Kept: Windows 11 caption metrics/colors on square (Windows 10 shape) frames,
labwc's stock square shadows, fractional scene geometry (border rects follow the
client's projected edges), the overview, late repaint (`compositorRenderBudget`, `clientRenderBudget`),
opt-in independent DRM cursor updates and keyboard focus during move/resize.

`check()` runs the fork's Meson tests (fractional scene, fractional SSD, snapped
borders, overview proxy/gestures, repaint scheduler, scene clip), the standalone
overview layout/gesture/dispatch tests and the cursor-option check.

## Keyboard focus while dragging (pkgrel 33)

`0016-drag-keyboard-focus.patch` keeps keyboard focus on a window during
interactive move and resize. Stock labwc clears it when the grab starts, which
sends `wl_keyboard.leave`: Qt then deactivates the window and closes its popups
mid-drag.
Keys pressed during the drag still reach the window; menus, Alt+Tab and the
overview still take keyboard focus as before.

`./smoke-drag-focus.sh [labwc]` checks this headlessly with a virtual pointer
and keyboard (needs the extracted `src/` tree). It exits 1 on stock labwc.

## Independent DRM cursor updates (pkgrel 32)

`0015-async-cursor.patch` carries `../wlroots-intide`'s opt-in independent
cursor patch into the statically linked wlroots. labwc never loads the system
`libwlroots-0.20.so`, so installing `wlroots-intide` alone does not affect it.
Set `WLR_DRM_ASYNC_CURSOR=1` (e.g. in `~/.config/intide/environment`) before
the session starts; it is off by default. Semantics, limits and hardware
validation are documented in [`../wlroots-intide/README.md`](../wlroots-intide/README.md).
`check()` only verifies that the option is linked in; the patch's unit test
runs against wlroots-intide's shared library.

## Steady dragging (pkgrel 31)

`0014-steady-drag-performance.patch` removes position-only SSD work: unchanged
local border/clip/shadow geometry is not rebuilt, while output-edge resize hit
areas still update. Explicit shared-map refresh preserves client bindings after
same-size content-tree recreation or titlebar-triggered SSD replacement.

Corner damage submits one combined old/new region per group/output rather than
one per corner; projected geometry is resolved once per operation. Frame coverage
skips fractional bins when the effective clip misses them, retaining full 8×8 AA
and the allocation-failure fallback. GLES corners share their latest successfully
submitted result fence, allowing one wait per group/pass instead of four; client
acquire waits and per-pass retries remain intact. No Intel-specific workaround is
used. Hardware validation uses AMD; Intel performance needs confirmation.

Actual-SSD serialized CPU+GPU medians on AMD improve 17.1–27.8% for native frames
and 9.0–10.6% for outlines against release30; plain controls vary −1.5% to +2.0%.
These are not Intel measurements or display latency. See
[steady-drag performance](../../docs/labwc-drag-performance.md) for complete
metrics, scope and regressions; [release30](../../docs/labwc-decoration-performance.md)
remains documented separately.

## Decoration resource work (pkgrel 30)

`0013-decoration-performance.patch` removes repeated work without reducing
resolution, antialiasing, outline width or shadow quality:

- Frame coverage processing uses the effective visibility/damage/ancestor clip
  once, before the coverage-bin loop. Undamaged corners do not hash content.
- Fixed-shape shadow images reuse a separable Gaussian axis table and large-window
  corner images. Unchanged immutable theme images retain their imported textures.
- Large fixed-radius corner coverage survives ordinary resizing; raw client
  content is still invalidated and rendered again. Small/clamped shapes and shape,
  material, scale or transform changes retain their original invalidation paths.
- A GLES2 pass waits once on a repeated successful timeline/point, retaining its
  reference. Failed waits are retried; other points and new passes still wait.

Expanded sparse-damage tests also expose a baseline AMD compressed-target backdrop
bug outside corner tiles. A DCC-only opaque-write-to-blend submission boundary
fixes it; this correctness cost is distinct from optimization gains. No global
modifier policy, CPU wait or forced full repaint is introduced.

Manual renderer timings include GPU completion and context/synchronization cost,
not physical presentation latency. The separate SSD CPU mode measures geometry
updates without drawing. Normal visual tests retain their checkerboard background.

## Fractional SSD titlebar stability (pkgrel 29)

`0012-fractional-ssd-position.patch` uses the existing local projection anchor
on the outer SSD titlebar tree. The titlebar background already followed the
projected client/frame, but glyph buffers, title text and hover rectangles were
rounded independently from their absolute screen positions. At 1.5×, movement
changed their relative position by a device pixel. One common titlebar origin
keeps those local offsets fixed without changing client/subsurface projection
or overriding native viewport/frame corrections.

Arch applies this patch after copying the original test fixtures. Ubuntu applies
it through quilt over the same pristine fixtures, keeping the previously
published `labwc-intide_0.20.2.orig.tar.xz` byte-identical.

## Direct rounded overview cards (pkgrel 28)

The exported patch restores full-resolution card wallpapers throughout motion
and rounded corners during scale animations and gestures. The quality-restored
fork binary passes 18/18 isolated smoke checks on both Pixman and hardware AMD
GLES2. This is not a package-binary or physical-input validation.

GLES2 now bypasses the CPU coverage/offscreen corner pipeline for overview cards.
The solid fill and wallpaper layers compose once at full resolution, with
pixel-identical native-phase nearest copies. Each card then uses one textured
quad with fragment-shader rounded clipping and the same 8×8 boundary coverage.
Ordinary texture programs are unchanged. Unsupported fragment highp,
capture/import failures and Pixman retain the original rounded-group path.

An isolated debugger probe confirms the actual overview uses an opaque
2880×1800 texture and direct radius-20 clipping, rather than silently falling
back. Shader tests cover alpha, RGBX/RGBA, all transforms, scissor regions,
large coordinates and tiny/clamped radii. The suite passes 13/13 on hardware
GLES2; Pixman passes 12 checks and skips the GLES2-only shader test.

A controlled production-linked scene benchmark on Radeon 780M/radeonsi at
2880×1800 compares the legacy corner group with direct rounded quads, alternating
four rounds of 120 frames. It includes GPU completion, scene updates and submit
cost (serialized CPU+GPU totals, **not** pure GPU time or whole-compositor
presentation latency):

| Scenario | Legacy median / p95 | Direct median / p95 |
| --- | --- | --- |
| Opening/scaling | 3.743 / 7.649 ms | 0.764 / 1.040 ms |
| Workspace slide | 0.635 / 1.361 ms | 0.596 / 0.842 ms |

Opening drops about 80% in this fixture; a repeat confirms it. Average offscreen
corner passes fall from 15.6 to zero, and corner draws from 103 to zero.
Sliding gains are modest (6–8% median); do not extrapolate the opening result to
all compositor frames. Reproduce with:

```sh
ninja -C build-labwc-fork intide-overview-render-bench
INTIDE_TEST_RENDERER=1 WLR_RENDERER=gles2 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128 \\
  build-labwc-fork/intide-overview-render-bench
```

Local evidence: `/tmp/intide-overview-render-bench-ePIzlv/benchmark-final.log` and
`benchmark-repeat.log`. No live session or system GPU settings were changed.

The separate full-compositor benchmark brackets the direct build with two
stable quality-restored baseline runs (ten repeats each). First-300ms median
presentation intervals at 120 Hz:

| Action | Baseline before / after | Direct |
| --- | --- | --- |
| Open | 12.66 / 12.76 ms | 8.42 ms |
| Slide right | 9.34 / 9.41 ms | 8.40 ms |
| Slide left | 9.52 / 9.49 ms | 8.45 ms |
| Close | 9.52 / 9.59 ms | 8.42 ms |

Opening p95 falls from 14.96–15.57 to 8.73 ms, with compositor CPU falling
from 40% to 10% of one core. This is a **34% opening-cadence improvement**, not
the renderer fixture's 80% cost reduction; direct cadence approaches the
8.33 ms refresh interval. Headless cadence is synthetic, not physical scanout.
Evidence: `/tmp/overview-direct-comparison/{overview-41edaies,overview-9if5c5mc,overview-_54cqb21}/results.json`.

Direct movement of a rounded root now reuses produced corner tiles rather than
counting its own translation as content damage. Effective corner-local clipping
is part of the signature, so fixed ancestor clipping and occlusion still refresh
pixels. Both Pixman and AMD GLES2 pass 12/12 compositor tests; cached/fresh pixel
comparisons include 1,056 zero-producer-pass frames. Initial headless overview
comparisons show lower slide CPU but no established significant cadence win.

Reproduce isolated cadence/CPU measurements with
`python3 dev/bench-overview.py --binary build-labwc-fork/labwc --output /tmp/overview-bench`.
This uses a full-resolution wallpaper, radius-8 cards and six clients at
2880×1800@120 Hz; a continuously damaged 1×1 overlay observes presentation
feedback. Results are synthetic headless cadence, not GPU duration or physical
scanout, and include controlled probe overhead. Compare sequential runs on an
otherwise idle GPU; host-load drift can dominate differences.

## Native overview (pkgrel 27)

`0011-overview.patch` ports Intide's former Wayfire overview plugin into the compositor: scaled live
window snapshots, rounded desktop cards over a solid light/dark theme backdrop,
hover titles and rounded accent highlights, minimized restore, keyboard/pointer/
touch navigation, drag between desktops and continuous touchpad swipes. It adds
an output-aware private capability/control protocol used by Intide's Task View
button and Settings. No synthetic input, geometry mutation or client-side gesture
daemon is used.

See [overview behavior, configuration, import and limits](../../docs/labwc-overview-port.md).
Desktops are global in labwc; one modal overview is drawn on one clipped output.
SDR Pixman/GLES2 snapshots are supported; HDR/Vulkan/unsupported formats refuse
entry. The stage covers live windows without taking animation suppression
ownership. Snapshot images share bounded buffer locks; explicit-sync release
points are registered even for clients occluded by the stage.

Motion is paced to the output's fractional refresh. Idle ticks back off to 50 ms
and repeating an unchanged rounded shape no longer damages the scene. Content
snapshots and client frame callbacks are capped at 60 Hz for one or two visible
windows and 30 Hz for larger sets; off-screen cards keep their last proxy until
they are within one screen of the viewport. Content snapshots pause during
opening/closing/dragging. The historical pkgrel 26 build kept card corners square
while the card size changed; that visual shortcut is reverted in the fork. In a private
2880x1800@120 Hz Pixman benchmark with six clients on a square-corner test theme,
overview idle CPU fell from 16.5% to 0.0-0.5% of one core; one 120 fps live
client cost 10.5% and six cost 26.4% (down from 37%). A hardware-GLES2 run with
radius 8 and six clients reduced animation CPU from about 29% to 7% of one core
and dropped output frames in the sampled run from 102 to 14.

Selecting a window commits activation immediately: its desktop is switched, it
is raised/focused, and a minimized window is restored without the regular
minimize animation while the overview exit animation runs.

The historical pkgrel 27 build used a quarter-scale motion copy of each card's
wallpaper while the row slid; that visual shortcut is reverted in the fork.
Frame callbacks pause with content snapshots during motion. In a hardware-GLES2
2880x1800@120 Hz switch benchmark, full-resolution wallpapers produced 18-22 ms
output frames; the motion copy runs at about 10 ms, close to the no-wallpaper
baseline.

Source: fork commit `b2b0b19`, exported relative to `labwc/` after `0010`.
A clean build from both pinned archives applies the complete checksummed series,
passes all 12 Meson tests and package checks (layout, gesture physics, actual
production gesture/touch handlers under deterministic fake events). New Meson
checks cover shared proxy pixels/ownership/downsample/rounded no-op/budget and
real two-client pointer-gesture protocol routing after focus changes.

The staged, stripped pkgrel 27 package binary passes the full isolated overview
smoke matrix: **18/18 on Pixman and 18/18 on GLES2**, including modal input, live
updates, minimized activation, desktop DND/cancellation, lock, output
destruction, capability/policy changes, rounded cards/highlights, focus
destruction/moves, fractional/rotated outputs and negative-origin adjacent-output
clipping. The GLES2 run uses the AMD render node.
Local-only, gitignored artifacts: `dev/share/overview-validation/overview-1ww5enoa`
(pkgrel 27 package, Pixman), `overview-r13eme5v` (pkgrel 27 package, GLES2),
`overview-hm015iew` (fork binary, Pixman) and `overview-43xpofiu` (fork binary,
GLES2).
Proxy pixel checks also pass GLES2 and Pixman
Valgrind (zero reported errors/lost allocations); gesture/touch handler checks
pass ASan/UBSan. The real Intide helper negotiates and toggles against a private
compositor with exact-output success and invalid-output errors.

Built artifacts (not installed): `labwc-intide-0.20.2-27-x86_64.pkg.tar.zst` and
`../arch/intide-0.1.0-22-x86_64.pkg.tar.zst`. Intide passes 225 discovered tests
(219 pass, 6 skip) and 15/15 Meson tests. Physical touchpad/tablet feel, real GPU
explicit-sync deadline margin and all XWayland applications remain unverified;
headless GLES2 results are not hardware calibration. No live desktop was changed.
Keep pkgrel 26 and an alternative session for rollback.

## Fractional geometry and physical outlines (pkgrel 17)

`0009-fractional-geometry.patch` extends the private scene graph with double-precision
positions and extents, keeping fractional geometry until output-local framebuffer
projection. Eligible client buffer/source-viewport sizes retain native pixel extents;
real viewport scaling and differently scaled outputs still resample. Labwc preserves
movement, restore, resize, maximize and output-layout position fractions; integer
Wayland configure fields remain integers. Hit testing, damage, clipping, opaque
coverage, animation snapshots and capture bounds use the corresponding geometry.

Compositor borders use `floor(nominal_width * output_scale)` physical pixels. A nominal
1px outline remains 1 physical pixel from 100% to below 200% and becomes 2 pixels at 200%. Full SSD,
outline-only CSD, straight sections and rounded corner coverage share projected
boundaries; logical resize targets and maximized/tiled suppression stay unchanged.
Caption and client corners compose together rather than accumulating an alpha seam.
Client-owned CSD strokes are not subject to this compositor-border rule.

The patch includes a narrow AMD DCC workaround: the first damaged cached-corner draw
in a group requests one asynchronous GLES submission boundary on an AMD DCC target.
Linear, non-DCC, non-AMD and unrelated client draws do not incur it. No CPU wait,
`glFinish`, global driver flag, output-linear allocation policy or full-output repaint
is added. This addresses an observed compressed-target backdrop/blend coherency issue;
it is **not** a proven compositor explicit-sync defect. Extra-submission performance
has not been benchmarked, and the code marks its removal condition.

Source pins, static-private wlroots packaging and scheduler defaults remain unchanged.
The current patch series is **0001–0006, then 0009, then 0007, then 0010, then 0011, then 0012, then 0013, then 0014, then 0015, then 0016**. The shadow repair
is rebased onto fractional geometry in pkgrel 21. No new user configuration is required.

The series also lives as commits in the in-tree fork at [`labwc/`](../../labwc): a pristine
import of both pinned sources followed by one commit per patch (`git log -- labwc`).
Develop there, then re-export a patch with
`git diff <base> <head> --relative=labwc -- labwc > NNNN-name.patch`.

Historical pkgrel 17 validation passed 8/8 Meson tests and 2/2 helper CTest checks,
rounded geometry, standalone source portability and private-ABI/dependency audits.
The actual extracted archive passed 360 Pixman + 360 AMD GLES stationary cases,
60 near-2 cases, transformed-motion partial/full comparisons, native frames and
Pixman/GLES animation/exit regressions. Three production-linked GLES matrices pass,
including skipped-first-corner wait failure/recovery. All final static review findings
were resolved. No installation, live configuration or desktop restart was performed.
Physical-display/other-GPU/HDR/performance certification remains unclaimed.

See [fractional scaling tests and limits](../../docs/labwc-fractional-scaling.md) for
reproduction, the original failing baseline, archive hashes and final validation
evidence (`/tmp/intide-frac17.DuPP4H/v/REPORT.md`).

## Interactive move/resize performance (pkgrel 22)

Moving outline-only CSD windows stuttered, and shadows made every rounded window
slower. Interactive moves place windows at fractional cursor positions, so the
corner cache's sub-pixel phase check failed on almost every frame: 8×8-supersampled
coverage and the Gaussian shadow were recomputed and re-uploaded for each corner
(four extended tiles for outlines), and each corner was re-rendered offscreen in two
passes with explicit-sync bookkeeping.

`0010-move-performance.patch`:

- reuses corner coverage on pure translation (the group origin is already snapped to
  device pixels, so coverage only depends on projected size and orientation);
- reuses produced corner tiles while a signature of content revisions and content
  boxes relative to that origin is unchanged, so moves run no offscreen passes;
- reshapes corner caches in place on resize instead of reallocating render targets;
- tabulates the separable shadow kernel (bit-identical results).

`intide-move-bench` (manual, not built by default) on GL with explicit sync, moving
outline + shadow: 0.75 → 0.10 ms/frame and 8 → 0 corner passes per frame, after the
coverage fix had already taken it from 1.66 ms (plain window: 0.04 ms). Resizing
outline + shadow: 3.1 → 2.1 ms/frame at scale 1. `intide-corner-reuse` compares a
persistent output with freshly created outputs at every step of fractional moves,
resizes, radius changes, buffer swaps and child moves across four scales, two
transforms, native/outline frames and shadows.

## Rounded client shadows (pkgrel 21)

`0007-rounded-shadow-corners.patch` restores Gaussian shadow material outside
rounded client cutouts, including native bottom corners and outline-only frames.
Shape-aware SSD corner buffers also cover the hard-mask fallback; supported SDR
corner groups combine client, border and shadow coverage without double blending.
Fractional projection, physical border widths and native caption grouping remain
those of 0009. Extended top tiles use disjoint physical-pixel bounds on short windows.

The package check includes production-linked Gaussian/coverage comparisons across
both themes, focus states, transparent clients, short windows, four scales and all
output transforms, plus partial-damage/movement and unsupported-AA checks. Fixture
themes are checksum-pinned build inputs, not installed runtime theme changes.
No package installation or session restart is performed by the build.

## Inspector removal (pkgrel 18)

The experimental performance inspector, compositor collector, action/default shortcut,
GUI sources, tests and guide have been removed. SDL3, CMake, Dear ImGui and ImPlot are
no longer build inputs or inspector-specific dependencies. Fractional geometry,
physical outlines, motion and scheduling remain unchanged; 0009 is rebased only to
remove its test target's dependency on the deleted collector library.

Intide pkgrel 19 requires this compositor and drops the preset Ctrl+Shift+I binding.
Normal startup removes only the exact obsolete preset binding from existing Intide
profiles; custom bindings remain untouched. No recorded CSV files are deleted.
Historical package archives remain available but are not current build inputs.

Clean pkgrel 18 validation passed 7/7 Meson tests, rounded geometry, 19-input source
portability and actual-archive absence/dependency audits. No collector, helper,
shortcut, GUI assets or inspector-specific dependency remains in the package. All
31 non-Meson sections of 0009 are byte-identical to pkgrel 17. A fresh AMD GLES
matrix, 60 fractional client cases, transformed motion, native frames and animation/
exit smokes pass. The isolated labwc Python suite passes 49 tests, including precise
obsolete-binding cleanup and preservation of custom shortcuts. Evidence and exact
commands: `/tmp/intide-noinsp18.mqwZLH/v/REPORT.md`. No package was installed.

## Focused window animations (pkgrel 8–15)

`0005-window-animations.patch` stays on pinned 0.20.2, without PR 3767,
transform-node/scaling dependencies, new shaders or geometric resize interpolation.

- Open/minimize-restore/maximize incoming: **250 ms**, translation
  `cubic-bezier(0.1,0.9,0.2,1)`, Y **+20 logical px → 0** since pkgrel 13
  (same Flyout curve and 250 ms duration).
  Since pkgrel 11, opening opacity **0 → 1** uses **circular ease-out** over the
  same 250 ms: `sqrt(p * (2 - p))`, with `p = clamp(elapsed_ms / 250, 0, 1)`.
  Midpoint alpha ≈0.8660254, versus pkg10's blend ≈0.8254395 and original pkg8
  ≈0.966236. Circular opacity remains unchanged in pkgrel 14.
- **Unmaximize incoming only** enters from **−20 logical px → 0** in pkgrel 13
  (the above-window direction is unchanged since pkgrel 9);
  restoring a minimized window (even one still maximized) continues entering below.
- Close/minimize: **120 ms ease-out**, Y **0 → +6**, opacity **1 → 0**.
- Maximize **and unmaximize**: capture the **old fully decorated geometry before
  changing state**, hold it at opacity 1/Y 0 until final accepted geometry commits,
  then start a **250 ms true crossfade** from the same clock timestamp. Shared
  circular progress **T** gives OLD weight **1−T**, NEW weight **T**. OLD moves Y
  **0 → −6** over 120 ms (position then clamped), but remains retained through the
  full 250 ms pair; NEW keeps its ±20 px/250 ms Flyout translation. Old geometry
  is retained, never stretched. An unresponsive configure has a 500 ms visual-only
  timeout restoring normal rendering; protocol state/configure/focus are not delayed.

Frames, shadows, client/subsurfaces and 0003 AA compose coherently into transparent
ARGB8888 snapshots. Regular opening/closing fades one snapshot. Max/unmax pair
production **adds premultiplied OLD×(1−T) + NEW×T, including alpha**, into one
transparent target, then performs ordinary OVER on the desktop **once**. Opaque
overlap stays opaque: no independent-layer desktop dip. Old-only/new-only areas
fade out/in. Sources and pair output keep opacity 1; weights apply only in ADD.
Appearing content refreshes on subtree content/decoration damage, including same-size
client-buffer damage; unchanged source targets are cached. Old sources are immutable.
There is no full-window producer work outside active animations, nor per-frame readback. A monotonic 8 ms timer samples the animation
curves; output repaint/presentation remains under the existing scheduler (default 0).

Input deliberately remains at **actual committed geometry**, not the translated
visual. The live window keeps normal focus, protocol state and hit testing throughout;
all retained visuals are input-transparent and never direct-scanout. This avoids
moving real geometry or passing events through a temporarily disabled live tree.
Visual/input alignment can differ by up to 20 logical pixels during an opening effect.
Detached ghosts retain no client/view/surface pointers. Output/renderer destruction,
reversal, resource/import failure and disabling effects remove suppression and tails.

The existing Intide accessibility **Animation effects** preference
(`org.gnome.desktop.interface enable-animations`) is respected, including changes
during an effect. GIO is supplied by the already-required `glib2` package. If that
schema is absent, standalone labwc still has this optional setting inside `<core>`:

```xml
<windowAnimations>no</windowAnimations>
```

Either setting can disable motion; compositor default is `yes`. No settings UI or
live configuration was changed. Preference notifications are processed only at effect
start/active ticks, not by a permanent polling timer.

Snapshots negotiate renderable/sampleable modifiers and use producer timelines,
client release points published after submission, and texture acquire waits. Targets
are immutable rather than overwritten while the GPU may sample them. Bounds:
4096 device pixels per side, 128 MiB of retained snapshot target storage globally,
4096 sampled leaves per capture, 64 active effects; additional baseline AA/renderer
objects and one small handle per live animated view are not included in target bytes.
These are fallback caps, not promises that 4K windows will animate at every scale.
Vulkan, non-8-bit outputs, HDR/wide-gamut sources or outputs, oversized groups
and allocation/import failures use normal rendering immediately, **never silent SDR truncation**.

### Pkgrel 15 exiting-tail stacking

`0006-exit-stacking.patch` fixes close/minimize visuals being covered when normal
focus handling raises the newly activated window. The old snapshot used to remain
as a sibling immediately above its original window; raising another view put that
view above the tail. The real pkg14 baseline fails both overlap-pixel checks.

Each workspace now has an exit-only band immediately above each matching window
layer, below the next window layer. Only close/minimize tails move into that band,
with world coordinates preserved. Workspace visibility/destruction and all existing
popup/panel/security ordering remain inherited; there is no global always-on-top
layer, focus delay, client geometry change or raise hook. Bands/ghosts have no view
descriptor or foreign-toplevel identity and stay input-transparent/pointer-free after
view destruction. Opening/max/unmax pair behavior is unchanged. Multiple tails keep
creation order inside their own workspace/window layer and expire normally.

New `smoke-exit-stacking.py` uses multiple real overlapping clients, close/min focus
raises, a higher always-on-top window, a second workspace and rapid multi-closes.
The protocol helper accepts private-test app IDs/colours; default motion profile and
fixed 40 px red marker are unchanged. Included `test-window-exit.c` checks all three
window layers, higher security-tree boundary, coordinates, input and workspace lifetime.

Clean isolated stage: `/tmp/intide-exit-pkg15.NDIrKP/` (not installed). Five Meson checks
and rounded geometry pass without warnings. New exit and existing motion protocol
smokes pass Pixman/GLES2 against the actual package binary; 640 pair-reference cases
remain passing. Strict `-Werror` ASan/UBSan suite, Pixman focused LSan and GLES2
ASan/UBSan pass (`/tmp/intide-exit15.KOvWH8/asan-*.log`, driver LSan off on GLES2).
Independent focused 0006 review found no findings. Metadata/dependencies/extraction/
stripped-build checks pass. Archives 1–14, exact 0001–0005/test-repaint, source pins
and scheduler 0 remain unchanged. Baseline failing screenshots/log:
`/tmp/intide-exit-baseline14-final/` and `/tmp/intide-exit-baseline14-final.log`.

```text
ca7c11a391d73c6fbc340a41212a669858bd16c9c66677c53d76212764295f8a  labwc-intide-0.20.2-15-x86_64.pkg.tar.zst
```

Native-frame/192-AA renderer proof is reused from pkg14: renderer/AA code is unchanged
in this stage. This stage does **not** include the separate shadow-corner repair.
No install/live setting or native hardware performance/sync certification performed.

### Pkgrel 14 true crossfade (experimental)

Pair production reuses private snapshot allocation/wrapping, output SDR gating and
0003 ADD passes—no shaders, scaling interpolation or generic effects framework.
Output-transform-neutral targets preserve device-pixel phase relative to the actual
scene-output origin; same-renderer/capture-scale provenance is checked. Unsupported
scale migration, formats/colour, Vulkan, oversized unions and resource/import failures
cancel the effect and restore normal rendering.

Correctness-first tradeoff: **one immutable pair target/import/private producer
completion timeline per active pair tick** (timeline only when renderer supports it),
not a new reusable-target/fence cache. Previous displayed target stays until successful
replacement. One pair pass costs **one clear + two weighted texture draws**, followed
by **one ordinary output texture draw**; no original client leaves are sampled by the
pair pass. NEW source production/AA adds work only on source damage. These are operation
counts, not timings; allocation churn and native smoothness remain unmeasured.

Shared 128 MiB accounting includes OLD, NEW, current and replacement pair buffers,
plus transient damaged-NEW replacements/concurrent snapshots. It counts nominal
`width×height×4`, **not actual modifier/padding/driver memory**; bounded AA tiles and
renderer objects are additional. Extra targets cause earlier safe fallback for large
windows. 4096 device-pixel side/4096 source-leaf/64 active-effect caps remain.
Targets are never overwritten while an output may read them. Pair draws wait on both
source producers and signal a new private timeline; no real output timeline is used
as a producer and no client release/output-sample events are synthesized for the pair.

Accepted inherited limit: GLES texture-draw wait/import failure can silently skip a
draw while its void draw API still allows pass submission. Existing explicit waits
are honored, but no injected/native wait-failure safety or native performance claim
is made; no broad renderer error-propagation repair is bundled here.

`test-window-crossfade.c` is included in the existing production-linked motion fixture
(remaining five Meson tests). Deterministic references exercise RGBA weighted sums at
0/25/50/75/100%, checker background, opaque overlap/transparent clients/AA/shadows,
old-only/new-only areas and swapped max/unmax geometry. Both software renderers pass
320 cases each across scales 1/2/1.25/1.5 and all eight output transforms. The 8-bit
reference permits four channel values of rounding error; opaque overlap alpha remains
at least 254/255, not the independent-OVER 0.75 dip. Shared-cap replacement retention,
no false client sampling, source-damage refresh, >120 ms OLD retention with −6 clamp,
reversal, timeout, reduced motion, capture failure, parent/output/renderer destruction
are covered. Real protocol smoke uses blue OLD/green NEW: opaque overlap keeps
G+B≈204 during both max and unmax, with unchanged fixed 40 px red QA marker.

Clean final build: `/tmp/intide-crossfade-final14.u79lTv/` (not installed). Five Meson
checks plus rounded geometry pass without warnings. Final Pixman/GLES2 pair matrices
(640 cases total), cap/lifecycle checks and real protocol smokes pass. Strict `-Werror`
ASan/UBSan five-test run, focused Pixman LSan and GLES2 ASan/UBSan pass under
`/tmp/intide-crossfade.l678o8/` (driver LSan disabled for GLES2). Independent pair and
sync/lifetime reviews found no findings. Reviewed source is byte-identical to final
applied source; final patch uses zero-context rounded.c hunks to avoid patch-context
whitespace warnings (packaging-only formatting, SHA-256
`18c1e7654c9a6b44b1b8cf5bee5b2952dbe975888c80c1230d065a5a6ab8f142`).

```text
80e4bcc6609b635f8578e1a7ef0e7bc819fe3e993d83caf50e887a744b5c0ed5  labwc-intide-0.20.2-14-x86_64.pkg.tar.zst
```

Actual package binary/extracted archive matches clean build after normal stripping,
with correct metadata/dependencies/private static wlroots. Archives 1–13, exact
0001–0004/test-repaint and pins remain unchanged; pkg13/a8e7920 is rollback.
All three baseline compositor smokes and the 192-scene AA matrix were also rerun
under `/tmp/intide-crossfade-pkg14.8UUicu/`; that initial-format candidate's compositor
binary is byte-identical to final14, so their results apply without another rerun.
Final protocol screenshots/logs: `motion-{pixman,gles2}/` in the final build directory.

One observed protocol pair target is 1263×709 = 895,467 pixels / 3,581,868 nominal
RGBA bytes (~3.416 MiB), newly allocated per active pair tick. This records target
size and the operation counts above, **not measured bandwidth or GPU time**.
No physical-display, native explicit-sync stress, sustained-load/latency or hardware
performance certification was performed. No install, live settings changes or restart.

### Pkgrel 13 travel-only stage

Shared opening travel is **±20 logical px**, replacing ±27. All timing, translation
curves, circular opacity, directions, OLD exits and lifecycle remain unchanged.
This is the buildable travel-only stage, before any crossfade-pair experiment.
The fixed 40×40 px red QA marker and broad marker search windows remain unchanged.

Clean isolated stage: `/tmp/intide-motion-pkg13.QR2579/` (not installed). Five Meson
tests plus rounded geometry pass without build warnings (`makepkg-final.log`).
Focused production renderer/lifecycle checks and real protocol smokes pass Pixman
and GLES2/llvmpipe, including 30 ms marker directions and delayed/constrained handoff.
The live-damage test probe moved within the child so shorter travel cannot move the
probe outside its painted region; the input hit-test probe remains unchanged.
Archive extraction/stripped-build identity, metadata/dependencies/private-wlroots
checks pass. Archives 1–12 and exact 0001–0004/test-repaint remain unchanged.

```text
f85fe2973ef0137ac787c33eec570a4246383892128bd10405a6ed529197e942  labwc-intide-0.20.2-13-x86_64.pkg.tar.zst
```

Unchanged native/AA matrix and GPU-lifetime/sanitizer source proof are reused, not
rerun for this travel-only scalar change. No native hardware performance claim.

### Pkgrel 12 shorter entrances

Only shared fade-in travel changes from ±40 to **±27 logical px** (33% reduction,
rounded from 26.8). Positive below-window and negative unmaximize directions stay
unchanged. The 250 ms translation curve, current circular opacity, OLD exit travel
(+6 close/minimize; −6 max/unmax), lifecycle and rendering remain unchanged.
Endpoint/outside-clamp and every-millisecond travel assertions cover both directions.
The protocol client's fixed **40×40 px red marker is unchanged**; it measures scaling,
not entrance travel.

Clean isolated build: `/tmp/intide-motion-pkg12.leOJYG/` (not installed). All five
Meson tests and standalone rounded geometry pass with no build warnings. Focused
production renderer/lifecycle tests and real motion protocol smokes pass Pixman and
GLES2/llvmpipe, including direction/30 ms marker checks, fixed 40 px marker size,
delayed/constrained handoff and stale-ghost cleanup. Package extraction/stripped-build
identity, metadata/dependencies/private-wlroots checks pass. Archives 1–11 and exact
0001–0004/test-repaint inputs remain unchanged.

```text
bb9287c136ea6feca1d1db57762d2d8197cc24c72a87edf5da3543cd415b46d1  labwc-intide-0.20.2-12-x86_64.pkg.tar.zst
```

Logs/screenshots are in that isolated directory. Unchanged native/AA matrix and
GPU-lifetime/sanitizer source proof are reused, not rerun for this travel-only scalar
change. No new hardware performance or native explicit-sync claim.

### Pkgrel 11 circular alpha refinement

Only the opening-alpha scalar calculation changes to clamped circular ease-out.
Close/minimize/OLD fades, translation, directions, timing, state and renderer/lifetime
handling remain unchanged. Tests cover circle formula, midpoint/endpoints,
outside-range clamping and 1001 monotonic 0..1 samples, with unchanged translation.
Circular easing can cross the prior curves early; no all-progress ordering against
old curves is claimed or asserted. Standard C `sqrt` uses the existing math dependency.

Clean isolated build: `/tmp/intide-motion-pkg11.DLlMcr/` (not installed). Five Meson
tests and standalone rounded geometry pass with no build warnings. Focused production
renderer/lifecycle tests and real motion protocol smokes pass Pixman and GLES2/llvmpipe
using the clean package build/binary, including the unchanged 30 ms early-marker
samples, incoming directions and delayed/constrained handoff. Archive extraction,
stripped-build identity and metadata/dependency/private-wlroots checks pass.
Archives 1–10 and exact 0001–0004/test-repaint inputs remain unchanged.

```text
d66e5ae4dd978ea970956c6968aee9c54dc322b226a3b14cf3b99b5cfb7ae333  labwc-intide-0.20.2-11-x86_64.pkg.tar.zst
```

Logs and protocol screenshots are in that isolated directory. Unchanged pkg8 native/
AA-matrix and GPU-lifetime review proof, plus pkg9 sanitizer proof, are reused—not
rerun for this scalar alpha change. No new hardware performance or native sync claims.

### Pkgrel 10 alpha refinement

Only one production arithmetic expression changed: opening alpha is
`0.5 * (fast_translation_curve + ease_out_curve)`. Closing/OLD fades, all translation,
directions, timing and lifecycle remain unchanged. Focused tests check midpoint,
endpoints, monotonicity, 0..1 bounds and placement between both curves at 1001 progress
samples; existing translation/direction and delayed-handoff checks remain intact.

Clean isolated build: `/tmp/intide-motion-pkg10.5uBcDr/` (not installed). All five
Meson tests and standalone rounded geometry pass, with no build warnings. Focused
production renderer/lifecycle tests and real protocol motion smokes pass Pixman and
GLES2/llvmpipe using the clean package build/binary; delayed/constrained handoff,
directions, stale-ghost cleanup and scheduler-default silence remain covered.
Archive extraction/stripped-build identity, metadata/version/dependencies and private
wlroots checks pass. Archives 1–9 and exact 0001–0004/test-repaint remain unchanged.

```text
4468b6fe42e19ad6cbe1cba13a19ae521c0eccae9d9267b97c913a0662f6720c  labwc-intide-0.20.2-10-x86_64.pkg.tar.zst
```

Logs and protocol screenshots are in that isolated build directory. Unchanged native/
192-scene AA proof from pkg8 and focused sanitizer proof from pkg9 are reused, not
rerun for this one-line alpha refinement. Hardware performance remains untested.

### Pkgrel 9 refinement checks

Only opening opacity easing and incoming unmaximize direction changed in 0005;
renderer/snap patches, async wait/constrained-commit/shared-clock handling, OLD exit
motions, reduced-motion integration, caps/fences, source pins and scheduler 0 remain
unchanged. Focused fixtures check independent midpoint alpha, every millisecond of
unchanged translation, and map/minimize-restore/maximize/unmaximize directions.
Protocol smoke checks incoming marker direction as well as delayed/constrained handoff.

Clean isolated pkgrel 9: `/tmp/intide-motion-pkg9.8qojXv/` (not installed).
Five Meson tests plus standalone rounded geometry pass. Focused production renderer/
lifecycle tests pass Pixman and GLES2/llvmpipe; real protocol smokes pass both using
that archive's binary, including >210 ms delayed/constrained max/unmax commits and
max/unmax/minimize-restore direction checks. Strict `-Werror` Meson checks and
focused ASan/UBSan tests pass; Pixman LSan passes, driver LSan is disabled for GLES2.
Independent focused review found no findings. Screenshots/logs are in the clean
build's `motion-{pixman,gles2}/` and `visuals/`; strict/sanitizer evidence is under
`/tmp/intide-motion-refine.W3ltaf/`. Archive extraction, stripped-build identity,
version/dependencies/private static-wlroots checks pass. Old archives 1–8 and exact
0001–0004/test-repaint remain unchanged.

```text
450cdfdd0f76158f39686a80de9e15e6f1e871db9fc3a3b8b7d0f0cb15553d83  labwc-intide-0.20.2-9-x86_64.pkg.tar.zst
```

The unchanged 192-scene AA matrix and three native/frame/Xwayland smokes below
are **reused pkgrel-8 evidence**, not rerun for this easing/direction-only refinement.
No hardware timing, native explicit-sync stress or physical-display checks added.

### Pkgrel 8 baseline checks and limits

Pkgrel 8 clean isolated final build: `/tmp/intide-motion-final.3MHdlD/` (no install).
Five Meson tests, standalone rounded-geometry check, all three existing compositor
smokes, 192 Pixman/GLES2 AA reference scenes (four scales × eight transforms ×
three alpha cases × two renderers), and both new real protocol smokes pass.
No build warnings were observed. Independent source review found two async-handoff
issues in the initial candidate; both were fixed and focused rereview found no
remaining findings. The pkgrel-8 reviewed 0005 SHA-256 is
`4d3fb5bfd024588c3840d10b29aaa6f58ea0a67728ec6f4b4872de2a81d95ee7`.

```text
af2d6fe4ee72ce878c1c6d3381595030fa05f4e2628cc72fff720f7042ce3fdd  labwc-intide-0.20.2-8-x86_64.pkg.tar.zst
```

Pkgrel-8 archive extraction matches the smoke-tested package binary and the clean
build after normal stripping; version/dependencies/private static-wlroots checks
pass. Archives 2–7 and exact 0001/0002/0003/test-repaint inputs remain unchanged.
The superseded initial pkg8 archive is retained only under
`/tmp/intide-motion-release.V1AxJs/`, not used as the final candidate.

Mid/end protocol images/logs: `/tmp/intide-motion-final.3MHdlD/motion-{pixman,gles2}/`;
AA/shadow/half-opacity/retained-geometry renderer images: `visuals/{pixman,gles2}/`
in that same build directory. The 192-scene matrix and baseline smokes are in
`aa-smoke/` and `smokes/`. Strict/sanitizer build and logs:
`/tmp/intide-motion.8KV5BP/asan/`, `asan-reviewfix-*.log`.

`test-window-animation.c` links production compositor objects. It checks the exact
clock/easing/endpoints, single-composed alpha with overlapping translucent leaves,
AA plus shadow pixels (no halo), retained old geometry/no scaling, unchanged-target
reuse, same-size buffer damage, live input, reversal, async commit/timeout, reduced
motion, output loss, sibling teardown and resource/colour fallback. Pixman and real
GLES2/llvmpipe render/readback tests pass; strict `-Werror`, ASan/UBSan pass, and the
focused Pixman test is also LSan-clean. Driver LSan is disabled for GLES2 checks.

Optional protocol smoke (only an owned headless compositor/socket and test client):

```sh
python packaging/arch-labwc/smoke-window-animation.py \
  --binary /path/to/labwc --output /tmp/motion-pixman
# Add --renderer gles2 for the real software-GL path.
```

It covers map/live buffer refresh, minimize/restore, maximize/unmaximize, delayed
configures exceeding 210 ms and accepted constrained sizes (1263 vs requested
1280), rapid reversal, unmap/remap and destruction, checks a fixed-size marker
never scales, records mid/end screenshots, rejects stale ghosts and verifies scheduler
0 remains silent. Final-candidate baseline and AA matrix results are listed above.

Untested: native GPU explicit-sync client stress, multi-output/fractional-scale motion
on physical displays, sustained load, input-to-photon latency and hardware performance.
Software-GL captures are correctness evidence, **not a GPU timing or latency claim**.
The input-at-final-geometry policy is deliberate; native UX acceptance remains pending.

### pkgrel 7: snapped frames

`0004-snapped-borders.patch` uses actual edge/region/evacuated-region tiling state,
not `notifyTiled`, to remove the painted outline, side/bottom border margins and
external resize grab extents. Native caption/buttons remain; corners are square.
Unsnap restores borders, AA and resize extents, including state-only transitions.
Modifier/client-requested manual resize remains available and may unsnap.
Clean isolated build: `/tmp/intide-snap-release.kle6yy/`; four Meson tests and
all three compositor smokes passed (private test compositor only).

```text
492defe6b761bf0054a801eaf413eeb728df22cef70cf75e2e1cb0192c8c841b  labwc-intide-0.20.2-7-x86_64.pkg.tar.zst
```

Shadow policy and scheduler default (`0`) are unchanged.

`test-snapped-borders.c` links production compositor objects (no replicated SSD
logic), checking notification-disabled edge/region state, unchanged-geometry
transitions, SSD recreation, external hit testing, narrow windows and restoration.
A real `view_snap_to_region()` call checks cached-margin ordering before the
backend configure request with `notifyTiled` disabled.

## Antialiased client corners (pkgrel 6)

`0003-antialiased-corners.patch` replaces binary client-edge rendering with
**corner-only compositing on GLES2 and Pixman**. Native Cairo SSD top corners
remain unchanged. SSD client bottoms and outline-only CSD four-corner frames
get device-pixel coverage at integer and fractional scales. No desktop-colour
covers, full-window capture, CPU pixel readback, new dependency or live setting
is used. `0001`, `0002`, `test-repaint.c`, source pins and scheduler defaults
remain byte-for-byte unchanged. Old archives 2–5 are retained.

Each damaged corner first composes the client subtree at normal device
resolution, in its original stacking order and sampling geometry. A second
transparent target sums premultiplied **client × inner coverage + border ×
(outer − inner coverage)**. The whole result is composited OVER the real scene
once. This avoids both overlapping-subsurface 0.75-versus-0.5 coverage errors
and independent client/border OVER seams. Coverage uses cached, disjoint
1/64 bins from an 8×8 geometry quadrature, not texture supersampling. The small
private ADD blend mode is implemented for textures and rectangles in all three
backends; existing OVER/NONE optimizations remain unchanged. Single-pixel
buffer RGB now receives its opacity as well as alpha.

Fractional fringes and entire reserved corner squares are conservatively
non-opaque. Normal non-corner rendering and its source crop, transform,
filtering and colour metadata use the existing scene path. Popups remain on
the separate popup tree; input keeps the original binary mask, and masked
clients still cannot bypass clipping with direct scanout. Resizes, focus/theme
changes, squaring, fullscreen and Xwayland content-tree recreation update the
private group alongside the existing frame geometry; shadows are not grouped.

Intermediate producers have separate completion timelines, never the output
point. Client producer releases are published only after submission. Sum passes
wait for raw tiles; output samples wait for sums. Before cache overwrite,
explicit sum/output completion is bridged into DMA-BUF READ reservations.
Allocation/begin-pass/format failures keep the hard mask, not an unclipped
client. Cache resources follow node/output lifetime and normal renderer buffer
references; tile passes are submitted before starting the output pass.

### Limits and cost

AA is deliberately **disabled for Vulkan in pkgrel 6**. Its ADD implementation
compiles, but this builder's direct-target Vulkan readback returned all zeros
even for a plain-clear control without ADD. No Vulkan AA runtime success is
claimed. The gated hard-clip path did pass an isolated Vulkan compositor +
`grim` capture smoke (floating/maximized/tiled/fullscreen); screenshots/log are
in `build/vulkan-hardclip-smoke/`. Do not remove the gate until its group,
colour and synchronization pixel tests pass. No broad Vulkan harness/backend
repair was attempted.

The intermediate is ARGB8888, negotiated from renderable ∩ sampleable modifiers.
Only 8-bit SDR RGB outputs and sRGB/default primaries with sRGB/Gamma22/default transfer functions
are eligible. Wide-gamut/HDR/other output formats use the unchanged hard-clip
path rather than silently truncating their colour volume. SDR intermediate
rounding permits a few channel values of error; tests use a four-byte-value
per-channel tolerance. Gamma22 metadata prevents applying Vulkan's default
intermediate encoding twice if that path is later enabled.

Targets and bins are cached per client/output. Integer device translations reuse
bins; phase/transform changes rebuild bins without reallocating targets. Focus
colour changes reuse targets too. Each target side is `ceil(radius × scale)+1`,
capped at 256 device pixels; larger radii use hard clipping. Maximum two RGBA8
targets × four corners is 2 MiB/client/output, plus renderer objects and clip
regions. Ordinary radius-12 CSD at 2× uses about 20 KiB of target pixels.
No full-window intermediate allocation or bandwidth is added.

Each **damaged** corner adds two offscreen passes and one output tile draw,
plus intersecting client-leaf draws, two clears and nonempty coverage-bin draws.
Undamaged corners skip production and sampling. Initial allocation is two
buffers/corner; repeated frames, movement and partial damage allocate no new
render targets. Last-composed-frame counters live in private
`wlr_scene_output.rounded_stats`; they do not log per frame.

Measured isolated four-corner, radius-12 patterned root + overlapping child,
semitransparent border, full damage (draw count includes raw leaves, clears,
coverage bins and final tiles):

| Scale | Extra passes | Draws | Initial buffers | Target pixels/pass total |
| --- | ---: | ---: | ---: | ---: |
| 1 | 8 | 116 | 8 | 1352 |
| 2 | 8 | 200 | 8 | 5000 |
| 1.25 | 8 | 157 | 8 | 2048 |
| 1.5 | 8 | 168 | 8 | 2888 |

SSD bottom-only uses two corners instead of four. Actual draw counts depend on
intersecting leaves and coverage bins. These are operation counts, **not GPU
time, latency measurements or evidence that a 2 ms late-repaint budget remains
safe**. Recalibrate budgets on actual hardware; scheduler code/default 0 is
unchanged.

### Isolated checks and images

`makepkg` runs `test-antialiased-corners.c` under Pixman, in addition to existing
scene-mask, rounded-bottom and immutable repaint tests. Optional GL/software
reference checks and before/after images:

```sh
python packaging/arch-labwc/smoke-antialiased-corners.py /path/to/clean-build/src/build
```

This checks 1×, 2×, 1.25× and 1.5× checkerboards behind patterned translucent
client buffers with source crop and 180° buffer transform, opaque/translucent
overlapping child buffers with opacity, all eight output transforms,
semitransparent/transparent borders, premultiplied reference colours, opaque
ADD shortcut exclusions, restored OVER state, background and transformed
client-buffer partial damage versus full repaint, phase moves without buffer
allocation, byte-identical non-corner output against the hard-clip control,
and non-SDR-source fallback. Movement damage includes cached old
corner squares, preventing stale fringe pixels outside the old binary ring.
Child scene nodes exercise the
same group stacking as subsurfaces; this is not a protocol explicit-sync client
stress test. Existing `smoke-corners.py`, `smoke-native-frames.py` and
`smoke-xwayland-outline.py` also pass. The actual pkgrel-5/patched native SSD top
screenshot crop compared byte-identical; native top Cairo code is untouched.

Images/logs: `packaging/arch-labwc/build/aa-smoke/{before-pixman,after-pixman,after-gles2}/`
and `comparison-{1.00,2.00,1.25,1.50}.png`. Before images are actual renders with
the old binary-mask path selected in the isolated test, not retouched images.
Actual pkgrel-5 compositor screenshots are also retained in
`/tmp/intide-aa-baseline/pixel-smoke/`. Generated evidence is locally ignored.

Untested: native multi-output GPU explicit-fence stress, hardware timing/load,
protocol subsurface/popups interacting with every transform/crop combination, HDR AA and
Vulkan AA. GLES tests request `LIBGL_ALWAYS_SOFTWARE=1`; no native-session or
input-to-photon result is inferred.

### Source/design map

Let `L = src/labwc-97f28877a343e062f3178d201f0248cd9c2610cf` and
`W = L/subprojects/wlroots`, relative to this package directory:

- `L/src/ssd/ssd-border.c`, `L/src/ssd/ssd.c`: group geometry, colour, lifetime;
  unchanged native top assets are in `L/src/theme.c`.
- `W/types/scene/rounded.{h,c}`: bounded cache, coverage partition, producer
  ordering, format/colour fallback and explicit-to-implicit reuse fences.
- `W/types/scene/wlr_scene.c`: visibility/opacity, normal sampling reuse,
  damage, input and output integration; `W/include/wlr/types/wlr_scene.h`:
  private API/state. `W/types/scene/surface.c`: existing presentation/releases.
- `W/include/wlr/render/pass.h`, `W/render/{gles2,pixman,vulkan}/pass.c`,
  `W/render/vulkan/renderer.c`: private ADD implementation/shortcut guards.
- `test-antialiased-corners.c`, `smoke-antialiased-corners.py`: renderer-level
  reference, cost counters and generated-image checks.

## Timestamp policy fix (pkgrel 5)

The strict `now >= last_presentation` assumption in pkgrel 3/4 was incorrect for
DRM. The [Linux DRM timestamp contract](https://github.com/torvalds/linux/blob/v6.18/include/drm/drm_crtc.h#L884-L918)
explicitly allows a timestamp in the future while scanout is inside vblank.
Pinned wlroots forwards that timestamp before emitting the frame event.

A read-only GETSEQUENCE test on this machine found 103 of 2,000 timestamps ahead
of the clock sampled **after** the ioctl, with a maximum lead of 446,424 ns.
That confirms future timestamps occur, not that this mechanism caused every
pkgrel 4 `phase` fallback. Getter samples are not flip-callback observations.
Evidence: sibling `wl-latency/results/drm-clock-20261113T193005Z/`.

Pkgrel 5 uses checked signed elapsed time and this conservative policy:

```text
elapsed = now - last_presentation
elapsed <= -refresh or elapsed >= refresh: immediate fallback
remaining = refresh - max(elapsed, 0)
```

A future lead smaller than one refresh can therefore be used, but it never
grants more than one refresh period from `now` before the predicted deadline.
Rendering is earlier than an unclamped `last_presentation + refresh` prediction
by the ahead amount. A whole-period/far-future lead, stale phase, malformed
clock data, and all existing backend/session/VRR/tearing/configuration guards
still fall back. The one-period bound is defensive policy, **not** a DRM promise
about maximum lead or a hardware-calibrated tolerance. Default remains `0`.

Regression tests cover cross-second future time, exact boundaries, overflow,
diagnostic acceptance parity, and correlation against the clamped target.
The summary adds `future` (successfully armed, non-coalesced deferrals using a
future timestamp) and `maxahead_ns` for those decisions. Native activation and
latency improvement must still be measured after installing this build.

## Scheduler diagnosis (pkgrel 4 and later)

Pkgrel 4 changed diagnostics, **not scheduling decisions**. With a positive
render budget it counts per-output activity without per-frame logging. Explicit
SIGHUP/reconfigure prints one `labwc-repaint` stderr line per nonempty output
interval and resets counters. Default `0` stays silent. No extra configuration
switch is needed. Summaries contain output/scheduler metadata, not input or
window contents.

After separately installing the diagnostic package and restarting native labwc,
keep the same budget/display settings. From a terminal inside that session:

```sh
labwc --reconfigure  # snapshot/reset previous activity; do not change config
# Run the same 30-click probe, retaining CSV and stderr.
labwc --reconfigure  # snapshot the measurement interval
journalctl --user -b _COMM=labwc --since '5 minutes ago' --no-pager \
  | grep 'labwc-repaint'
```

If this session does not journal compositor stderr, retain the session's own
stderr log instead. The first summary is the reset boundary; the second covers
the test interval. Reconfigure also invalidates the scheduling prediction, so
retain warmup exclusion and never include that operation inside a timed trial.

Interpretation:

- `deferred=0`: no timer was successfully armed. Fallback counters identify the
  first failing guard (`flip`, `vrr`, `tearing`, `config`, `phase`, `deadline`).
  `phase` means invalid/non-DRM timing; `deadline` means stale phase or too little
  remaining time. `armfail` counts attempted timer arming failures.
- `future`/`maxahead_ns` (pkgrel 5+) show accepted future-timestamp deferrals,
  not every future presentation event. Compare them with other phase fallbacks;
  GETSEQUENCE measurements alone cannot attribute the compositor's branches.
- `deferred>0` alone is not proof new client pixels were rendered. Check
  `deferredbuffers`, actual buffer commits during timer execution, and `matched`,
  their presentations matched by output commit sequence.
- `missed` counts matched presentations at least half a refresh after the stored
  target. Many misses with successful deferral suggest an insufficient deadline
  margin; that does not identify GPU time or justify lowering the budget.
- `untracked` counts overwritten correlation slots/invalid timestamps; `awaiting`
  is an unresolved slot at snapshot time. Correlation uses bounded storage, not
  an unbounded event history. Counts are output-wide, not per-probe trials.
- `skip_unusable`/`skip_session` mean no repaint was attempted; they are not
  immediate commits. `commits` counts successful output commits, while `buffers`
  counts the subset carrying a buffer.

No output/session/VRR/tearing guard is removed, and no stale presentation phase
is extrapolated merely to make `deferred` increase. The pkgrel 4 counters narrowed
the failure to phase acceptance; attribution after the bounded timestamp fix
requires another native counter interval.
