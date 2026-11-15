#define _POSIX_C_SOURCE 200809L
/* Manual production-linked render benchmark, not headless presentation cadence.
 * Serialized CPU + GPU completion totals include glFinish/context/sync overhead;
 * these are NOT pure GPU timer measurements. No waits belong in production.
 * Run with a GLES2-capable render device; optional argument: frames (default 120).
 */
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/gles2.h>
#include <wlr/render/pass.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>
#include "render/gles2.h"
#include "render/egl.h"
#include "render/wlr_renderer.h"

#define WIDTH 2880
#define HEIGHT 1800
#define CARDS 3
#define ROUNDS 4
#define WARMUP 12

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;
static const float background[4] = {.02, .025, .03, 1};

struct card {
	struct wlr_scene_tree *tree, *frame;
	struct wlr_scene_buffer *image, *windows[2];
};

struct fixture {
	struct wlr_scene *scene;
	struct wlr_scene_output *output;
	struct card cards[CARDS];
	bool direct;
};

struct result {
	double *ms;
	size_t count, passes, draws;
};

static double now_ms(void) {
	struct timespec ts;
	assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void finish_gpu(void) {
	struct wlr_gles2_renderer *gles = gles2_get_renderer(renderer);
	struct wlr_egl_context previous;
	assert(wlr_egl_make_current(gles->egl, &previous));
	glFinish();
	assert(glGetError() == GL_NO_ERROR);
	wlr_egl_restore_context(&previous);
}

static struct wlr_buffer *texture_create(int width, int height) {
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, width, height, format);
	assert(buffer);
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
	assert(pass);
	/* Opaque, nonuniform source: no solid-color/transparent fast-path comparison. */
	for (int y = 0; y < height; y += 64) {
		for (int x = 0; x < width; x += 64) {
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, width - x < 64 ? width - x : 64,
					height - y < 64 ? height - y : 64},
				.color = {.r = .2 + .5 * x / width, .g = .3 + .4 * y / height,
					.b = ((x / 64 + y / 64) % 2) ? .65 : .35, .a = 1},
				.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		}
	}
	assert(wlr_render_pass_submit(pass));
	finish_gpu();
	return buffer;
}

static struct wlr_scene_buffer *image_create(struct wlr_scene_tree *parent,
		struct wlr_buffer *buffer) {
	struct wlr_scene_buffer *image = wlr_scene_buffer_create(parent, buffer);
	assert(image);
	pixman_region32_t opaque;
	pixman_region32_init_rect(&opaque, 0, 0, buffer->width, buffer->height);
	wlr_scene_buffer_set_opaque_region(image, &opaque);
	pixman_region32_fini(&opaque);
	return image;
}

static struct fixture fixture_create(bool direct, struct wlr_buffer *texture,
		struct wlr_buffer *window_texture) {
	struct fixture f = {.direct = direct};
	struct wlr_output *output = wlr_headless_add_output(backend, WIDTH, HEIGHT);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, WIDTH, HEIGHT, 60000);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	f.scene = wlr_scene_create();
	assert(f.scene);
	assert(wlr_scene_rect_create(&f.scene->tree, WIDTH, HEIGHT, background));
	for (int i = 0; i < CARDS; i++) {
		struct card *c = &f.cards[i];
		c->frame = wlr_scene_tree_create(&f.scene->tree);
		c->tree = wlr_scene_tree_create(&f.scene->tree);
		assert(c->frame && c->tree);
		c->image = image_create(c->tree, texture);
		for (int k = 0; k < 2; k++) {
			c->windows[k] = image_create(c->tree, window_texture);
		}
	}
	f.output = wlr_scene_output_create(f.scene, output);
	assert(f.output);
	if (renderer->features.timeline) {
		int fd = wlr_renderer_get_drm_fd(renderer);
		f.output->in_timeline = wlr_drm_syncobj_timeline_create(fd);
		f.output->out_timeline = wlr_drm_syncobj_timeline_create(fd);
		assert(f.output->in_timeline && f.output->out_timeline);
	}
	return f;
}

static void place(struct fixture *f, bool sliding, double t) {
	assert(t >= 0 && t <= 1);
	double scale = sliding ? .85 : 1 - .15 * t;
	double gap = sliding ? 32 : 32 * t;
	double position = sliding ? 2 * t : 1;
	int width = lround(WIDTH * scale), height = lround(HEIGHT * scale);
	int radius = sliding ? 20 : lround(20 * t);
	for (int i = 0; i < CARDS; i++) {
		struct card *c = &f->cards[i];
		double x = (WIDTH - width) / 2.0 + (i - position) * (width + gap);
		double y = (HEIGHT - height) / 2.0;
		wlr_scene_node_set_position(&c->tree->node, x, y);
		wlr_scene_node_set_position(&c->frame->node, x, y);
		wlr_scene_buffer_set_dest_size(c->image, width, height);
		if (f->direct) {
			wlr_scene_buffer_set_corner_radius(c->image, radius);
		} else {
			wlr_scene_tree_set_rounded(c->tree, radius ? c->frame : NULL,
				width, height, radius, 0, true, (float[4]){0, 0, 0, 1});
		}
		/* Six small window-texture quads, kept away from the card corners. */
		for (int k = 0; k < 2; k++) {
			wlr_scene_buffer_set_dest_size(c->windows[k], lround(640 * scale), lround(420 * scale));
			wlr_scene_node_set_position(&c->windows[k]->node,
				(300 + 1200 * k) * scale, (350 + 400 * k) * scale);
		}
	}
}

static void verify_pixels(struct wlr_buffer *target) {
	struct wlr_gles2_renderer *gles = gles2_get_renderer(renderer);
	struct wlr_egl_context previous;
	assert(wlr_egl_make_current(gles->egl, &previous));
	struct wlr_gles2_buffer *buffer = gles2_buffer_get_or_create(gles, target);
	assert(buffer);
	GLuint fbo = gles2_buffer_get_fbo(buffer);
	assert(fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	/* Settled center card starts at (216,135). Avoid AA boundary comparisons. */
	const int points[][2] = {{0, 0}, {216, 135}, {256, 175}, {WIDTH / 2, HEIGHT / 2}};
	uint8_t pixels[4][4];
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	for (size_t i = 0; i < 4; i++) {
		glReadPixels(points[i][0], points[i][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[i]);
		assert(pixels[i][3] == 255);
	}
	assert(glGetError() == GL_NO_ERROR);
	for (int c = 0; c < 3; c++) {
		assert(labs((long)pixels[0][c] - lround(background[c] * 255)) <= 1);
		assert(abs((int)pixels[1][c] - pixels[0][c]) <= 1);
	}
	assert(pixels[2][0] > 40 && pixels[2][1] > 60);
	assert(pixels[3][0] > 40 && pixels[3][1] > 60);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	wlr_egl_restore_context(&previous);
}

static void render(struct fixture *f, bool verify) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(f->output, &state, NULL) && state.buffer);
	finish_gpu();
	if (verify) verify_pixels(state.buffer);
	if (f->output->in_timeline) {
		/* GPU has finished: emulate release, then strip unsupported headless sync.
		 * Never signal the release timeline before glFinish above. */
		assert(state.signal_timeline && state.wait_timeline);
		assert(wlr_drm_syncobj_timeline_signal(state.signal_timeline, state.signal_point));
		wlr_drm_syncobj_timeline_unref(state.wait_timeline);
		wlr_drm_syncobj_timeline_unref(state.signal_timeline);
		state.wait_timeline = state.signal_timeline = NULL;
		state.committed &= ~(WLR_OUTPUT_STATE_WAIT_TIMELINE | WLR_OUTPUT_STATE_SIGNAL_TIMELINE);
	}
	assert(wlr_output_commit_state(f->output->output, &state));
	wlr_output_state_finish(&state);
	if (f->direct) {
		assert(f->output->rounded_stats.passes == 0);
		assert(f->output->rounded_stats.draws == 0);
	}
}

static void run(struct fixture *f, bool sliding, int frames, struct result *result) {
	finish_gpu();
	for (int i = -WARMUP; i < frames; i++) {
		double t = i < 0 ? (double)(i + WARMUP) / (WARMUP - 1) : (double)i / (frames - 1);
		double start = now_ms();
		place(f, sliding, t);
		render(f, false);
		double ms = now_ms() - start;
		assert(isfinite(ms) && ms >= 0);
		if (i >= 0) {
			result->ms[result->count++] = ms;
			result->passes += f->output->rounded_stats.passes;
			result->draws += f->output->rounded_stats.draws;
		}
	}
}

static int compare_ms(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static void report(struct result *r, bool sliding, bool direct, int frames) {
	assert(r->count == (size_t)frames * ROUNDS);
	assert(direct ? r->passes == 0 && r->draws == 0 : r->draws > 0);
	if (!direct && !sliding) assert(r->passes > 0);
	qsort(r->ms, r->count, sizeof(*r->ms), compare_ms);
	double median = (r->ms[(r->count - 1) / 2] + r->ms[r->count / 2]) / 2;
	printf("%-7s %-6s rendered=%zu/%zu median=%.3f p95=%.3f max=%.3f ms "
		"corner-producer-passes/frame=%.2f corner-draws/frame=%.2f\n",
		sliding ? "sliding" : "opening", direct ? "direct" : "legacy", r->count, r->count,
		median, r->ms[(size_t)ceil(.95 * r->count) - 1], r->ms[r->count - 1],
		(double)r->passes / r->count, (double)r->draws / r->count);
}

int main(int argc, char **argv) {
	int frames = 120;
	if (argc > 2) {
		fprintf(stderr, "usage: %s [frames: 2..10000]\n", argv[0]);
		return 1;
	}
	if (argc == 2) {
		char *end;
		errno = 0;
		long n = strtol(argv[1], &end, 10);
		if (errno || end == argv[1] || *end || n < 2 || n > 10000) {
			fprintf(stderr, "frames must be an integer in 2..10000\n");
			return 1;
		}
		frames = n;
	}
	wlr_log_init(WLR_INFO, NULL);
	struct wl_display *display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	renderer = wlr_renderer_autocreate(backend);
	assert(renderer && wlr_renderer_is_gles2(renderer) && renderer->features.rounded_texture);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	struct wlr_buffer *texture = texture_create(WIDTH, HEIGHT);
	struct wlr_buffer *windows = texture_create(640, 420);
	struct fixture fixtures[2] = {
		fixture_create(false, texture, windows), fixture_create(true, texture, windows)};
	for (int mode = 0; mode < 2; mode++) {
		place(&fixtures[mode], false, 1);
		render(&fixtures[mode], true);
	}
	printf("2880x1800, 3 cards, scale=.85 gap=32 radius=20, 6 window quads; "
		"GLES2 timeline=%d pixel-smoke-check=ok\n", renderer->features.timeline);
	printf("Serialized CPU+GPU total (scene updates/build/submit/glFinish/headless commit), "
		"NOT pure GPU time; includes context/synchronization overhead. "
		"%d rounds x %d frames/mode/scenario, %d warmup/round; alternating order.\n",
		ROUNDS, frames, WARMUP);
	struct result results[2][2] = {0};
	for (int scenario = 0; scenario < 2; scenario++) {
		for (int mode = 0; mode < 2; mode++) {
			results[scenario][mode].ms = calloc((size_t)frames * ROUNDS, sizeof(double));
			assert(results[scenario][mode].ms);
		}
		for (int round = 0; round < ROUNDS; round++) {
			for (int turn = 0; turn < 2; turn++) {
				int mode = (round + turn) % 2;
				run(&fixtures[mode], scenario, frames, &results[scenario][mode]);
			}
		}
		for (int mode = 0; mode < 2; mode++) {
			report(&results[scenario][mode], scenario, mode, frames);
			free(results[scenario][mode].ms);
		}
	}
	for (int mode = 0; mode < 2; mode++) {
		struct wlr_output *output = fixtures[mode].output->output;
		wlr_scene_output_destroy(fixtures[mode].output);
		wlr_scene_node_destroy(&fixtures[mode].scene->tree.node);
		wlr_output_destroy(output);
	}
	wlr_buffer_drop(windows);
	wlr_buffer_drop(texture);
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	return 0;
}
