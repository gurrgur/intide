# Labwc input-to-presentation latency investigation

Read-only investigation of the local labwc-intide 0.20.2-2 build. No renderer,
input, refresh, VRR, compositor or application settings were changed. Source
inspection identifies mechanisms, not measured physical input-to-photon latency.

## Live observations

- AMD HawkPoint / amdgpu, one DRM device.
- eDP-1: 2880×1800 at 120 Hz, scale 2, position (0,0), adaptive sync **off**.
- Read-only KMS query showed primary plane 210 and hardware cursor plane 377
  both attached to CRTC 382 with nonzero framebuffers. This proves cursor-plane
  use at that instant, not uninterrupted hardware-cursor use.
- No explicit WLR renderer/software-cursor/atomic/modifier overrides were found
  in the compositor's initial environment. EGL/GLES provider libraries were
  loaded and amdgpu graphics-engine counters were nonzero. This is evidence of
  GPU use, not a definitive renderer-selection trace.
- Firefox 160.0 has a Wayland socket connection. `about:support` remains the
  definitive check for its window protocol and WebRender configuration.
- Saved Wayfire configuration requests the same mode/scale, but `vrr=true`.
  That is not proof the previous session successfully enabled VRR.
- Saved Wayfire config has no `max_render_time` or `dynamic_repaint_delay`
  override. Installed schema defaults are -1 and false respectively.
- Existing libinput logs report occasional touchpad "Touch jump detected and
  discarded" kernel bugs. These can explain intermittent lost/jumpy motion,
  not by themselves a steady extra display-frame latency.

Observations: `/tmp/intide-latency-runtime.json`, `/tmp/intide-latency-kms.txt`.
`modetest -M amdgpu -p` was used only to read resources/properties; no mode or
property was written.

## Source roots

- `L`: `packaging/arch-labwc/src/labwc-97f28877a343e062f3178d201f0248cd9c2610cf`
- `W`: `L/subprojects/wlroots`
- Vanilla wlroots pin: `d783533489e1f75d6886c2ab5c5960090ef268f8`.

Line numbers describe the current patched checkout. Only the private wlroots
scene implementation/header differ from the vanilla wlroots tree; cursor,
DRM, scheduling and swapchain paths are stock at this pin.

## Ranked mechanisms

### 1. Cursor movement is coupled to output commits

This is relevant even with an active hardware cursor plane:

1. Labwc calls `wlr_cursor_move()` immediately while processing motion:
   `L/src/input/cursor.c:880–901`.
2. `W/types/output/cursor.c:38–45` moves the hardware cursor and marks the
   output as needing a frame.
3. `W/backend/drm/drm.c:1199–1226` stores the new cursor coordinates. It does
   **not** issue an immediate cursor-position KMS ioctl.
4. Coordinates are placed in an atomic output commit:
   `W/backend/drm/atomic.c:538–561`.
5. `W/types/output/output.c:848–863` defers scheduling while a frame is pending.
   Flip completion emits the next frame event:
   `W/backend/drm/drm.c:2069–2086`.

During continuous presentation, a move arriving after the current commit cannot
update that already-submitted frame. It can wait for a later commit/refresh.
Hardware cursors avoid scene rasterization but are not automatically immediate
or asynchronously updated in this backend.

**Strong candidate for pointer feel; contribution has not been timed.**

### 2. Early rendering and client frame-callback phase

`L/src/output.c:252–282` handles the output frame by:

1. Building/rendering/committing the scene.
2. Taking a monotonic timestamp.
3. Sending client `frame_done` callbacks.

The wrapper is `L/src/common/scene-helpers.c:99–165`. Labwc has no late-repaint
budget/deadline timer in this path. If a callback-paced client produces a newer
buffer after this callback, it cannot be part of the commit that just happened.
It must target later output work. Slow scene build/commit also delays callbacks
and progress of the compositor event loop.

For this display, one refresh period is **1000 / 120 = 8.33 ms**. Missing a
usable presentation opportunity can add a refresh interval. This is a timing
model, not a measured 8.33 ms regression or a mandatory extra frame on every
input event.

Firefox's APZ can avoid waiting for page-content repaint, but it cannot bypass
Firefox compositing, buffer submission, compositor selection and display
scanout. Callback phase can therefore affect scrolling as well as animations.

**Strong candidate; needs correlated input/client/commit/presentation timing.**

### 3. VRR/configuration mismatch

Current labwc has adaptive sync disabled; the saved Wayfire profile requests it.
VRR changes presentation pacing and must be matched in an A/B comparison. It is
not a guaranteed fix: hardware support, workload cadence and max refresh matter.
No VRR setting was changed by this investigation.

### 4. Local rounded-corner/outline patches

Certain extra work exists, but no fixed frame delay was added:

- Masked ancestors reject direct scanout: `W/types/scene/wlr_scene.c:2133–2138`.
- Scene rendering already requires a single eligible render-list entry for
  direct scanout (`:2510–2517`). A floating window with visible decorations,
  background or taskbar is commonly ineligible even without the mask.
- Added region/ancestor processing affects visibility, opaque regions and hit
  testing (`:295–318`, `:617–628`, `:1449–1459`, `:1540`, `:2626`). It is not
  per-pixel CPU masking and does not add an offscreen mask render pass.
- Equal masks return before visibility/damage updates (`:792–796`); there is no
  unconditional continuous-damage loop from the patch.
- The patch does not directly disable hardware cursors or change buffer count.

There is also a source-supported output-local/global coordinate mismatch in
opaque-mask calculation (`:1528–1540` versus `:304–309`). It could increase
blending on nonzero-origin outputs. The current single output starts at (0,0),
so this mismatch does not explain the present setup. It remains a separate
correctness issue, not fixed during this read-only investigation.

**Possible CPU/GPU overhead; not established as the cause of perceptible lag.**

## Things not supported by the evidence

- No intentional mouse/scroll debounce was found in labwc's normal forwarding
  path. Axis forwarding is immediate (`L/src/input/cursor.c:1441–1468`).
  `wl_pointer.frame` there is an input batch, not display-vsync batching.
- Four swapchain slots (`W/include/wlr/render/swapchain.h:8`) do not mean four
  queued display frames. DRM rejects a second new-buffer flip while one is
  pending (`W/backend/drm/drm.c:988–996`).
- No routine GLES `glFinish` was found in normal render submission. A readback
  path does call it (`W/render/gles2/texture.c:205`), so screenshot-heavy timing
  experiments can perturb the pipeline.
- There is no evidence that selecting Vulkan, disabling hardware cursors,
  enabling tearing, or removing outlines will improve this machine's latency.
  Those would be behavior-changing experiments, not harmless diagnostics.

## Comparison with Wayfire and Mutter

Wayfire 0.11 has a supported late-repaint window through `core.max_render_time`.
With a positive budget it can send callbacks before the delayed repaint,
allowing newer client content into the upcoming commit. Its default -1 disables
that delay; the saved local configuration does not override it. Therefore
"Wayfire supports late rendering" does **not** prove that feature explains the
user's previous Wayfire result.

Mutter 51 sources use predicted presentation timing, adaptive render budgets
and a separate native KMS cursor-management path. These provide concrete ways
to sample/submit closer to presentation. Dynamic triple buffering can reduce
missed refreshes under load, but additional in-flight work can also increase
latency; it is not proof of universal lower latency. Upstream 51.0 code was
inspected for this comparison; installed 51.1 was not separately diffed.

Sources:

- [Wayfire render scheduling, v0.11.0](https://github.com/WayfireWM/wayfire/blob/v0.11.0/src/output/render-manager.cpp)
- [Wayfire core defaults](https://github.com/WayfireWM/wayfire/blob/v0.11.0/metadata/core.xml)
- [Mutter frame clock, 51.0](https://github.com/GNOME/mutter/blob/51.0/clutter/clutter-frame-clock.c)
- [Mutter KMS cursor manager](https://github.com/GNOME/mutter/blob/51.0/src/backends/native/meta-kms-cursor-manager.c)
- [Firefox APZ architecture](https://firefox-source-docs.mozilla.org/gfx/AsyncPanZoom.html)
- [Firefox Wayland vsync source, current upstream](https://github.com/mozilla-firefox/firefox/blob/main/widget/gtk/WaylandVsyncSource.cpp)
- [Historical labwc latency discussion](https://github.com/labwc/labwc/discussions/1810)

The historical discussion contains photodiode measurements on other hardware
and versions; it is supporting context, not a benchmark of this installation.

## Recommended next investigation

1. Control resolution, refresh, scale and VRR across sessions. Confirm Firefox's
   native Wayland/WebRender backend. Separate cursor-only tests from scrolling.
2. Instrument a diagnostic compositor build at input receipt, cursor-position
   update, client axis delivery, frame-callback send, render start/end, KMS
   submission and presentation completion. Keep clocks correlated and tracing
   bounded; protocol logs can expose private application data and add overhead.
3. Compare the present immediate-render path with a measured late-repaint budget
   and fresher cursor-plane submission. Do not simply move `frame_done` earlier
   without separating callback scheduling from repaint and checking missed frames.
4. Use an owned test client's `wp_presentation` feedback for pipeline timing.
   It cannot inspect Firefox's surfaces. For physical input-to-photon latency,
   use a high-speed camera/photodiode; screen capture misses hardware-cursor and
   panel timing and can change the render path.

No code fix, compositor restart, profiling attachment, hardware benchmark or
physical latency comparison was performed. The first two mechanisms are the
best source-supported investigation targets, not yet proven root causes.
