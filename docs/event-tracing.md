# Wayfire and client event timelines

The opt-in recorder captures selected Wayland protocol events for every client
connection plus exact compositor scheduler/rendering hooks. Open the exported
Chrome Trace Event JSON in **https://ui.perfetto.dev** with **Open trace file**.
No custom viewer or application instrumentation is required.

## Build and record

Both the patched compositor and rebuilt wfde plugin are needed. The recorder
refuses to start if compositor tracing hooks are missing. On Arch:

```sh
cd packaging/arch-wayfire && makepkg -Csi
cd ../arch && makepkg -Csi
```

Log out and back in. From the repository root, in that session:

```sh
python dev/trace-events.py start
# Reproduce scrolling/animation/jank for a few seconds.
python dev/trace-events.py status
python dev/trace-events.py stop --output /tmp/wfde-trace.json
```

`WAYFIRE_SOCKET` selects the current compositor; the script never guesses a
socket or attaches to another session. The output must not already exist.
Without `--output`, stop returns a fresh filename in `XDG_RUNTIME_DIR` (or `/tmp`).

Recording is bounded to **100,000 events** by default. For a larger capture:

```sh
python dev/trace-events.py start --max-events 500000
```

The accepted range is 1,000–1,000,000. Once full, the recorder retains the first
part and counts omitted observations; it does not grow or overwrite old events.
Status reports `running`, `events`, `dropped_events`, and the most recent exported
`path`. A capture remains enabled until stopped, even when full. A fresh `start`
discards the previous in-memory capture. Failed export retains it: retry `stop`
with a different writable filename. Plugin unload discards unsaved capture data.

## Reading the timeline

Perfetto shows virtual processes/tracks, not actual OS thread scheduling:

- **Wayfire → Output NAME**: each output lifetime has its own track.
- **APPLICATION [app ID] — Client #N (PID P) → wl_surface@ID (#N)**: each
  observed surface lifetime has its own track. Application names come from
  Wayfire view app IDs and installed desktop entries, falling back to the app ID
  or `/proc/PID/comm`. Names are discovered once per client and refreshed at stop
  when a late app ID becomes available. Clients that exit early keep their cached
  name. Names are best-effort: several apps sharing one Wayland connection share
  a process label. Connection serials distinguish clients even with the same PID;
  new tracks prevent object-ID reuse from joining unrelated surfaces.

Events include:

| Event | Meaning |
|---|---|
| `frame_requested` | Server received a surface frame-callback request |
| `frame_callback_sent` | Server sent that callback's `done` event |
| `buffer_attached` | Received attach request; `object_id` is a wire buffer ID |
| `commit_received` | Received commit request; `sequence` is this surface's capture-local commit count |
| `callback_to_next_commit` | Observed interval from a callback sent to the next commit received |
| `response_interrupted` | Response window ended at surface destruction or capture stop, not a commit |
| `callback_deadline`, `composition_deadline`, `presentation_deadline` | Scheduling decisions and intended presentation, with absolute `target_ns` |
| `scheduler: scheduled`, `scheduler: ...` | Budget scheduling enabled, or explicit fallback reason such as disabled/stale/unknown/future feedback, insufficient headroom or adaptive sync |
| `adaptive_budget` | Dynamic compositor headroom for this frame, in `args.compositor_budget_ms`; never below the configured minimum |
| `... (target)` | Marker at the planned deadline, not evidence it was met |
| `callbacks_sent`, `callback_timer_fired`, `repaint_timer_fired` | Actual callback-broadcast/timer dispatch; `lateness_ns` compares with its target |
| `repaint_immediate` | No repaint timer was used |
| `composition` | CPU span covering the repaint attempt, including hooks and submission |
| `render_pass_submit` | CPU span for the main render-pass submission call |
| `repaint_skipped`, `direct_scanout` | Repaint outcome/path |
| `output_commit` | Successful wlroots output commit; output commit sequence attached |
| `presented`, `discarded` | Receipt of wlroots presentation feedback, with commit/vblank sequences |
| `presentation (reported)` | Output marker at the reported presentation timestamp, including near-future DRM estimates |
| `presentation_requested` | Client requested `wp_presentation` feedback for its next surface commit |
| `client_presented`, `client_discarded` | Receipt/send time of per-surface presentation feedback, associated with that surface's capture-local commit sequence |
| `client presentation (reported)` | Per-surface marker at the timestamp carried by the client's presentation feedback |
| `output_created`, `output_destroyed`, `schedule_cancelled` | Output/scheduler lifecycle |

The two new render budgets, VRR state, refresh feedback, targets and output commit
sequences are attached to relevant native events. Budget arguments preserve
fractional milliseconds, such as `1.25`; they are not truncated to integers.
The double-valued tracing bridge requires matching updated compositor/plugin
binaries; rebuild both and restart after upgrading from the integer-only bridge.
There is one scheduler: `max_render_time` is removed, and `dynamic_repaint_delay`
adjusts headroom above `compositor_render_budget`. Native events show configured
budgets; `adaptive_budget` specifically shows the effective headroom selected by
the cadence heuristic. Disabled budgeting is also traced. The dynamic flag itself
is not included in capture metadata.
Cancelled or pending plans can still have future target markers; inspect the
actual dispatch/commit/presentation events instead of treating targets as facts.

**`callback_to_next_commit` is not CPU/GPU render duration.** It includes protocol
transport, client scheduling and other work; the next commit is not guaranteed
to be caused by that callback, contain a new buffer, or have finished GPU work.
There is one response window per surface, starting at the first unmatched
callback. Truncation may leave unfinished slices. Existing callback requests
from before capture started are not retrospectively associated with surfaces.

Commit receipt is not proof that synchronized subsurface state was applied or
that Wayfire used that buffer. Per-client presentation events are recorded only
when the application requests `wp_presentation` feedback; no extra requests are
injected. Feedback requests predating capture cannot be associated retroactively.
Their arguments retain `presentation_ns`, `refresh_ns`, `vblank_sequence`,
`presentation_flags`, and the client's `output_resource_id` when supplied by
`sync_output`. Output resource IDs are client-local, not global output IDs.

Buffer IDs can be reused; no cross-client buffer flow or client-to-output
consumption arrows are inferred. Xwayland appears as a Wayland client connection,
not separate fully instrumented X11 applications.

## Timing, overhead and privacy

All capture timestamps use `CLOCK_MONOTONIC`, exported as relative microseconds;
`metadata.origin_ns` preserves the absolute origin. Presentation feedback also
keeps its reported timestamp as an argument. A reported presentation timestamp
can slightly precede or follow delivery of its notification. Near-future values
within half a refresh interval are shown, rather than discarded as clock errors.
They remain estimates, not proof of physical scanout timing. This milestone does **not** record
kernel vblank interrupts, CPU scheduling, GPU completion or physical scanout.
Headless presentation feedback is synthetic, not a physical refresh measurement.

Recording is off by default. Enabled capture adds a filtered protocol logger,
small event records and bounded lifetime maps. Application-name discovery may
read desktop metadata or `/proc` once per client, not once per frame. No JSON
serialization or trace-file writes happen on capture paths. Export is synchronous **after capture stops**
and can briefly stall the compositor for large files; use short captures first.
Traces include a visible truncated-capture marker and dropped-observation count.
Neither count measures lost display frames. Tracing itself can perturb timing.

Files are created exclusively with mode **0600**; existing files and final-path
symlinks are refused. No window titles, input contents, pixels, command lines or
arbitrary protocol arguments are recorded. Application names/IDs, PIDs,
surface/resource IDs, connector names and activity timings remain potentially sensitive. Inspect files before
sharing; opening a local trace in Perfetto does not require publishing it.

## IPC and validation

IPC method: `wfde/trace-events`:

```json
{"action":"start", "max_events":100000}
{"action":"status"}
{"action":"stop", "path":"/absolute/new-trace.json"}
```

```sh
python -m unittest discover -s tests -p test_event_trace.py
python tests/event_trace_headless.py
# Optional arguments: wfde build directory, patched Wayfire executable.
```

The fixture uses actual libwayland clients/server and the actual recorder;
checks callback filtering, commits, per-client presentation/discard feedback,
near-future presentation markers, application-name refresh/UTF-8 bounds,
multiple connections, resource reuse, restart/teardown, bounds, JSON escaping and
private/exclusive export. It applies
all shared compositor patches to upstream and checks bridge/patch parity.
The headless test checks native hooks, a GTK client's activity, IPC export and
output hotplug without touching the desktop session. Real DRM timing and visual
Perfetto UI inspection still require a physical-session check.
