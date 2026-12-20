# labwc idle power: assessment plan

Status: plan, not implemented yet. Goal: measure and then lower the CPU and
GPU cost of an idle Intide session on labwc, to improve laptop battery life.

## Principle

An idle desktop should produce **zero display commits per second**. Every
unnecessary repaint:

- wakes the CPU out of deep package C-states,
- takes the GPU out of RC6 (its sleep state),
- prevents panel self-refresh (PSR), which only engages while nothing is
  committed to the eDP panel.

So the work is about finding who triggers commits and wakeups while nothing
visible changes, and removing those triggers.

## Step 1: counters in the labwc fork

One commit, enabled by an environment variable (off by default, no cost when
off), read through `bin/intide-perf`.

Per output:

- frames scheduled, frames committed, composites with no damage,
- damaged area per commit (pixels and share of the output).

Wakeups per source:

- each timer: late repaint (compositor render budget), window animations,
  menu and popup fades, overview, idle notifier,
- Wayland client requests (per client), input events, DRM page-flip events.

This shows *why* labwc wakes up, which outside tools cannot attribute.

## Step 2: outside measurements

| What | Tool | Root needed |
|---|---|---|
| labwc CPU time | `/proc/<pid>/stat` utime+stime deltas; `perf stat -e task-clock,context-switches -p <pid>` | no (with relaxed `perf_event_paranoid`) |
| Wakeups (labwc, Xwayland, helpers) | bpftrace on `sched:sched_wakeup`, timerfd expiry; optional `powertop` (not installed) | yes |
| Display commits | bpftrace kprobe on `drm_mode_atomic_ioctl`, filtered by labwc pid | yes |
| GPU sleep | `/sys/class/drm/card1/gt/gt0/rc6_residency_ms` deltas, `act_freq_mhz`; optional `intel_gpu_top` (`intel-gpu-tools`, not installed) | no |
| PSR state | `/sys/kernel/debug/dri/*/i915_edp_psr_status` | yes |
| Package power and C-states | `turbostat` (Pkg%pc2…pc10, PkgWatt, GFXWatt, CorWatt, GFX%rc6); RAPL `/sys/class/powercap/intel-rapl*/energy_uj` | yes |
| Ground truth | battery energy via `upower` over 30-minute runs | no |

Measurements must run in the real session on the laptop. A headless nested
labwc does not exercise KMS, planes or PSR.

## Step 3: scenarios

Common conditions: on battery, fixed brightness, Wi-Fi state constant,
1 minute settle, 5 minutes measured, 3 repetitions each.

- S1: empty desktop, no clients.
- S2: one terminal with a blinking cursor.
- S3: typical session: panel clock, a browser with an idle tab.
- S4: fullscreen 1080p video (checks direct scanout without compositing).
- S5: locked screen, then display off.
- S6: external monitor connected.

Baselines: the same scenarios under GNOME (mutter) and, if installed, sway on
the same hardware.

## Step 4: suspects to check first

Mostly features of our own fork:

- **Late-repaint timer / auto compositor budget:** does it arm or fire when
  nothing is damaged?
- **Animation lists:** do window animations, menu/popup fades
  (`menu_animations_after_composite`) or the overview keep scheduling frames
  after they end?
- **Cursor:** is the hardware cursor plane used? A software cursor redraws on
  every mouse move.
- **Damage size:** rounded corners and shadows enlarge damaged areas; does the
  panel clock tick redraw more than its own text? Check with
  `WLR_SCENE_DEBUG_DAMAGE=highlight`.
- **Hidden clients:** do clients on other workspaces or fully covered still
  get frame callbacks and keep rendering?
- **Other processes:** Xwayland, kanshi, and Intide panel/settings helpers
  polling in the background; account for them per process.
- **VRR "Always":** can an idle output drop to its minimum refresh rate? A
  possible saving to measure, not only a cost.

## Step 5: automation and targets

A script (`dev/idle-power.sh` or a `intide-perf` mode) that:

1. checks the machine is on battery,
2. waits for the settle time,
3. samples `/proc` stats for labwc and session processes, RC6, RAPL (if
   readable), DRM commit count (if bpftrace is permitted), the labwc counters
   from step 1 and battery energy,
4. writes one JSON file per run, plus a comparison of two runs.

Targets for S1 (empty desktop):

- 0 commits/s,
- under 1 labwc wakeup/s,
- GPU in RC6 more than 99% of the time,
- package PC8–PC10 residency comparable to GNOME.

## Order of implementation

1. Counters in the fork (step 1).
2. Measurement script (step 5).
3. Baseline runs in the real session; root-only parts run by the user or with
   approved `sudo`.
4. One fix per confirmed suspect, each measured before and after.
