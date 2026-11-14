# Labwc client performance inspector

The inspector is part of the patched `labwc-wfde` package. Its separate native
Wayland window uses SDL3, Dear ImGui and ImPlot; labwc supplies server-side
window decorations. It does not change repaint scheduling or the default
`maxRenderTime=0`.

## Opening and plots

The WFDE preset binds **Ctrl+Shift+I** to `PerformanceInspector`. Repeating the
action activates the existing inspector, rather than starting another instance.
The shortcut takes precedence over applications' own Ctrl+Shift+I bindings.
Existing user configuration is not rewritten; add this binding manually if needed:

```xml
<keybind key="C-S-i"><action name="PerformanceInspector" /></keybind>
```

The helper is `/usr/lib/labwc/performance-inspector`. Launch it through the labwc
action, not directly: telemetry uses a private inherited connection, not a public
socket or Wayland protocol. Collection starts when the inspector connects;
there is no retrospective history from before it was opened.

The client/surface list includes non-window surfaces. Connection, surface and
view identities are separate: names and PIDs are metadata, not unique identifiers.
Xwayland can own several windows through one Wayland connection.

Inspect both measured intervals, using the filled timeline for the latest **N**
observations and the histogram for the latest **M** observations. M is the sample
population, not the number of histogram bins. Unknown or unpaired observations
are not zero-duration samples.

## What the measurements mean

| Measurement | Boundaries |
| --- | --- |
| Client response interval | Actual compositor frame-callback dispatch to the next accepted buffer-bearing commit paired with that dispatch |
| Buffer-ready interval | The same callback origin to observed producer readiness |
| Commit-to-ready delay | Accepted buffer commit to observed producer readiness, where available |

All raw timestamps use `CLOCK_MONOTONIC`, in nanoseconds. These intervals are
**not client CPU or GPU execution durations**. Dispatch is not client receipt;
clients can wait, pipeline work, render before callbacks or submit without one.
Callback batching and supersession are explicitly distinguished rather than
claiming one-to-one causality.

Readiness distinguishes CPU/shared-memory buffers, explicit acquire-fence
signaling, and implicit DMA-BUF producer fences. Fence availability alone is not
completion. Readiness is observed, not a reconstruction of the historical GPU
signal timestamp. Unsupported paths, errors and resource limits remain unknown.
Shared-memory buffers are classified ready at the accepted commit.

Telemetry uses nonblocking sends with no userspace send queue. Limits are 4096
tracked connections and surfaces, and 256 outstanding readiness observations with
at most four implicit-fence descriptors each. Unresolved observations expire after
10 seconds as unknown/limited. A slow reader or resource limit can lose events;
sequence gaps and loss counts must be considered when analyzing captures.
The inspector itself is a client and observation adds work: compare equivalent
workloads, and do not treat an inspector trace as a latency guarantee.

## Delayed recording

Choose a new output file, delay **L seconds**, and duration **K seconds**, then arm
the recording. The capture window is `[button time + L, button time + L + K)`.
Recording covers all observed clients, not just the selected plot.

Samples are selected by their compositor commit timestamps. A 500 ms finishing
grace allows readiness updates for selected commits to arrive; incomplete or late
measurements and event loss remain explicit. CSV preserves raw timestamps,
identities, measurement classification and available interval values. Missing
measurements must not be interpreted as zero.

Capture files contain application/window metadata, potentially including private
window titles. New files use owner-only permissions, and existing files are not
silently overwritten. Failed or cancelled recordings can leave a partial file;
check capture status before using it for scheduling research.

## Scope

No adaptive scheduling policy is enabled by the inspector. It provides observations
for developing one. The compositor and private static wlroots remain pinned, and
the separate unfinished rounded-shadow repair is not included. Building a package
does not install it, alter live settings, or restart the current compositor.
