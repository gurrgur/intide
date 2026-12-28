# Fractional geometry and physical-pixel outlines

Intide's labwc package uses a private, statically linked wlroots scene graph. The
fractional-geometry changes belong to that package; they do not replace a system
wlroots library or change its public ABI.

## Rendering contract

Logical geometry must retain fractional coordinates until output-local framebuffer
projection. Integer Wayland protocol fields remain integers; they are not a reason
to round intermediate render geometry. Pkgrel 17 adds `0009-fractional-geometry.patch`;
scene positions/extents use doubles, and labwc retains position residuals across its
integer protocol geometry and movement/restore workflows.

For eligible fractional-scale client content, native buffer/source-viewport pixel
dimensions should survive projection without resampling merely because a window
moves. Genuine scaling remains necessary for integer-buffer-scale clients,
intentional viewport scaling, and outputs whose scale differs from the client's
buffer resolution. Native-size eligibility is a bounded correction of at most one
physical pixel relative to the output-scaled logical extent; it is not arbitrary
buffer stretching. Matching the physical grid can clip or extend an edge slightly.
Nearest filtering alone is not a fix: it can hide blur while losing or duplicating
pixels.

Square border edges are plain scene rects. A border rect may reference its
window (`frame_reference`/`frame_client`): its edges are projected against the
client's projected box, so a border always meets a native-size client buffer
without a one-pixel gap or overlap. Outside the client, decoration thickness is
`floor(logical * scale)` device pixels, at least 1: a nominal 1px border is 1px at
100% and 175%, 2px at 200%. The caption band and the border above it are floored
separately, so all four borders match. Referenced rects never claim opaque
coverage. Client-owned CSD strokes may legitimately need filtering.

A client may build its window from adjacent surfaces, like Intty and libdecor with
their titlebar subsurface, so that no single buffer holds the client box. Each edge
then follows the largest buffer that overlaps the client and reaches that edge.

Rounded corners (pkgrel 45) are drawn by the renderer from analytic rounded-rect
shapes in framebuffer pixels: the client and caption trees are clipped to the
border's inner edge and each corner is a small rect clipped to the outer edge with
the inner one cut out, all antialiased per pixel. The straight edges keep the
device-pixel thickness above; at fractional scales the curved corner may meet a
floored edge with a sub-pixel step.

Render projection, damage, visibility, opaque coverage, clipping, input mapping and
animation captures need consistent geometry. Mixed-scale outputs require
output-local projection rather than one global snapped window position.

## SSD titlebar movement (pkgrel 29)

The outer SSD titlebar tree shares one projection anchor at the window/client
origin. Buttons, app icons, text and hover rectangles therefore use fixed local
pixel offsets instead of separately rounding their absolute screen coordinates.
This prevents one-pixel wobble at 1.5× while the window moves. The titlebar fill
keeps its existing native client/frame reference correction; client surfaces and
subsurfaces are not given a new anchor.

The follow-up patch includes real decorated-window crop comparisons and synthetic
fractional-motion checks, including incremental versus full repaint. It applies
over pristine test fixtures so Ubuntu's published source orig remains unchanged.

## AMD DCC submission boundary

Repeated GLES tests found a partial-repaint backdrop/blend error on compressed AMD
DCC output buffers. CPU-backed source buffers and disabling explicit synchronization
did not remove it. Linear output targets or an intra-pass asynchronous submission
boundary did. No GL/API ordering defect was established; this is an observed driver
coherency workaround, not a claim that client acquire/release synchronization was
invalid.

The original cached-corner boundary remains, at most once per drawn group/output
pass. Release 30's sparse-occlusion tests also exposed stale backdrop reads under
ordinary shadows outside those tiles, including with the baseline renderer. The
GLES pass now tracks opaque overwrites and adds an asynchronous `glFlush()` before
the next destination-blended draw on compressed AMD targets. Existing corner
boundaries reset that pending-write state. This is not a flush per antialiasing bin.

Linear, non-DCC, non-AMD and non-GLES targets incur no additional boundary.
Producer timelines, acquire waits and release points remain intact. No `glFinish`,
CPU wait, global driver flag or output-wide repaint is introduced. DCC submission
cost is real and must be separated from CPU fastpath gains in comparisons; remove
the workaround only when repeated transformed partial/full GPU regressions pass
without it.

## Real-protocol regression

From the repository root:

```sh
python packaging/arch-labwc/smoke-fractional-scale.py \
  --binary /path/to/labwc --output /tmp/intide-fractional
python packaging/arch-labwc/smoke-fractional-scale.py \
  --binary /path/to/labwc --output /tmp/intide-fractional-gles2 \
  --renderer gles2 --render-node /dev/dri/renderD128
python packaging/arch-labwc/smoke-fractional-scale.py \
  --binary /path/to/labwc --output /tmp/intide-fractional-near2 \
  --scales 1.99609375
```

The harness needs existing `cc`, `pkg-config`, `wayland-scanner`, Wayland development
protocols, `wlr-randr`, `grim` and Pillow. It creates private HOME/XDG directories,
headless compositor/client sockets and configuration, without inherited host session
or display variables. It does not install packages, restart the desktop or inject
host input. GLES2 uses a DRM render node, not a display modesetting device.

Default matrix: 360 cases across scales 1, 1.25, 1.5, 1.75, 2 and 2.25; native
clients, CSD margins, subsurfaces, full SSD and outline-only CSD; six placement
phases and two sizes. Extent, checkerboard grayscale/parity and exact compositor
border widths are checked independently. These are separately mapped placements,
not continuous dragging or a mixed-output integration test.

Output-management scale uses 1/256 quanta; the client fractional-scale protocol uses
1/120 quanta. `1.99609375` is an exactly representable output scale just below 2,
while the client's advertised preferred scale is 240/120. Tests use actual client
buffer metadata, not an assumption that both scales are identical.

Physical test modes have integral logical dimensions. Otherwise `grim` can itself
resample the capture and invalidate pixel-level assertions. Two equal captures
exclude unfinished map/commit frames. Checker self-tests reject both bilinear blur
and nearest-resampled duplicate pixels; parent CSD frame tests permit legitimate
antialiasing but reject gaps.

## Transformed motion and partial repaint

After preparing the pinned wlroots sources through `makepkg`, run:

```sh
python packaging/arch-labwc/smoke-fractional-motion.py \
  --binary /path/to/labwc --output /tmp/intide-fractional-motion \
  --renderer gles2 --render-node /dev/dri/renderD128 \
  --scale 1.75 --transform 270 --actions motion --steps 48
```

Use `--actions mixed` to interleave SHM checker redraws and moves. The probe binds
virtual keyboard and screencopy protocols only on its private compositor socket.
A persistent `copy_with_damage` session captures raw SHM pixels; no screenshot
rescaling is involved. An always-mapped transparent overlay damages unchanged
pixels over the whole output to obtain a same-scene full-repaint reference. The
harness verifies bounded partial damage, full-output reference damage, equal
checker bounds, exact pixel equality and a second stable full reference.

By default seven intervening frames use callbacks without synchronous GPU readback,
and references occur every eight actions. This drains prior full-repaint buffer-age
history instead of forcing a full repaint after every move. These are bounded
checks, not proof against all asynchronous GPU corruption: capture operations can
still affect timing. Test protocol XMLs are read from the prepared pinned wlroots
source tree; `xkbcommon` development files are also needed for the helper.

## Original pkg16 baseline

Installed/extracted labwc-intide 0.20.2-16 binary SHA-256:

```text
95ab38dc8be19302079f1adf8d55d2316d744b288d79324d6edfa6ed9b59fa61
```

With the final harness:

| Renderer / matrix | Pass | Pixel failures | Execution errors |
| --- | ---: | ---: | ---: |
| Pixman, six default scales | 217/360 | 143 | 0 |
| GLES2, scales 1/1.5/2/2.25 | 169/240 | 71 | 0 |
| Pixman, near-2 scale | 0/60 | 60 | 0 |

All scale-1/2 controls pass. Fractional failures include changed client extents,
checkerboard resampling and position-dependent outline widths. Scene conversion
uses independently rounded endpoints, so a 401-logical-pixel surface at scale 1.5
can alternate between 601 and 602 physical pixels after a one-logical-pixel move.

Baseline evidence: `/tmp/intide-fractional-baseline-final/` contains `pixman.log`,
`gles2.log`, `near2.log`, and per-run screenshots, protocol metadata and
`results.json`. These temporary artifacts are evidence from this development
machine, not package dependencies.

## Final pkg17 validation

Frozen stage: `/tmp/intide-frac17.DuPP4H`. Exact build/runtime commands, renderer logs,
raw captures, result JSONs, hashes and cleanup evidence are indexed by
`v/REPORT.md` and `v/COMMANDS.md` there. The final patch SHA-256 is
`7b50b030102fce9898b29a281681460d801620fd23ba0c1ad14627d2fbffdc3c`.

Clean Arch `makepkg --cleanbuild --noconfirm` passed with production optimization
and LTO (`-O2 -flto=auto`) and hardening intact: **8/8 Meson**, **2/2 then-present helper CTest**, and the
rounded-geometry fixture. Standalone source archive checksums, patch order,
private-static wlroots packaging and ELF dependency checks passed. The separate
0007 shadow patch remains excluded.

Tests against the **actual extracted package binary**, not a development binary:

| Check | Result |
| --- | --- |
| Stationary Pixman, six default scales | 360/360 |
| Stationary AMD GLES2, six default scales | 360/360 |
| Near-2 GLES2, output 1.99609375 | 60/60 |
| Mixed redraw/motion, 175%, output rotated 270° | 96 actions, 12 exact partial/full comparisons, no differences |
| Pure motion, same scale/transform | 96 actions, 12 exact comparisons, no differences |
| Native frames | Normal/maximized metrics, hover/pressed targets, active/inactive, CSD reconfiguration, light/dark themes pass |
| Animation and exiting tails | Pixman and GLES2 pass, including rapid cleanup, reversal, async configure and layer/workspace boundaries |

The production-linked scene fixture also passed **three complete GLES2 matrices**
with ordinary driver flags. Coverage includes eight scales from 0.75 through 2.25,
eight output/buffer transforms, square/rounded shapes, fractional positions,
cropped buffers, mixed outputs, shared subsurface clipping, partial/full repaint,
snapshots and caption joins. The fixture injects a failed first corner producer
wait, verifies a later draw consumes the submission boundary, and checks recovery.
Each run recorded 3,394 AMD-DCC-only flushes over 7,170 captures, with at most one
per drawn group/pass and zero for explicit-linear/unrelated draws. The injected
`eglWaitSyncKHR failed` log is expected, not a spontaneous driver failure.

Independent static reviews covered the original change, caller corrections,
shared clipping, the AMD DCC boundary and its skipped-draw error path; final deltas
had no remaining findings. Source equivalence to the frozen reviewed tree passed.

Final archive SHA-256:

```text
9770c8c7e707cc5f0f002e0cfe4d1776ded6f42f512b95012ff0a0908f7e7482  labwc-intide-0.20.2-17-x86_64.pkg.tar.zst
1df88ebf97620f1025a23065c154f934684ded40fd611ad22a01e3e793cebda1  labwc-intide-0.20.2-17.src.tar.gz
```

Validation used read-only-host namespaces, private session/configuration/runtime
and an AMD Radeon 780M render node; no installation, desktop restart or host input
was performed. Zero test processes or sockets remained. Physical-display/scanout,
other GPUs, Vulkan/HDR and performance are **not certified**. In particular the
AMD DCC workaround's extra submission cost is unmeasured. Broad Intide Python/UI
checks were not rerun for pkgrel 17: no shell production code changed. Its helper
emitted a `$srcdir` reference warning; that helper is removed in pkgrel 18.
Standalone source verification passed.

## Pkgrel 18: inspector removal

The current build applies 0001–0006 followed by 0009, without the former inspector
patch. Rebased 0009 SHA-256:
`98d90fd10e806d37f33337adbe21442987a3b66cb54b9a4b28ec135578a4c7b4`.
Only its Meson test linkage/context changes: all 31 non-Meson production files
introduced or modified by the fractional patch remain byte-identical to pkgrel 17,
including the AMD DCC workaround. The seven remaining Meson tests and rounded
fixture remain enabled; no inspector helper, dependencies or GUI tests are built.

Clean pkgrel 18 validation passed seven Meson tests plus rounded geometry, archive
absence/dependency checks, and standalone 19-source checksum/order checks. Fresh
AMD GLES validation passed the full 7,170-capture matrix, 60 stationary 150% cases,
96 transformed-motion actions with 12 exact partial/full comparisons, native frames,
animations and exit stacking. The isolated labwc Python suite passed 49 tests;
static removal review had no findings. Exact commands and limits:
`/tmp/intide-noinsp18.mqwZLH/v/REPORT.md`.

```text
279ea665c8be43580cf18e26ba4acf3328935ffa8da44cdf82f13c0489361868  labwc-intide-0.20.2-18-x86_64.pkg.tar.zst
4bf8e65dbbbff7c595f0f31dee3e93c1a9fe2d96d6062cbdb5910ba2337bbf1c  labwc-intide-0.20.2-18.src.tar.gz
```

The archive has no inspector code, payload or dependencies. Its `.BUILDINFO` can
still list SDL3/CMake as preinstalled build-host packages; those are not runtime
requirements. No installation or live profile change was performed. Physical-display
and performance limits from pkgrel 17 still apply.
