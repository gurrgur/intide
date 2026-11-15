# Perfetto client/compositor timelines

This integration is a **private local-use profiling build** of patched labwc.
It links the pinned Perfetto v59.1 native C SDK (Apache-2.0) into GPL-2.0-only
labwc. This does not relicense labwc or grant permission to redistribute the
combined binary. The local build is intended only for the user's expressly
requested private use; do not publish its combined packages as a generally
redistributable build.

The old experimental performance inspector remains removed. Perfetto supplies
the standard trace format, viewer and SQL analysis; no replacement custom GUI
is installed.

## Record a trace

After deliberately installing the updated local labwc/WFDE packages, use matching
**Perfetto v59.1** tools. The recorder needs `perfetto` on PATH, `/usr/bin/traced`,
and a working systemd user session. These tools are optional, are not downloaded
by the recorder, and are not required for normal desktop operation.

```sh
install -d -m 700 "$HOME/.local/state/wfde/traces"
wfde-perfetto --output "$HOME/.local/state/wfde/traces/client-timing.pftrace" \
  --duration 15 --buffer-mb 32
```

The output parent must already exist, be user-owned and private. Existing output
files, including dangling symlinks, are never overwritten. The helper uses a
private configuration file, restrictive umask and the standard recorder's
`--no-clobber` option. A failed capture retains any partial trace for inspection.

`--duration` accepts 1–3600 seconds; `--buffer-mb` accepts 1–256 MiB. The default
is a 15-second capture with a 32 MiB ring buffer. A ring keeps recent data by
replacing old data: it is not an unlimited complete-history promise. Larger
captures and high-rate activity require checking loss statistics.

The helper starts `wfde-perfetto.service` **on demand**, but never enables it or
attaches it to the desktop session target. The daemon stays running for subsequent
captures. Ctrl-C/SIGTERM reaches only the recorder, allowing it to flush; it does
not terminate the compositor or tracing service. To stop the optional daemon:

```sh
systemctl --user stop wfde-perfetto.service
```

No `traced_probes`, kernel tracing, root access, HTTP server or TCP listener is
needed. Producer and consumer sockets live in the user-owned 0700 directory
`$XDG_RUNTIME_DIR/wfde-perfetto/`, under names `producer` and `consumer`.
Processes running as the same UID remain trusted. Compositor startup initializes
the SDK; capture can begin later without restarting the compositor.

Custom `PERFETTO_PRODUCER_SOCK_NAME` / `PERFETTO_CONSUMER_SOCK_NAME` overrides are
for a manual private-daemon workflow. The convenience helper rejects overrides
that differ from its service's defaults rather than silently capturing elsewhere.

## Read the timeline

Open the local `.pftrace` file using Perfetto UI's **Open trace file** action.
For a no-network workflow use a locally hosted/offline UI. Do not use upload/share
features for these private captures. See the [official UI guide](https://perfetto.dev/docs/visualization/perfetto-ui).

Logical client and surface tracks are not OS threads. They record what labwc
observes; separate labwc/output tracks show compositor activity. Native tracks
and IDs avoid fabricating thread identities for clients handled by one event loop.
Expand client groups to distinguish toplevel surfaces, subsurfaces and popups.
A Wayland connection can own several windows; Xwayland can group several X11
applications behind one Wayland connection. PIDs and app IDs are metadata, not
stable connection identities.

Useful observations include callback dispatch, commit processing, buffer
readiness, sampling, output submission and presentation. These have different
meanings:

- **Request processing:** when the server handles a request, not when the client
  originally sent it or received an earlier callback.
- **Input delivery:** keyboard/pointer send observations after filtering, plus
  focus relationships, not physical-device event times or proof the client
  processed input. Key/button values, modifiers, pressed-key arrays, coordinates
  and axis values are not recorded. `source_time_msec32` is the protocol's
  wrapping 32-bit timestamp; `source_clock_id=0` means its clock base is unknown.
  Events stay at observation time, without backdating.
- **Compositor CPU slices:** actual instrumented server work, not remote client
  CPU/GPU execution.
- **Commit application:** not proof that texture import, rendering or presentation
  later succeeded.
- **Acquire fence available:** the fence exists; it is not necessarily signaled.
- **Producer readiness observation:** when a nonblocking observer notices the
  captured fence state, not an exact GPU timestamp. SHM has no producer GPU fence.
- **Sample attempt:** association with a render/scanout attempt, not proof that the
  attempt was submitted or displayed.
- **Buffer release:** reusable by the client; it can precede display, particularly
  after SHM upload. It is not presentation.
- **Presentation:** callback observation time and annotated hardware time/clock
  are distinct. Hardware timestamps are not placed on the trace clock without
  a verified mapping.

Several commits can coalesce, one surface can affect several outputs, callbacks
can accumulate, and occluded surfaces may legitimately stop receiving callbacks.
Use structured IDs and justified flow edges; do not read every gap as client work
or every flow as a one-to-one rendered frame. Unknown, cancelled and overflowed
observations must not be interpreted as successful readiness/presentation.

## Event coverage and bounds

The `labwc` category covers:

- Client, surface and view lifecycle; configure/acknowledge; frame callback
  request/dispatch; attach/damage and commit/cache/application.
- Keyboard/pointer protocol delivery and focus, without input payload values.
- Buffer import, acquire-fence availability/readiness, sample attempts, release
  dependencies and release observations.
- Output scheduling, frame/build/render/pass/submit/commit, presentation/discard;
  animation, snapshot and rounded-rendering work.

A release dependency's `sample_release_dependency_add_ok/error` event reports the
existing API result, not GPU completion. Readiness observations retain their
originating capture-instance epochs, including overlapping captures; later
captures must not inherit earlier pending completions.

Readiness state is capped at 64 pending observations, each owning at most four
implicit-fence FDs. Entity tracking is capped at 4096. Unknown/error/overflow
observations remain explicit; caps do not turn missing observations into success.
The SDK supports up to eight concurrently tracked capture instances here. These
bounds do not imply a hard bound on all SDK memory or collection overhead.

## SQL inspection

Use the matching official `trace_processor_shell` executable directly; wrappers
that download a binary on first use are unnecessary:

```sh
trace_processor_shell client-timing.pftrace -q analysis.sql
```

Example `analysis.sql`:

```sql
SELECT id, parent_id, name FROM track ORDER BY id;

SELECT t.name AS track, s.name, s.ts, s.dur,
       extract_arg(s.arg_set_id, 'debug.commit_id') AS commit_id
FROM slice s JOIN track t ON t.id = s.track_id
ORDER BY s.ts;

SELECT f.trace_id, a.name AS source, b.name AS destination
FROM flow f
JOIN slice a ON a.id = f.slice_out
JOIN slice b ON b.id = f.slice_in;

SELECT name, severity, value FROM stats WHERE value != 0;
```

Instants appear as zero-duration slices. Nonzero statistics need interpretation:
not all are errors, but malformed packets, missing descriptors and dropped trace
data must not be ignored when assessing timing. In particular,
`traced_buf_chunks_discarded`, `traced_buf_chunks_overwritten` and
`traced_buf_bytes_overwritten` can indicate current-session loss even though Trace
Processor classifies them as informational. Severity-only filtering misses them.

`traced_chunks_discarded` is different: it is a service-instance cumulative
rejection counter, not a per-session buffer counter. It can include late chunks
for an earlier stopped capture, but the number alone cannot identify the rejected
chunk, session or cause. Report it separately; do not dismiss it as necessarily
benign or use a successful final flush as proof of lossless collection.

## Validation evidence

Final core patch SHA-256:
`1780b29ccbd64e16dcf86d2fb228e15b0f21aff233034e5a2b0c92355ea9f5d6`.
Independent static review found no remaining findings. Clean production package
build passed nine Meson tests plus rounded geometry; archive dependency, private
ABI, license and standalone-source checks passed. WFDE's 13 Meson checks,
including 19 recorder cases, passed.

The actual extracted final compositor passed two repeated headless captures and
SQL checks for hierarchy, metadata, events, flows and graceful shutdown. Four
separate native SDK probe captures passed index-reuse and overlapping-session
routing checks; synthetic `probe_*` events are transport tests, not GPU readiness.
Bounded AMD GLES/fractional/native/animation/exit regressions passed on the prior
reviewed candidate; the final delta only reports an existing release API result.

All six final traces had empty reported error/data-loss/session-buffer loss
filters. The cumulative service discard counter nevertheless reached **4**
(main capture 2: **1**), with cause/session unattributed. No lossless claim.
Main captures use Pixman/SHM. Real implicit/explicit DMA-BUF producer readiness
and release-add hardware paths remain **untested**: no established producer
harness was available. GLES rendering tests do not fill that gap. Physical-display
latency, profiling overhead and other GPUs remain unmeasured.

Local report and artifacts: `/tmp/wfde-pf19f.Bu91aI/v/REPORT.md` and
`/tmp/wfde-pf19f.Bu91aI/`. Exact final archives:

```text
6b4eaa6ef21cfabdb9c5ed57c585937d232423bde6182766ee4af1649e1da54b  labwc-wfde-0.20.2-19-x86_64.pkg.tar.zst
650f846f6ee0529857b9549c5c6d57165da238e728e6d72e9689910234bedddc  labwc-wfde-0.20.2-19.src.tar.gz
```

Validation installed nothing, changed no host services/configuration and did not
restart the desktop. Recorder service lifecycle tests use isolated substitutes;
the host systemd user service was not exercised.

## Source/tool provenance

SDK/tools version: **v59.1**, commit
`1e9c61e9844affd7dccd3d42d9ea9f3a3d10cf6d`. Source pins for labwc and wlroots
remain unchanged. Official release assets used during development:

```text
28d497a5b01c7517b2084c4b4768a1fdbbac587242775af50f5219936056361f  perfetto-c-sdk-src.zip
7deb8c2572c6ae7ec80cd719d388041079827b0c44a1659694d5d88faa4f501e  linux-amd64.zip
```

The SDK is compiled once and linked privately; no modified system SDK ABI is
installed. Optimization and hardening remain enabled. Only the SDK translation
unit and small readiness-observer boundary disable LTO: the former preserves the
native C/C++ atomic ABI boundary, the latter preserves production-call
interposition in deterministic tests. The compositor adapter retains LTO. The standard tools are separate executables. No GUI, UI dependencies
or retired inspector sources are restored.

Trace data can reveal application identity and usage. Keep files private. SDK
tracing is not allocation-free or hard realtime; its queues and collector can lose
data under backpressure. Buffer limits and capture duration do not prove a hard
bound on every SDK allocation. File I/O is performed by the separate recorder/
service, not by compositor frame callbacks. Profiling overhead and physical-display
latency require measurement rather than inference from the timeline.
