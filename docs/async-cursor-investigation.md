# Asynchronous hardware cursor investigation

Investigation date: **2026-11-18**. Read-only feasibility study; no implementation.

## Executive summary

The investigation supports prototyping an independent hardware-cursor update
path in **wlroots' DRM backend**. Wayfire already processes pointer motion quickly;
our current backend queues cursor coordinates for a later output commit instead
of submitting an independent position update immediately.

Linux 7.3.4's AMD display driver contains a genuinely asynchronous cursor-update
path. A likely implementation can retain atomic primary-framebuffer presentation
while assigning consistent legacy ownership to the cursor plane. **No kernel
change is yet shown to be necessary, but successful operation on the running
system has not been demonstrated.**

This is not a one-line ioctl addition. Cursor-plane ownership, pending commits,
image lifetimes, modesets and fallback must be handled together.

## Scope and evidence

Investigation was read-only. No compositor restart, backend switch, display
modeset, tearing configuration, or cursor-position/image ioctl was performed.

Observed stack at investigation time:

| Component | Observation |
|---|---|
| GPU | AMD HawkPoint, PCI ID `1002:1900`, using `amdgpu` |
| Running kernel | `7.3.4-1-cachyos` |
| wlroots package | `wlroots0.20 0.20.2-1` |
| Wayfire package | `wayfire-wfde 0.11.0-10` |
| Display | eDP-1, 2880×1800 at approximately 120 Hz |

Evidence comprises the recorded Wayfire trace, local wlroots source, read-only
KMS resource/capability queries, and upstream Linux source pinned to **v7.3.4**.
That upstream tag is the running kernel's baseline version, **not verification
of every CachyOS patch or the exact loaded driver binary**. Kernel tracing/debug
files were root-only and were not accessed with elevated privileges.

## What the cursor trace shows

Analyzed file: `wfde-trace-1869699-23782175.json`, captured locally under
`/run/user/1000/`. It contains about 4.14 seconds, 862 motion events, 221 output
commits/presentation feedback events and **zero dropped trace events**.

wlroots reported hardware-cursor visibility for all 221 commit snapshots and no
software-cursor draws. The configured compositor/client budgets were **4 ms /
3.5 ms**, with no adaptive-budget events. Reported refresh interval was 8.333 ms.

| Observed interval | Median | 95th percentile |
|---|---:|---:|
| Motion receipt → logical cursor update | 22 µs | 36 µs |
| Motion receipt → dispatch complete | 59 µs | 86 µs |
| Output commit → reported presentation, excluding first frame | 3.45 ms | 3.65 ms |
| Selected position update → reported presentation, excluding first frame | 5.49 ms | 5.67 ms |

The composition CPU span was approximately 0.41 ms median. Scheduled steady-state
frames reached their predicted refresh; the five-vblank gap coincided with a
pause in incoming motion. Occasional 9–12 ms-old selected positions also aligned
with sparse input rather than large pointer-processing stalls.

The strongest anomaly was the **first submitted frame after compositor idle**:

```text
424.242 ms  motion received
424.283 ms  logical position updated
425.375 ms  output committed
454.409 ms  reported presentation
```

That is about **30.17 ms from receipt to reported presentation**, including
**29.03 ms after commit**. Other motion events were processed during that wait.
The scheduler used its immediate-repaint fallback, so its repaint-delay timer
was not responsible for this particular stall. DRM flip scheduling/display
wake-up is an investigation target, not an established cause; PSR, power-state
transitions and driver behavior were not measured.

These figures are **not physical mouse input-to-photon measurements**. Commit
snapshots record the latest logical position observed by the tracer, not proof
of the cursor-plane position latched by hardware. Intermediate input may be
coalesced. Source event timestamps have 32-bit millisecond resolution and were
not treated as a calibrated physical input clock. The trace contained no client
repaint activity, so it is not a rendering-load or scrolling benchmark.

## Current wlroots behavior

Relevant local source is under
`packaging/arch-wayfire/src/wayfire-0.11.0/subprojects/wlroots/`:

- `types/output/cursor.c`: hardware cursor movement calls the backend's
  `move_cursor` hook, then marks the output as needing a frame.
- `backend/drm/drm.c`, `drm_connector_move_cursor()`: transforms/stores
  `cursor_x` and `cursor_y`; it does not submit an immediate position ioctl.
- `backend/drm/atomic.c`, `atomic_connector_add()`: includes cursor-plane state
  and coordinates in normal output atomic commits alongside primary-plane state.
- `backend/drm/legacy.c`: cursor image/position ioctls are also applied during
  frame commits. Merely selecting wlroots' existing legacy backend is therefore
  not a solution.

A hardware cursor avoids painting the pointer into the desktop framebuffer.
That does **not** automatically make its update scheduling independent of
Wayfire's rendering/output-commit cadence.

## Driver capability versus usable API

Read-only `drmGetCap()` queries on `/dev/dri/card1` returned:

| Capability | Value |
|---|---:|
| Monotonic presentation timestamps | 1 |
| Legacy async page flips | 1 |
| Atomic async page flips | 1 |
| Advertised cursor width/height | 256×256 |

The cursor dimensions are an advertised valid size, not proof of a universal
maximum. **Neither async page-flip capability establishes async cursor-motion
support.** They describe framebuffer-flip interfaces.

Three distinct operations must not be conflated:

1. **Independent cursor update:** need not redraw the desktop framebuffer.
2. **Nonblocking submission:** ioctl returns without waiting; hardware can still
   apply the update at vblank.
3. **Asynchronous cursor update:** not synchronized to vblank; may jump ahead of
   queued state when the driver permits it. It is not guaranteed zero-delay or
   immediate panel visibility.

### AMD's asynchronous cursor path

Linux v7.3.4's AMD driver implements `atomic_async_check` and
`atomic_async_update`. Its legacy cursor update path sets `legacy_cursor_update`
and attempts `drm_atomic_helper_async_check()`.

The inspected path:

- Supports eligible native cursor-plane updates, not AMD overlay-cursor mode.
- Requires a single-plane update without a modeset or CRTC reassignment.
- Rejects an update carrying a fence and can return `-EBUSY` if an earlier commit
  modifying that plane has not completed hardware programming (`hw_done`).
- Programs cursor attributes/position through AMD Display Core when accepted.

These are kernel-internal hooks and checks, **not a generic userspace flag that
can be added to any atomic cursor-position request**. Current native/overlay
cursor mode and successful fast-path execution on this machine remain unverified.

### Why adding atomic flags does not solve this

`DRM_MODE_ATOMIC_NONBLOCK` changes submission/blocking behavior, not vblank
synchronization.

For `DRM_MODE_PAGE_FLIP_ASYNC`, Linux v7.3.4's atomic ioctl permits changed
framebuffer-related plane properties, but rejects changed cursor position
properties such as `CRTC_X` and `CRTC_Y` on that path. AMD also distinguishes
native cursor updates from non-primary async framebuffer flips.

Consequently, **atomic cursor X/Y commit + `PAGE_FLIP_ASYNC` is not the required
movement fast path on the inspected stack**, even though the device advertises
atomic async page-flip support. Enabling desktop tearing is not a substitute.

## Recommended prototype

The most promising userspace route is a wlroots DRM-backend mode with:

- Atomic primary-framebuffer presentation retained.
- Cursor image setup/hiding consistently controlled by the legacy cursor API.
- Prompt `drmModeMoveCursor()` submissions for position changes.
- No explicit cursor-plane properties in ordinary primary-frame atomic commits
  while that cursor plane is legacy-owned.
- Explicit handling of buffer ownership/lifetimes, hotspots, transforms, scaling,
  output disable/modeset/hotplug, and software-cursor fallback.
- Avoidance of unnecessary scene repaint requests after successful independent
  movement, rather than continuing to wake the desktop renderer for every move.

The kernel explicitly warns against combining explicit atomic control and legacy
cursor ioctls for **the same cursor plane**. A direct `drmModeMoveCursor()` call
inserted into today's atomic-owned cursor implementation is therefore not an
acceptable implementation. Primary-plane atomic use is a separate ownership
question; modeset transitions and driver-added state still require validation.

The legacy API may fall back to a synchronized path when async checks fail. An
ioctl returning success alone does not establish asynchronous execution. A fully
atomic cursor-position fast path may instead require additional kernel/UAPI
work; current page-flip flags do not provide it.

## Validation before enabling by default

Use an isolated hardware test session and instrument:

1. Pointer receipt and logical update, already available in our Perfetto trace.
2. Actual cursor ioctl submission/return, errors and fallback decisions.
3. AMD's `amdgpu_dm_atomic_update_cursor` tracepoint, correlated with vblank and
   normal output commits. This proves entry into the driver path, not photons.
4. Physical cursor response where possible, using high-speed capture or another
   suitable hardware measurement.

Exercise cursor-only motion, continuous composition, first movement after idle,
image changes/hiding, fullscreen direct scanout, software fallback, scale/rotation,
multiple outputs, modesets/hotplug and VRR. Confirm normal primary presentation
remains synchronized and queued commits do not overwrite newer cursor state.

**Conclusion:** primarily a wlroots backend implementation and validation task.
Wayfire should need little functional change beyond coordinating cursor-only
work and extending tracing. Existing AMD kernel machinery makes a kernel change
plausibly unnecessary, but that is not yet a confirmed runtime result.

## Source references

All kernel links below are pinned to upstream Linux **v7.3.4**:

- [AMD plane async checks/update hooks](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_plane.c): `amdgpu_dm_plane_atomic_async_check`, `amdgpu_dm_plane_atomic_async_update`, `dm_plane_funcs`.
- [AMD atomic validation](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm.c): the `legacy_cursor_update` branch.
- [Generic async helper and legacy plane updates](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/drm_atomic_helper.c): `drm_atomic_helper_async_check`, `drm_atomic_helper_async_commit`, `drm_atomic_helper_update_plane`.
- [Atomic ioctl property restrictions](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/drm_atomic_uapi.c): `drm_atomic_set_property`, `drm_mode_atomic_ioctl`.
- [Cursor-plane ownership warning](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/drm_plane.c): cursor plane documentation; `drm_mode_cursor_universal`.
- [AMD native/overlay cursor modes](https://github.com/gregkh/linux/blob/v7.3.4/drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_cursor.c).
- Local instrumentation and interpretation: [event tracing](event-tracing.md), [render budgets](render-budgets.md).
