# Client and compositor render budgets

WFDE's patched Wayfire supports two opt-in `[core]` settings:

```ini
[core]
compositor_render_budget = 2
client_render_budget = 5
```

Values are decimal milliseconds, from 0 to 1000 (for example `1.25` or `3.75`).
Each budget is rounded to the nearest nanosecond internally; timer/OS scheduling
precision is not guaranteed by that numerical resolution. Non-finite budgets
cannot arm delayed rendering. Both default to **-1**.
Both must be nonnegative to enable the new scheduler. Otherwise Wayfire keeps
its existing `core.max_render_time` / `workarounds.dynamic_repaint_delay` behavior.
When enabled, the new budgets replace both legacy settings; no adaptive or
per-client measurement is performed. The client budget is common to all clients.
Existing integer settings remain valid. No default session preferences are changed.
Update both the compositor and wfde plugin, then restart the session: fractional
budget traces use versioned signals so mixed old/new tracing binaries are refused
instead of interpreting incompatible integer/double data.

For a predicted presentation time **T**, Wayfire schedules:

- Client frame callbacks at **T − compositor budget − client budget**.
- Composition at **T − compositor budget**.

For example, at 120 Hz, the next refresh is about 8.333 ms after the previous
presentation. With the settings above, callbacks go out about **1.333 ms** after
the previous presentation and composition starts about **6.333 ms** after it.
Both deadlines use the same presentation target and absolute monotonic timers,
without rounding the refresh interval to whole milliseconds.

Each output has its own schedule. Callback-paced clients can use the interval
between callback and composition to prepare fresh buffers. Input delivery and
client commits continue while either timer is pending. Callbacks are pacing
hints, not permission to render: clients can also commit independently. Normal
Wayfire surface visibility rules still determine which callbacks are sent.

## Fallbacks and limits

- A recent successful, vsync presentation supplies the target and refresh period.
  Startup, idle beyond a refresh interval, missing/invalid feedback, and enabled
  adaptive sync use immediate callbacks and composition instead. There is no
  reliable fixed-refresh target in those cases. Nested/headless backends without
  suitable feedback also use this immediate fallback. DRM presentation estimates
  up to half a refresh interval ahead of event receipt are accepted as the
  current presentation; the next target is that timestamp plus one refresh.
  Larger future offsets are treated as invalid feedback, not shifted by whole
  refresh periods. Traces expose `scheduler: scheduled` or the fallback reason,
  along with a `presentation_deadline` target and the feedback timestamp.
- A callback deadline already in the past is delivered immediately. If the
  compositor budget consumes all remaining time, both operations happen
  immediately. Budgets never introduce an extra refresh interval of waiting.
- Zero client budget schedules callbacks just before composition, leaving no
  intentional client response time. Zero compositor budget starts composition
  at the target itself and will generally be too late to meet that refresh.
- Timers are cancelled/replaced on a new output frame, output mode/enable/VRR
  changes and output destruction. Timer callbacks do not paint or notify clients
  while the output is disabled or the session is inactive. Timer creation failure
  falls back to early callbacks or immediate composition, not a stalled output.
- Settings changes apply when scheduling the next output frame. Rebuild/install
  the patched compositor and restart the session to load this feature; changing
  settings alone cannot add it to an already-running unpatched Wayfire.

These are **budgets, not guarantees or timeouts**. A client commit can precede GPU
completion. Event-loop delays, GPU load and synchronization can make either
stage miss its deadline. Wayfire does not wait for every client to respond, and
does not force the display to present at T. Too-small budgets can add a refresh
of latency rather than reduce it.

## Validation

```sh
# Requires the upstream tarball downloaded by makepkg, C++17 and wayland-server.
python -m unittest discover -s tests -p test_render_budgets.py
```

Tests apply the shared compositor patches to a clean upstream archive, compile
and exercise the actual deadline helper and timer, check cancellation/rearming/
destruction, and verify metadata defaults and Arch patch/checksum parity.
Physical input-to-photon latency and real DRM/VRR behavior need hardware testing.
