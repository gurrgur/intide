# Steady dragging — release 31

Release 31 targets steady movement, not only resize or sparse repaint:

- Skip unchanged local SSD border/clip/shadow geometry. Keep output-edge resize
  hit areas current. Explicit map-time refresh handles recreated content trees and
  titlebar-triggered SSD replacement.
- Batch old/new corner damage once per group/output; resolve projected geometry
  once per operation.
- Skip fractional coverage bins when effective damage misses them. Preserve 8×8
  AA, top-color handling and allocation-failure fallbacks.
- GLES cached corners share their latest submitted result completion fence:
  **four dependency exports/waits become one per group/output pass**. This relies
  on ordered result submissions in the same GL context, not a generic rule about
  client timeline values. Client acquires, retries, new-pass waits, raw-buffer reuse
  and output releases remain intact. Vulkan's existing cache exclusion remains.

No resolution, shadow samples, transparency, AA, or synchronization is reduced.

## Actual SSD measurements

AMD Radeon 780M/radeonsi, normal DCC. Three rotated rounds of release30,
pre-coalescing31 and final31, each with nine cases ×240 measured frames after
16 warmups. Same actual-SSD fixture source, coherent matching private headers and
objects: the SSD geometry offset changed 20→24 bytes. Native mode includes real
caption/font/buttons/border/shadow; outline includes real four-corner decorations.

The enabled 2880×1800 headless output has one background and an immutable patterned
1024×768 logical client, physically sized for each scale with `native_size=true`.
A bounded .375/.625-pixel phase sweep moves the window without resizing, client
updates, focus changes or output crossings. Initial and translated partial/full
readbacks match exactly and occur outside timing.

Times are **serialized CPU+GPU completion totals**, including benchmark EGL context
switching/`glFinish`, explicit release and headless commit—not pure GPU work,
presentation latency or FPS. Median/p95 are medians of three run summaries;
maximum is the worst observed frame. Stage means are recorded separately.

| Mode / scale | Release30 median (ms) | Final31 median (ms) | Change |
|---|---:|---:|---:|
| Native SSD / 1× | .3643 | .2632 | −27.8% |
| Native SSD / 1.25× | .4267 | .3461 | −18.9% |
| Native SSD / 1.5× | .5273 | .4370 | −17.1% |
| Outline SSD / 1× | .2954 | .2676 | −9.4% |
| Outline SSD / 1.25× | .3844 | .3496 | −9.0% |
| Outline SSD / 1.5× | .4532 | .4050 | −10.6% |

Plain controls vary −1.5% to +2.0%. Coalescing alone improves five decorated cases,
but outline at 1.25× is **5.1% slower** than pre-coalescing31. Some worst-frame tails
also regress. No uniform improvement or Intel result is claimed.

Separate GDB counts (not timing) confirm native/outline dependency exports and EGL
waits **4→1**, unchanged **20/15 GL draws**, one output pass, and zero corner producer
passes/allocations. Output-completion imports remain one/frame. Native release30
also makes two texture-from-buffer API calls/frame, absent in31; this is not a
claim of two new texture allocations. Client/content revisions remain unchanged.

[Complete three-way metrics](labwc-drag-performance.csv) preserve all nine cases,
p95/max, stage/resource/revision counts and regressions. Raw logs, exact fixture,
commands, binaries and hashes are retained under
`/tmp/intide-actual-ssd-final31/` on the measurement machine. This manual actual-SSD
fixture is a profiling artifact, not a new production mode or CI timing threshold.

## Earlier experiments and checks

The SSD-local CPU translation call drops 89.9–98.3%, from .892–5.430 µs to about
.090 µs (near timing overhead). That timer excludes root movement and rendering;
it cannot establish a frame-speed improvement. An earlier synthetic 72-case
renderer experiment showed no broad drag win and had material variability. Its
results remain separate under `/tmp/intide-drag31-prepared/measurements/`; the real
SSD comparison above is not that synthetic fixture.

Full local suites: Pixman **12 pass / 2 expected skips**, normal-DCC GLES2 **14 pass**.
Checks cover actual map/remap/SSD replacement, fractional geometry, multiple
outputs, fresh/cached pixels, maximum-point selection, failed-wait retries and
new-pass waits. No forced delayed-producer stall test was added; ordering proof
and normal queued GPU tests underpin the shared-fence change.

Intel hardware and the physical desktop remain untested. No host installs,
container checks, power-policy changes, desktop restarts, global modifier override
or production CPU/GPU wait was introduced.
