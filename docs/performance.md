# Characterizing labwc-intide performance

Performance problems in the labwc fork can depend on the GPU, the driver
(amdgpu, i915/xe, nouveau, nvidia, ...), Mesa version, outputs and settings.
A machine that runs smoothly says little about the next one. This kit makes
problems measurable and comparable across systems.

## Pieces

**Trace in labwc** (`labwc/src/perf.c`). Off by default; when off it costs one
branch per event. Turn it on with `LABWC_PERF=<file>` at startup, or toggle it
on a running session with `kill -USR2 $LABWC_PID` (written to
`$XDG_RUNTIME_DIR/labwc-perf-<pid>.jsonl`). It writes JSON lines:

- `header`: renderer, kernel driver, renderer features, outputs (backend, mode,
  refresh, scale, adaptive sync) and the settings that matter (render budgets,
  corner radius, animations, async cursor).
- `summary`, once per second:
  - main loop: passes, CPU time, longest pass, passes over 4/8/16 ms. Passes
    are measured in thread CPU time, so waiting for events does not count. A
    long pass means labwc could not react to input or present a frame.
  - per output: frames, missed refreshes (from presentation timestamps during
    continuous output), composite CPU time and GPU time (timer queries, when
    the driver has them), presentation intervals; each as p50/p95/max.
- `stall`: every main-loop pass over 8 ms, with how much of it was compositing.

**`intide-perf`** (`bin/intide-perf`, standard library Python):

- `intide-perf info`: OS, kernel, CPU, every GPU (driver, PCI name, render node,
  connected outputs) and package versions (labwc-intide, Mesa, Vulkan driver).
- `intide-perf bench [--quick]`: runs scripted scenarios in a nested, headless
  labwc on each GPU render node and renderer (`gles2,vulkan` by default) at
  2560x1440. It doesn't touch the running desktop. Scenarios:
  `idle`, `churn` (open/close with animations), `drag` and `resize` (Alt+drag),
  `switcher` (Alt+Tab), `overview`, `maximize` (crossfade), `capture`
  (screencast-like shm readback into one reused buffer), `stress` (16 windows, 4 redrawing
  constantly, while dragging). Input comes from `labwc-intide-input`, installed
  with labwc-intide; windows are terminal windows (foot, alacritty, kitty or
  weston-terminal).
- `intide-perf live [--seconds 30]`: traces the running session while you use it
  or reproduce a problem. Only this sees real vblank timing, hardware cursor
  planes, multiple monitors and direct scanout, which headless runs cannot.
- `intide-perf compare A.json B.json ...`: prints the results side by side.

`bench` and `live` save a report (`intide-perf-<kind>-<label>.json`) holding the
fingerprint and results. Reports contain hardware and monitor names but no
host or user names.

## Workflow on a new or problematic machine

```sh
intide-perf info
intide-perf bench --label laptop-xe          # about 5 minutes; --quick for 1
intide-perf live --seconds 60 --label laptop-xe   # use the desktop, reproduce
```

Then compare against a known-good machine:

```sh
intide-perf compare intide-perf-bench-minigu.json intide-perf-bench-laptop-xe.json
```

Both commands print plain-language findings, e.g. "main loop blocked >16 ms
3x: input and cursor stutter, dropped frames" or "composite GPU p95 7.1 ms".

## Reading results

| Metric | Healthy | Suspicious |
|---|---|---|
| loop passes > 8 ms | 0 outside start-up | any during drag, Alt+Tab, overview |
| composite CPU p95 | < 2 ms | > 4 ms |
| composite GPU p95 | < 3 ms | > 6 ms (half a 120 Hz frame and up) |
| missed refreshes (live) | < 1 % | > 2 % |
| wait max (under `--load`) | < 4 ms | > 6 ms (a 144 Hz frame) |
| input lag p95 (live) | < 4 ms | > 8 ms |

Headless runs have no refresh rate, so frame intervals and misses are only
meaningful in `live`. GPU time needs timer queries (most GLES2 drivers); on
others it is `null`. Run `bench` with `--keep` to keep raw traces, and
`--devices /dev/dri/renderD129` or `--renderers pixman` to narrow the matrix.

## Responsiveness under load

The summary's `wait` is the main thread's run-queue wait (`schedstat`
run_delay): time labwc was ready to handle input or draw a frame but had no
CPU. Its own work doesn't count, so it isolates what other processes cost it.
`input_lag` is the age of input events when labwc handles them (libinput
timestamps; live sessions only, the virtual input of `bench` has no comparable
clock).

`intide-perf bench --load N` runs N busy processes in their own systemd scope,
like an app compiling, during the scenarios; `--priority` gives the nested
labwc the same boost as the session. The Intide session asks rtkit to raise
labwc's main thread to nice -15 (`intide-helper compositor-priority`, from
`intide-session-start`); without rtkit installed it stays at normal priority.
rtkit sets `SCHED_RESET_ON_FORK`, so apps started from labwc are not boosted.

On a 16-thread Ryzen (gles2, `--load 32`, drag/switcher/overview), the longest
wait for a CPU was 4–21 ms with 1–16 passes over 4 ms per scenario at normal
priority, and 1.1–3.7 ms with none over 4 ms with the boost. A short EEVDF
slice (`sched_attr.sched_runtime`) for labwc did not help on its own and
caused occasional long waits with the boost: passes often outlast a short
slice, so labwc is preempted mid-frame.

