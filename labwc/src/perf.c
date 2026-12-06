// SPDX-License-Identifier: GPL-2.0-only
/*
 * Performance trace, see include/perf.h and docs/performance.md.
 *
 * Main-loop passes are measured in thread CPU time, so time spent waiting
 * for events does not count and a long pass means the compositor could not
 * react (cursor stutter, late frames). Composite time is the CPU time of the
 * scene commit plus, where the renderer has timer queries, its GPU time.
 * Presentation timestamps give frame intervals; an interval of n refresh
 * periods during continuous output counts n - 1 missed refreshes.
 */
#define _POSIX_C_SOURCE 200809L
#include "perf.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include <wlr/backend/drm.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/wayland.h>
#include <wlr/render/gles2.h>
#include <wlr/render/pixman.h>
#include <wlr/render/vulkan.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <fcntl.h>
#include <unistd.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>
#include "common/mem.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"

#define MAX_SAMPLES 1024        /* per output and second; 1 kHz outputs fit */
#define STALL_EVENT_NS 8000000  /* passes over 8 ms are reported one by one */

struct samples {
	int64_t values[MAX_SAMPLES];
	int count;
};

struct perf_output {
	struct output *output;
	struct wl_list link; /* state.outputs */
	struct timespec last_present;
	bool have_present;
	int64_t frames, missed;
	struct samples composite_cpu, composite_gpu, intervals;
};

static struct {
	FILE *file;
	char *path;
	struct wl_event_source *sigusr2, *summary_timer;
	struct wl_list outputs; /* perf_output.link */
	int64_t start_ns;
	/* Current second */
	int64_t passes, pass_cpu_total, pass_cpu_max, over4, over8, over16;
	int64_t pass_composite_ns; /* composites within the running pass */
	/* Run-queue wait of the main thread (runnable, no CPU), per second */
	int schedstat_fd;
	int64_t wait_total, wait_max, wait_over4;
	struct samples input_lag; /* input event time to handling, ns */
} state = { .schedstat_fd = -1 };

static int64_t
clock_ns(clockid_t clock)
{
	struct timespec ts = {0};
	clock_gettime(clock, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static double
elapsed_s(void)
{
	return (clock_ns(CLOCK_MONOTONIC) - state.start_ns) / 1e9;
}

static void
samples_add(struct samples *s, int64_t value)
{
	if (s->count < MAX_SAMPLES) {
		s->values[s->count++] = value;
	}
}

static int
compare_i64(const void *a, const void *b)
{
	int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
	return (x > y) - (x < y);
}

/* "name":{"n":..,"p50":..,"p95":..,"max":..} in milliseconds */
static void
samples_write(const char *name, struct samples *s)
{
	if (s->count == 0) {
		fprintf(state.file, ",\"%s\":null", name);
		return;
	}
	qsort(s->values, s->count, sizeof(s->values[0]), compare_i64);
	fprintf(state.file, ",\"%s\":{\"n\":%d,\"p50\":%.3f,\"p95\":%.3f,\"max\":%.3f}",
		name, s->count, s->values[(s->count - 1) / 2] / 1e6,
		s->values[(int)((s->count - 1) * 0.95)] / 1e6,
		s->values[s->count - 1] / 1e6);
	s->count = 0;
}

/* Strings from outputs and drivers: escape what JSON needs */
static void
write_string(const char *text)
{
	fputc('"', state.file);
	for (const char *c = text ? text : ""; *c; c++) {
		if (*c == '"' || *c == '\\') {
			fputc('\\', state.file);
			fputc(*c, state.file);
		} else if ((unsigned char)*c < 0x20) {
			fprintf(state.file, "\\u%04x", *c);
		} else {
			fputc(*c, state.file);
		}
	}
	fputc('"', state.file);
}

/* Kernel driver of the renderer's DRM device, e.g. "amdgpu" or "i915" */
static void
renderer_driver(char *out, size_t size)
{
	snprintf(out, size, "unknown");
	int fd = wlr_renderer_get_drm_fd(server.renderer);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0) {
		return;
	}
	char link[128], target[256];
	snprintf(link, sizeof(link), "/sys/dev/char/%u:%u/device/driver",
		major(st.st_rdev), minor(st.st_rdev));
	ssize_t len = readlink(link, target, sizeof(target) - 1);
	if (len > 0) {
		target[len] = '\0';
		const char *name = strrchr(target, '/');
		snprintf(out, size, "%.63s", name ? name + 1 : target);
	}
}

static const char *
output_backend(struct wlr_output *wlr_output)
{
	if (wlr_output_is_drm(wlr_output)) {
		return "drm";
	} else if (wlr_output_is_headless(wlr_output)) {
		return "headless";
	} else if (wlr_output_is_wl(wlr_output)) {
		return "wayland";
	}
	return "other";
}

static void
write_header(void)
{
	const char *renderer = wlr_renderer_is_gles2(server.renderer) ? "gles2"
		: wlr_renderer_is_vk(server.renderer) ? "vulkan"
		: wlr_renderer_is_pixman(server.renderer) ? "pixman" : "other";
	char driver[64];
	renderer_driver(driver, sizeof(driver));
	fprintf(state.file, "{\"type\":\"header\",\"version\":1,\"pid\":%d,\"renderer\":\"%s\","
		"\"driver\":", getpid(), renderer);
	write_string(driver);
	fprintf(state.file, ",\"rounded\":%s,\"timeline\":%s,",
		server.renderer->features.rounded ? "true" : "false",
		server.renderer->features.timeline ? "true" : "false");
	fprintf(state.file, "\"settings\":{\"compositor_render_budget\":%d,"
		"\"client_render_budget\":%d,\"corner_radius\":%d,\"window_animations\":%s,"
		"\"async_cursor\":%s,\"wlr_renderer\":",
		rc.compositor_render_budget, rc.client_render_budget, rc.corner_radius,
		rc.window_animations ? "true" : "false",
		getenv("WLR_DRM_ASYNC_CURSOR") && !strcmp(getenv("WLR_DRM_ASYNC_CURSOR"), "1")
			? "true" : "false");
	write_string(getenv("WLR_RENDERER"));
	fprintf(state.file, "},\"outputs\":[");
	struct output *output;
	bool first = true;
	wl_list_for_each(output, &server.outputs, link) {
		struct wlr_output *o = output->wlr_output;
		fprintf(state.file, "%s{\"name\":", first ? "" : ",");
		write_string(o->name);
		fprintf(state.file, ",\"description\":");
		write_string(o->description);
		fprintf(state.file, ",\"backend\":\"%s\",\"enabled\":%s,\"width\":%d,"
			"\"height\":%d,\"refresh_mhz\":%d,\"scale\":%.3f,\"adaptive_sync\":%s}",
			output_backend(o), o->enabled ? "true" : "false", o->width, o->height,
			o->refresh, o->scale,
			o->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED
				? "true" : "false");
		first = false;
	}
	fprintf(state.file, "]}\n");
	fflush(state.file);
}

static struct perf_output *
perf_output_get(struct output *output, bool create)
{
	struct perf_output *po;
	wl_list_for_each(po, &state.outputs, link) {
		if (po->output == output) {
			return po;
		}
	}
	if (!create) {
		return NULL;
	}
	po = znew(*po);
	po->output = output;
	wl_list_insert(&state.outputs, &po->link);
	return po;
}

static void
perf_output_free(struct perf_output *po)
{
	wl_list_remove(&po->link);
	free(po);
}

/* Main thread's accumulated run-queue wait (schedstat run_delay), or -1 */
static int64_t
run_delay_ns(void)
{
	if (state.schedstat_fd < 0) {
		return -1;
	}
	char buf[96];
	ssize_t n = pread(state.schedstat_fd, buf, sizeof(buf) - 1, 0);
	if (n <= 0) {
		return -1;
	}
	buf[n] = '\0';
	long long runtime, delay;
	return sscanf(buf, "%lld %lld", &runtime, &delay) == 2 ? delay : -1;
}

static void
write_summary(void)
{
	fprintf(state.file, "{\"type\":\"summary\",\"t\":%.3f,\"loop\":{\"passes\":%ld,"
		"\"cpu_ms\":%.3f,\"max_ms\":%.3f,\"over4ms\":%ld,\"over8ms\":%ld,\"over16ms\":%ld}",
		elapsed_s(), (long)state.passes, state.pass_cpu_total / 1e6,
		state.pass_cpu_max / 1e6, (long)state.over4, (long)state.over8, (long)state.over16);
	if (state.schedstat_fd >= 0) {
		/* Time labwc was ready to run but had no CPU: what load costs it */
		fprintf(state.file, ",\"wait\":{\"total_ms\":%.3f,\"max_ms\":%.3f,\"over4ms\":%ld}",
			state.wait_total / 1e6, state.wait_max / 1e6, (long)state.wait_over4);
	}
	if (state.input_lag.count) {
		samples_write("input_lag", &state.input_lag);
	}
	fprintf(state.file, ",\"outputs\":[");
	state.passes = state.pass_cpu_total = state.pass_cpu_max = 0;
	state.over4 = state.over8 = state.over16 = 0;
	state.wait_total = state.wait_max = state.wait_over4 = 0;
	struct perf_output *po;
	bool first = true;
	wl_list_for_each(po, &state.outputs, link) {
		fprintf(state.file, "%s{\"name\":", first ? "" : ",");
		write_string(po->output->wlr_output->name);
		fprintf(state.file, ",\"frames\":%ld,\"missed\":%ld,\"budget_ms\":%.3f",
			(long)po->frames, (long)po->missed,
			output_repaint_budget_ns(po->output) / 1e6);
		samples_write("composite_cpu", &po->composite_cpu);
		samples_write("composite_gpu", &po->composite_gpu);
		samples_write("interval", &po->intervals);
		fputc('}', state.file);
		po->frames = po->missed = 0;
		first = false;
	}
	fprintf(state.file, "]}\n");
	fflush(state.file);
}

static int
handle_summary_timer(void *data)
{
	if (state.file) {
		write_summary();
		wl_event_source_timer_update(state.summary_timer, 1000);
	}
	return 0;
}

static void
perf_start(const char *path)
{
	state.file = fopen(path, "w");
	if (!state.file) {
		wlr_log_errno(WLR_ERROR, "perf: cannot open %s", path);
		return;
	}
	state.path = xstrdup(path);
	state.start_ns = clock_ns(CLOCK_MONOTONIC);
	state.passes = state.pass_cpu_total = state.pass_cpu_max = 0;
	state.over4 = state.over8 = state.over16 = 0;
	state.wait_total = state.wait_max = state.wait_over4 = 0;
	state.input_lag.count = 0;
	/* Main thread: perf_start runs from the event loop */
	state.schedstat_fd = open("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
	wlr_log(WLR_INFO, "perf: tracing to %s", path);
	write_header();
	wl_event_source_timer_update(state.summary_timer, 1000);
}

static void
perf_stop(void)
{
	if (!state.file) {
		return;
	}
	write_summary();
	fclose(state.file);
	state.file = NULL;
	if (state.schedstat_fd >= 0) {
		close(state.schedstat_fd);
		state.schedstat_fd = -1;
	}
	wlr_log(WLR_INFO, "perf: trace written to %s", state.path);
	zfree(state.path);
	wl_event_source_timer_update(state.summary_timer, 0);
	struct perf_output *po, *tmp;
	wl_list_for_each_safe(po, tmp, &state.outputs, link) {
		perf_output_free(po);
	}
}

static int
handle_sigusr2(int signal, void *data)
{
	if (state.file) {
		perf_stop();
		return 0;
	}
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char path[512];
	snprintf(path, sizeof(path), "%s/labwc-perf-%d.jsonl", dir ? dir : "/tmp", getpid());
	perf_start(path);
	return 0;
}

void
perf_init_signal(void)
{
	wl_list_init(&state.outputs);
	state.summary_timer = wl_event_loop_add_timer(server.wl_event_loop,
		handle_summary_timer, NULL);
	state.sigusr2 = wl_event_loop_add_signal(server.wl_event_loop, SIGUSR2,
		handle_sigusr2, NULL);
}

void
perf_init(void)
{
	const char *path = getenv("LABWC_PERF");
	if (path && *path) {
		perf_start(path);
	}
}

void
perf_finish(void)
{
	perf_stop();
	if (state.summary_timer) {
		wl_event_source_remove(state.summary_timer);
		state.summary_timer = NULL;
	}
	if (state.sigusr2) {
		wl_event_source_remove(state.sigusr2);
		state.sigusr2 = NULL;
	}
}

void
perf_run_loop(void)
{
	while (server.running) {
		wl_display_flush_clients(server.wl_display);
		if (!state.file) {
			wl_event_loop_dispatch(server.wl_event_loop, -1);
			continue;
		}
		state.pass_composite_ns = 0;
		int64_t delay_start = run_delay_ns();
		int64_t start = clock_ns(CLOCK_THREAD_CPUTIME_ID);
		wl_event_loop_dispatch(server.wl_event_loop, -1);
		int64_t cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - start;
		int64_t delay_end = run_delay_ns();
		if (delay_start >= 0 && delay_end >= delay_start) {
			/* Waits for a CPU on wakeup and when preempted within the pass */
			int64_t wait = delay_end - delay_start;
			state.wait_total += wait;
			if (wait > state.wait_max) {
				state.wait_max = wait;
			}
			state.wait_over4 += wait > 4000000;
		}
		if (!state.file) {
			continue; /* stopped during this pass */
		}
		state.passes++;
		state.pass_cpu_total += cpu;
		if (cpu > state.pass_cpu_max) {
			state.pass_cpu_max = cpu;
		}
		state.over4 += cpu > 4000000;
		state.over8 += cpu > 8000000;
		state.over16 += cpu > 16000000;
		if (cpu > STALL_EVENT_NS) {
			fprintf(state.file, "{\"type\":\"stall\",\"t\":%.3f,\"cpu_ms\":%.3f,"
				"\"composite_ms\":%.3f}\n", elapsed_s(), cpu / 1e6,
				state.pass_composite_ns / 1e6);
		}
	}
}

void
perf_input(uint32_t time_msec)
{
	if (!state.file || state.input_lag.count >= MAX_SAMPLES) {
		return;
	}
	/* libinput stamps events with CLOCK_MONOTONIC milliseconds */
	uint32_t now = (uint32_t)(clock_ns(CLOCK_MONOTONIC) / 1000000);
	uint32_t lag = now - time_msec;
	if (lag < 10000) { /* virtual devices may send other clocks */
		samples_add(&state.input_lag, (int64_t)lag * 1000000);
	}
}

bool
perf_active(void)
{
	return state.file != NULL;
}

void
perf_composite_gpu(struct output *output, int64_t ns)
{
	if (!state.file) {
		return;
	}
	samples_add(&perf_output_get(output, true)->composite_gpu, ns);
}

void
perf_composite(struct output *output, int64_t cpu_ns, bool committed)
{
	if (!state.file) {
		return;
	}
	struct perf_output *po = perf_output_get(output, true);
	state.pass_composite_ns += cpu_ns;
	if (committed) {
		samples_add(&po->composite_cpu, cpu_ns);
		po->frames++;
	}
}

void
perf_present(struct output *output, const struct wlr_output_event_present *event)
{
	if (!state.file || !event->presented) {
		return;
	}
	struct perf_output *po = perf_output_get(output, true);
	if (po->have_present) {
		int64_t interval = (event->when.tv_sec - po->last_present.tv_sec) * 1000000000LL
			+ (event->when.tv_nsec - po->last_present.tv_nsec);
		/* Gaps over 4 refreshes are idle time, not missed frames */
		if (event->refresh > 0 && interval > 0 && interval < 4LL * event->refresh) {
			samples_add(&po->intervals, interval);
			int64_t periods = (interval + event->refresh / 2) / event->refresh;
			if (periods > 1) {
				po->missed += periods - 1;
			}
		}
	}
	po->last_present = event->when;
	po->have_present = true;
}

void
perf_output_destroyed(struct output *output)
{
	struct perf_output *po = perf_output_get(output, false);
	if (po) {
		perf_output_free(po);
	}
}
