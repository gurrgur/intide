# Decoration performance — release 30

For the later steady-drag changes and actual-SSD measurements, see
[release 31](labwc-drag-performance.md).

Changes preserve resolution, 8×8 corner antialiasing, transparency, outline widths,
shadow samples and explicit synchronization. No global AMD modifier override,
production `glFinish`, CPU wait or forced full repaint is used.

## Work removed

- Effective frame visibility/damage/ancestor clips are computed before coverage
  iteration and reused. Undamaged corners do not hash client content.
- Identical large-window shadow corners and unchanged immutable theme textures
  survive geometry updates.
- Saturated fixed-radius corner coverage survives ordinary resizing; raw client
  pixels still refresh. Small/clamped shapes and shape/material/scale/transform
  changes retain their invalidation paths.
- Repeated successful exact timeline/point waits are reused within one GLES2 pass.
  References remain held; failures retry, and other points/new passes still wait.

Sparse-damage tests also exposed a baseline compressed-AMD-target backdrop bug
outside corner tiles. The DCC-only opaque-write-to-blend submission boundary fixes
correctness, with measurable cost. See [fractional scaling](labwc-fractional-scaling.md).

## Measurements

AMD Radeon 780M/radeonsi, normal DCC, `/dev/dri/renderD128`. Three rotated runs per
renderer variant, 72 scenarios, 120 measured frames plus 12 warmups per scenario.
OLD is the saved pre-optimization renderer. DCC-only changes exactly its GLES2
pass object to include the correctness fix. FINAL includes all optimizations.
All three use byte-identical benchmark objects.

Renderer times are **serialized CPU+GPU completion totals**, including benchmark
context switching, `glFinish`, synthetic release and headless commit—not pure GPU
work, presentation latency or FPS. Sparse cases use 16 stationary windows and 8×8
outside/interior damage without client-content changes.

Representative outline + shadow medians, milliseconds:

| Scale / operation | OLD | DCC-only | FINAL |
|---|---:|---:|---:|
| 1× resize | 2.398 | 2.539 | 1.260 |
| 1.25× resize | 3.023 | 3.294 | 1.412 |
| 1.5× resize | 3.729 | 3.983 | 1.637 |
| 1.5× sparse outside | .141 | .141 | .090 |
| 1.5× sparse interior | .160 | .138 | .113 |
| 1× translation | .191 | .216 | .254 |
| 1.25× translation | .228 | .274 | .277 |
| 1.5× translation | .275 | .312 | .275 |

Across all styles/shadow settings/scales, median case-level changes against
DCC-only are resize **−31.5%**, sparse outside **−33.7%**, sparse interior **−22.9%**,
and translation **+1.6%**. These are descriptive case summaries, not a weighted
real-desktop workload. Translation is not a blanket win: the worst shadowed 1×
translation medians remain 17.6–20.6% slower than DCC-only (~38–43 microseconds).
Some tails regress too: outline/shadow interior at 1.25× improves its OLD median
but p95 rises .182→.195 ms and worst observed frame .575→1.663 ms.

Separate actual SSD CPU updates, with an enabled 2880×1800 output, one opaque
background and visible window, improve **42.6–86.3%** across eight cases. Examples:

| Update / corners / size | Before → after median (µs) |
|---|---:|
| Shadow / 2 / large | 358.635 → 109.056 |
| Geometry / 2 / large | 614.036 → 352.514 |
| Shadow / 4 / large | 564.333 → 77.476 |
| Geometry / 4 / large | 639.935 → 147.508 |

Both CPU variants use identical latest test objects and frozen shared objects;
only SSD shadow implementation differs. Client resize is outside the timed call.
Over 256 large-window updates, corner-image replacements drop **512/1024→0**;
tiny changing shapes still replace images. Earlier 768-node checkerboard CPU
stress results are not mixed with this visible-window fixture.

[Complete metrics](labwc-decoration-performance.csv) include all 72 renderer and
8 CPU cases, median/p95/worst maximum, counters and all regressions. Medians and
p95 are medians of three run statistics, not pooled percentiles; maximum is worst
observed across the three runs. Raw logs and the detailed control report remain
under `/tmp/intide-decor-perf-baseline/final-measurements/` on the measurement machine.

## Checks and reproduction

Full default suite: 12 pass, 2 expected feature skips. Hardware GLES2: 14 pass.
The new wait test verifies 64 bins→1 actual wait, failure retries, reference
lifetimes, pixels and new passes. Fresh/cached resize comparisons cover fractional
scales, all eight transforms, native ±1 corrections, shape/style changes and later
corner exposure. No-op theme-image revision/damage assertions also pass.

```sh
meson compile -C build-labwc-fork
INTIDE_BENCH_SSD=1 build-labwc-fork/intide-shadow-corners
INTIDE_TEST_RENDERER=1 WLR_RENDERER=gles2 \
  WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128 \
  build-labwc-fork/intide-move-bench 120
```

Run benchmarks without competing build/GPU jobs. The source benchmark is manual,
not a timing assertion in the normal suite. No physical desktop or presentation
latency test was performed; no uniform speedup is claimed.
