# Client and compositor render budgets

WFDE's patched Wayfire uses one output scheduler, controlled by:

```ini
[core]
compositor_render_budget = 2
client_render_budget = 5

[workarounds]
dynamic_repaint_delay = false
```

Budgets are decimal milliseconds, from 0 to 1000 (for example `1.25` or `3.75`).
Each is rounded to the nearest nanosecond internally; this numerical resolution
is not a guarantee of timer/OS scheduling precision. Non-finite budgets cannot
arm delayed rendering. Existing integer values remain valid.

Both budgets default to **-1**, independently:

- `compositor_render_budget = -1`: no delayed composition; dynamic adjustment is
  inactive. Callbacks and composition run immediately, regardless of client budget.
- `client_render_budget = -1`: send callbacks immediately, even when composition
  is delayed. A nonnegative client budget delays callbacks relative to composition.

## Fixed and adaptive compositor headroom

With `dynamic_repaint_delay = false`, `compositor_render_budget` is the fixed
headroom reserved before the next predicted presentation. With it **true**, that
setting is the **minimum** headroom; Wayfire may render earlier to allow more time:

```ini
[core]
compositor_render_budget = 1.25
client_render_budget = 3.75

[workarounds]
dynamic_repaint_delay = true
```

Dynamic adjustment is per output, not per client. It uses the same basic cadence
heuristic as the former dynamic scheduler, not CPU/GPU duration measurements:

- Start conservatively with at least one refresh interval of compositor headroom.
- Stable frame-event cadence gradually moves composition later, reducing headroom
  toward the configured minimum in 1 ms steps, initially about every 200 ms.
- An event interval over 1.5 refresh periods counts as an apparent miss. Move
  composition earlier by reducing the wait by 1, 2, 4, ... up to 32 ms on consecutive
  misses, bounded by zero wait. Back off subsequent attempts to increase the wait;
  the retry window ranges from 200 ms to 30 seconds.
- The final step can be fractional: the configured minimum is not rounded to whole
  milliseconds. Refresh/compositor-budget changes, disabling dynamic adjustment, and invalid
  presentation timing reset adaptation. Skipped repaints invalidate cadence history
  so idle gaps are not treated as measured missed frames.

For presentation target **T** and the effective compositor headroom **C**, schedule:

- Composition at **T − C**.
- Client frame callbacks at **T − C − client budget**, or immediately when disabled.

Thus dynamic changes move both deadlines together; client callbacks remain aimed
at the requested interval before the actual composition deadline. If that callback
would already be late, it is sent immediately instead. The client interval is not
always available when the combined budgets consume a full refresh interval.

For example, at 120 Hz with dynamic adjustment off and budgets 2 + 5 ms, callbacks
are about 1.333 ms after the previous presentation and composition starts about
6.333 ms after it. Both deadlines share one target and absolute monotonic timers.

Input delivery and client commits continue while timers are pending. Callbacks are
pacing hints, not permission to render: clients can commit independently. Normal
Wayfire surface visibility rules determine which callbacks are sent.

## Removed setting

`core.max_render_time` has been removed from the renderer and metadata. It is not
an alias or a fallback. Remove it from old configurations and use
`compositor_render_budget` instead; `dynamic_repaint_delay` now adjusts that budget.
Old INI lines are not automatically deleted or migrated. Default preferences are
not changed, and no second legacy scheduling path remains.

## Fallbacks and limits

- A recent successful vsync presentation supplies the target and refresh period.
  Startup, idle beyond a refresh interval, missing/invalid feedback, and enabled
  adaptive sync use immediate callbacks and composition and reset adaptation.
  Nested/headless backends without suitable feedback also use this fallback.
- DRM estimates up to half a refresh interval ahead of event receipt are accepted
  as the current presentation; the next target is that timestamp plus one refresh.
  Larger future offsets are invalid, not shifted by whole refresh periods.
- Already-past deadlines run immediately. If the compositor headroom consumes all
  remaining time, both operations run immediately. Budgets never add a whole
  refresh interval to find a later target.
- Zero client budget leaves no intentional response time before composition.
  Zero compositor budget with dynamic adjustment off starts composition at the
  target itself and will generally be too late to meet that refresh.
- Timers are cancelled/replaced on new output frames, mode/enable/VRR changes and
  output destruction. Inactive sessions/disabled outputs do not paint or notify.
  Timer creation failure falls back to early callbacks or immediate composition.
- Settings changes apply when scheduling the next output frame. Install the
  patched compositor and restart the session to load scheduler changes.

These are **budgets, not guarantees or timeouts**. A client commit can precede GPU
completion. Event-loop delays, GPU load and synchronization can miss deadlines.
Wayfire does not wait for every client, force presentation at T, or measure
physical input-to-photon latency. Too-small budgets can add a refresh of latency.

## Tracing and validation

Traces expose `scheduler: ...` decisions, presentation/callback/composition targets,
and dispatch times. With adaptation active, `adaptive_budget` carries the effective
headroom in `args.compositor_budget_ms`; other native events retain the configured
minimum. No trace bridge change is needed beyond the double-valued version used
for fractional budgets: old integer-bridge compositor/plugin binaries must still
be upgraded together.

```sh
# Requires upstream tarball downloaded by makepkg, C++17 and wayland-server.
python -m unittest discover -s tests -p test_render_budgets.py
python tests/event_trace_headless.py
```

Tests apply all shared patches to clean upstream source, exercise fixed/adaptive
fractional deadlines, client-window alignment, miss backoff/recovery, reset/skip
behavior and timer lifecycle, and check metadata removal and Arch patch parity.
The headless test covers budget toggles and callback progress with dynamic
adjustment enabled, but cannot supply real fixed-refresh DRM feedback. Physical
pacing/VRR and latency improvements still require hardware testing.
