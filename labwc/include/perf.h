/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_PERF_H
#define LABWC_PERF_H
/*
 * Performance trace for characterizing labwc-intide on other systems and
 * drivers. Off by default and then free beyond one branch per event.
 *
 * Enabled with LABWC_PERF=<file> at startup, or toggled at runtime with
 * SIGUSR2 (then written to $XDG_RUNTIME_DIR/labwc-perf-<pid>.jsonl). Writes
 * JSON lines: a header (renderer, driver, outputs, relevant settings), a
 * summary per second (main-loop CPU per pass, composite CPU/GPU time,
 * presentation intervals and missed refreshes per output, the main thread's
 * run-queue wait and input event lag) and an event per
 * main-loop pass that used more than 8 ms of CPU. See docs/performance.md.
 */
#include <stdbool.h>
#include <stdint.h>

struct output;
struct wlr_output_event_present;
struct wlr_scene_timer;

/*
 * Before the renderer starts threads: signals are blocked per thread, so a
 * SIGUSR2 delivered to a driver thread created earlier would kill labwc.
 */
void perf_init_signal(void);
/* Starts tracing if LABWC_PERF is set; once outputs exist */
void perf_init(void);
void perf_finish(void);

/* Run the event loop until server_terminate(); measures each pass. */
void perf_run_loop(void);

/* Tracing is on: composites should be timed (render timer per output) */
bool perf_active(void);
/* Render time of a presented composite (scene build + render pass to GPU done) */
void perf_composite_gpu(struct output *output, int64_t ns);
/* A composite took @cpu_ns on the main thread; @committed: a frame went out */
void perf_composite(struct output *output, int64_t cpu_ns, bool committed);
/* An input event stamped @time_msec (CLOCK_MONOTONIC) is being handled */
void perf_input(uint32_t time_msec);
void perf_present(struct output *output, const struct wlr_output_event_present *event);
void perf_output_destroyed(struct output *output);

#endif /* LABWC_PERF_H */
