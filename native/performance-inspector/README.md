# Native performance inspector

Standalone SDL3 + Dear ImGui + ImPlot helper. No root build integration, scheduler
changes, BUI, GLFW, or vendored upstream trees. Launch through labwc's inspector
action; an absent `WFDE_INSPECTOR_FD` is an error, not a fabricated live feed.
The inherited private SOCK_SEQPACKET ABI is in `performance-inspector.h`.

## Offline build / package

Requires CMake 3.20+, Ninja, C++17, pthreads, and **system SDL3 >=3.4.20**.
Packaging supplies extracted source directories for these exact commits:

* Dear ImGui `c1aaac65e896a45f81f47a4d68f9959e0f86c859` (v1.93.0)
* ImPlot `819f200639455a58b6b3d4156b70e4271aeb2d00` (v1.1)

Archive SHA-256 (codeload tar.gz at these pins):

* ImGui: `b3d8f99838bb3ff05e14185562345f85e00c032da4d8fc277608d7898d847114`
* ImPlot: `75491b25e1027ed0d1c9b1cd1fdcfb94efabfc45328d4356461e96419833960d`

Obtain archives separately from
`https://codeload.github.com/ocornut/imgui/tar.gz/<commit>` and
`https://codeload.github.com/epezent/implot/tar.gz/<commit>`; configure never fetches.

```
IMGUI_SOURCE_DIR=/cache/imgui-<commit> \
IMPLOT_SOURCE_DIR=/cache/implot-<commit> \
BUILD_DIR=/tmp/wfde-inspector/gui-build sh native/performance-inspector/build.sh
```

For core-only tests use `cmake -S native/performance-inspector -B /tmp/gui-tests
-DINSPECTOR_GUI=OFF`, then build and CTest. Assertions remain enabled in tests in
Release builds. The separate packaging staging command is
`DESTDIR="$pkgdir" cmake --install "$BUILD_DIR"`; recipe does not run it.
Helper installs at `/usr/lib/labwc/performance-inspector`. ImGui/ImPlot MIT notices
and both embedded-font notices install under `share/licenses/labwc-performance-inspector`.
SDL3 is dynamically system-provided; retain the system SDL3 package's zlib notice.

## Meaning and bounds

* Client response = callback dispatch to next accepted buffer-bearing commit.
* Callback-to-ready = same origin to **observed** producer readiness.
* Commit-to-ready = observation delay after commit. Readiness distinguishes
  SHM/CPU, explicit acquire timeline **signaled**, implicit producer fence, and
  unknown/unsupported/fence failure/resource limit.
* None measures pure GPU execution. Dispatch is not client receipt or work start.
  Batches, superseded origins, unsolicited commits and caching are classified.
* IDs are compositor session + stable client connection / surface IDs, never PID
  or title. The scrollable table includes nonview surfaces (view ID 0). Destroyed
  entries remain as bounded tombstones, evicted before rejecting new live entries. Backend currently caps 4096 surfaces/connections and 256 pending readiness
  observations (up to four implicit fences each); after 10s unresolved readiness
  becomes UNKNOWN/LIMIT, not a zero. GUI metadata becomes unknown after loss until
  refreshed; names and PID are descriptive only (Xwayland PID is its peer PID).
* Latest N observations form a **filled** chronological timeline. Latest M
  observations form the histogram population, excluding unknown metric values;
  M is not number of bins. Unknown/unpaired values and loss discontinuities are
  plot gaps, never made-up zero measurements. Shading and lines are emitted only
  for contiguous finite runs; missing values never become draw vertices. Timestamp axis is monotonic seconds;
  intervals are milliseconds. Counts default 240/2048 and accept 1..16384.
* History retains the chronologically newest max(N,M) observations per surface, at most 131072 samples globally and 4096
  surface entries including tombstones. Entry rejection/history eviction/loss
  counters are visible. Increasing N/M cannot recover evicted history. Capture
  streams all incoming clients regardless of selected row or history eviction.
* One bordered native Wayland SDL_Window, app ID `labwc-performance-inspector`,
  libdecor disabled, official SDL3/SDLRenderer3 ImGui backends, default SDL renderer.
  Actual video driver is validated. No forced vsync; fixed 10Hz GUI refresh even
  inactive, bounded IPC drains every ~10ms independent of event measurements.
  Inspector itself is a client and can affect the workload.

## Recording / privacy

CSV includes **all client titles, app IDs and peer PIDs**. New regular files only,
exclusive creation, mode 0600, no symlink following, no silent overwrite. GUI path,
finite nonnegative delay L and finite positive duration K are validated at Arm;
nanosecond overflow and sub-nanosecond durations are rejected. Start = monotonic
button time + L; end = start + K. Interval is **[start,end)**.

COMMIT membership uses its event `commit_ns`, never GUI arrival time. Both metrics
and raw timestamps for every surface are recorded regardless of selection. READY
updates for included commits can arrive until **end+500ms monotonic wall time**,
including ready observations after end. During this bounded drain, delayed COMMIT
messages with in-window commit timestamps are also included. After grace, late
messages are deliberately excluded; up to 256 still-pending sample IDs get `gap`
rows. Reserved capture-end metadata reports total incompletes and any detail rows
omitted, even if the ordinary writer queue is full. No retrospective backend history exists. Delayed
messages received after Arm but timestamped inside the interval are classified
by timestamp, including those received during GUI scheduling delays. Each packet
also supplies its monotonic receive time: arrival at or after end+500ms closes
capture before ingestion, even within a single receive batch.

Metadata at Arm is a labeled association snapshot (not a timed sample). SURFACE
updates received outside the timed interval, including creation and renames during
the armed delay, are retained as `metadata_association` context rows. Thus later
in-window commits retain their current association metadata. Timed metadata,
health and raw events use event timestamps. CSV `event_type` is the wire enum;
`kind` distinguishes snapshots, events, health, gaps, capture boundaries and writer
summary. Empty derived fields mean unknown; raw timestamp 0 means unavailable.
A sample may have COMMIT and READY rows: join by session/surface/sample IDs and
use final READY row to complete it, not as an additional sample. Metadata strings
are CSV-quoted, including quotes, commas and newlines.

Stop shortens end to button time and drains up to 500ms. Cancel ends immediately
and preserves partial CSV. File creation, validation, writes and close run on the
writer thread; creation errors are reported asynchronously. Writer has at most 8192 queued rows and 131072 pending
sample joins. Queue overflow increments visible loss and final writer-summary
counts; telemetry sequence/drop gaps produce gap rows. Final incomplete-detail
totals count only accepted rows as emitted; omissions equal pending samples minus
accepted detail rows, not attempted detail rows. A new Arm never waits for
an unfinished previous writer. File errors remain visible and preserve partial
files; a failing filesystem may prevent persisting its own error record. Final
shutdown waits for the writer to close its bounded queue; an indefinitely stalled
filesystem can delay process exit, but disk writes never occur on GUI/compositor
threads. No fsync/durability claim is made.

## Isolated mock smoke (not actual performance)

`smoke.py HELPER CLEAN15_LABWC THEME_DIRECTORY NEW_OUTPUT_DIRECTORY` launches an
isolated headless compositor, sends a fixed-size mock socket feed with two stable
clients/three surfaces (including a nonview surface), and captures compositor
output with grim. Requires wlr-randr and grim. It asserts native Wayland, one
native toplevel and negotiated server-side decorations. It cleans up only its
own child processes. `--smoke-seconds` is a finite helper lifetime for this test,
not a standalone telemetry mode.

For real keyboard/pointer control checks, generate client header/private-code for
`wlr-virtual-pointer-unstable-v1.xml` and `virtual-keyboard-unstable-v1.xml` into a
temporary directory using wayland-scanner. Compile `smoke-input.c` with those two
protocol sources and pkg-config `wayland-client xkbcommon`; filenames must match
its includes. Set `INSPECTOR_SMOKE_POINTER=/tmp/.../input` for the smoke run. Input
connects only to the script's isolated socket, never host input. This edits N/M
and L/K via keyboard, changes metric, Arms a delayed one-second all-client capture,
and checks resulting CSV contains both clients/all surfaces/both metrics.

Actual validation artifacts from this implementation are under
`/tmp/wfde-inspector/gui-build/review-smoke/`: `inspector.png`, `controls.png`,
`armed.png`, `recorded.png`, `mock-capture.csv`, `gui.log`, `compositor.log`,
`RESULT.txt`. Screenshots show filled timeline/histogram, N=241/M=64,
callback-to-ready metric selected, delay=0.5s/duration=1s, armed countdown and
complete capture, plus normal SSD titlebar. These are **mock** values, not actual
compositor/client timing measurements.

CTest additionally runs `inspector_render_vertices` when GUI dependencies are
available. It checks actual ImGui/ImPlot generated draw vertices for unknown-to-known
and loss-separated runs: positions must be finite and geometry must not bridge
the gap. Core regressions cover delayed association changes, chronological
capacity eviction independent of M, saturated incomplete-detail accounting, and
per-packet arrival immediately before versus at the 500ms deadline.
