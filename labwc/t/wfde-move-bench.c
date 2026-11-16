#define _POSIX_C_SOURCE 200809L
/* Manual GLES2 benchmark: serialized CPU + GPU completion, NOT pure GPU time.
 * Benchmark-only glFinish and synthetic explicit releases never belong in production.
 * Optional argument: measured frames (default 120). No forced full redraws. */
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
#include <wlr/util/rounded_shadow.h>
#include "render/gles2.h"
#include "render/egl.h"
#include "render/wlr_renderer.h"

#define WIDTH 1280
#define HEIGHT 800
#define WARMUP 12
#define WINDOWS 16

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;
static const float background[4] = {.2, .3, .4, 1};
static const float border[4] = {.5, .5, .5, 1};
static const struct wlr_rounded_shadow material = {
	.size = 50, .inset = 15, .color = {0, 0, 0, .37}};

enum style { PLAIN, NATIVE, OUTLINE };
enum motion { TRANSLATE, RESIZE, SPARSE_OUTSIDE, SPARSE_INTERIOR };
struct window {
	struct wlr_scene_tree *tree, *shadow, *frame, *content;
	struct wlr_scene_rect *stroke, *shade;
	struct wlr_scene_buffer *client;
	int width, height;
};

static double now_ms(void) {
	struct timespec ts;
	assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* Same benchmark-only completion helper as wfde-overview-render-bench.c. */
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
	/* Nonuniform, unchanged client pixels exercise content hashing, not a solid fast path. */
	for (int y = 0; y < height; y += 32) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, y, width, height - y < 32 ? height - y : 32},
			.color = {.8, .7, (y / 32) % 2 ? .2 : .6, 1}});
	}
	assert(wlr_render_pass_submit(pass));
	finish_gpu();
	return buffer;
}

static void window_size(struct window *w, enum style style, bool shadow, int width) {
	wlr_scene_buffer_set_dest_size(w->client, width, w->height);
	wlr_scene_rect_set_size(w->stroke, width, w->height);
	wlr_scene_rect_set_size(w->shade, width + 60, w->height + 60);
	w->stroke->node.frame_client = (struct wlr_fbox){0, 0, width, w->height};
	if (style != PLAIN) {
		bool four = style == OUTLINE;
		pixman_region32_t clip;
		pixman_region32_init(&clip);
		/* Match the existing benchmark's client clip, including resize geometry. */
		for (int y = 0; y < w->height; y++) {
			int inset = 0;
			while (inset < width / 2 && !wlr_rounded_inside(inset + .5, y + .5,
					width, w->height, 7, four)) inset++;
			pixman_region32_union_rect(&clip, &clip, inset, y, width - 2 * inset, 1);
		}
		wlr_scene_tree_set_clip_region(w->content, &clip);
		pixman_region32_fini(&clip);
		wlr_scene_tree_set_rounded(w->content, w->frame, width, w->height, 8, 1, four, border);
		wlr_scene_tree_set_rounded_shadow(w->content, shadow ? w->shadow : NULL, &material);
	}
}

static struct window window_create(struct wlr_scene *scene, struct wlr_buffer *buffer,
		enum style style, bool shadow, int width, int height, int x, int y) {
	struct window w = {.width = width, .height = height};
	w.tree = wlr_scene_tree_create(&scene->tree);
	w.shadow = wlr_scene_tree_create(w.tree);
	w.frame = wlr_scene_tree_create(w.tree);
	w.content = wlr_scene_tree_create(w.tree);
	assert(w.tree && w.shadow && w.frame && w.content);
	w.shade = wlr_scene_rect_create(w.shadow, width + 60, height + 60, (float[4]){0, 0, 0, .2});
	wlr_scene_node_set_position(&w.shade->node, -30, -30);
	w.stroke = wlr_scene_rect_create(w.frame, width, height, border);
	assert(w.shade && w.stroke);
	w.stroke->node.input_disabled = true;
	w.stroke->node.frame_reference = w.tree;
	w.tree->node.frame_reference_root = true;
	wlr_scene_node_set_frame(&w.stroke->node, style == PLAIN ? 0 : 8, 1, true, false);
	w.client = wlr_scene_buffer_create(w.content, buffer);
	assert(w.client);
	window_size(&w, style, shadow, width);
	wlr_scene_node_set_enabled(&w.shadow->node, shadow);
	wlr_scene_node_set_position(&w.tree->node, x, y);
	return w;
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
	size_t count = (size_t)target->width * target->height;
	uint8_t *pixels = malloc(count * 4);
	assert(pixels);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, target->width, target->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	assert(glGetError() == GL_NO_ERROR);
	size_t client_pixels = 0;
	for (size_t i = 0; i < count; i++) {
		assert(pixels[4 * i + 3] == 255);
		if (pixels[4 * i] > 190 && pixels[4 * i + 1] > 160) client_pixels++;
	}
	assert(client_pixels > count / 10);
	for (int c = 0; c < 3; c++) assert(labs(pixels[c] - lround(background[c] * 255)) <= 1);
	free(pixels);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	wlr_egl_restore_context(&previous);
}

static void render(struct wlr_scene_output *so, bool verify) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(so, &state, NULL) && state.buffer);
	finish_gpu();
	if (verify) verify_pixels(state.buffer);
	if (so->in_timeline) {
		/* Emulate release only AFTER GPU completion; headless cannot commit sync. */
		assert(state.signal_timeline && state.wait_timeline);
		assert(wlr_drm_syncobj_timeline_signal(state.signal_timeline, state.signal_point));
		wlr_drm_syncobj_timeline_unref(state.wait_timeline);
		wlr_drm_syncobj_timeline_unref(state.signal_timeline);
		state.wait_timeline = state.signal_timeline = NULL;
		state.committed &= ~(WLR_OUTPUT_STATE_WAIT_TIMELINE | WLR_OUTPUT_STATE_SIGNAL_TIMELINE);
	}
	assert(wlr_output_commit_state(so->output, &state));
	wlr_output_state_finish(&state);
}

static int compare_ms(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static void bench(enum style style, bool shadow, enum motion motion, double scale, int frames) {
	bool sparse = motion >= SPARSE_OUTSIDE;
	int ow = lround(WIDTH * scale), oh = lround(HEIGHT * scale);
	struct wlr_output *output = wlr_headless_add_output(backend, ow, oh);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, ow, oh, 60000);
	wlr_output_state_set_scale(&state, scale);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene && wlr_scene_rect_create(&scene->tree, WIDTH, HEIGHT, background));
	int width = sparse ? 240 : 640, height = sparse ? 130 : 420;
	struct wlr_buffer *buffer = texture_create(lround(width * scale), lround(height * scale));
	struct window windows[WINDOWS];
	for (int i = 0; i < (sparse ? WINDOWS : 1); i++) {
		windows[i] = window_create(scene, buffer, style, shadow, width, height,
			64 + (i % 4) * 300, 64 + (i / 4) * 180);
	}
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	if (renderer->features.timeline) {
		int fd = wlr_renderer_get_drm_fd(renderer);
		so->in_timeline = wlr_drm_syncobj_timeline_create(fd);
		so->out_timeline = wlr_drm_syncobj_timeline_create(fd);
		assert(so->in_timeline && so->out_timeline);
	}
	render(so, true); /* Real GPU readback outside timed samples, once per fixture. */
	double *ms = calloc(frames, sizeof(*ms));
	assert(ms);
	size_t passes = 0;
	for (int i = -WARMUP; i < frames; i++) {
		int phase = i + WARMUP + 1;
		double start = now_ms();
		if (motion == TRANSLATE) {
			/* Bounded back-and-forth movement keeps the window onscreen. */
			int p = phase % 160;
			double offset = (p < 80 ? p : 160 - p) * 1.37;
			wlr_scene_node_set_position(&windows[0].tree->node, 64 + offset, 64 + offset * .61);
		} else if (motion == RESIZE) {
			window_size(&windows[0], style, shadow, width - 40 + phase % 40);
		} else {
			/* Synthetic 8x8 cursor damage; no scene/content mutation, never full damage. */
			int x = motion == SPARSE_OUTSIDE ? 4 + phase % 16 : 64 + width / 2;
			int y = motion == SPARSE_OUTSIDE ? 4 : 64 + height / 2;
			struct wlr_box box = {lround(x * scale), lround(y * scale),
				(int)ceil(8 * scale), (int)ceil(8 * scale)};
			wlr_damage_ring_add_box(&so->damage_ring, &box);
		}
		render(so, false);
		double elapsed = now_ms() - start;
		assert(isfinite(elapsed) && elapsed >= 0);
		if (i >= 0) {
			ms[i] = elapsed;
			passes += so->rounded_stats.passes;
			if (sparse) assert(so->rounded_stats.passes == 0);
		}
	}
	qsort(ms, frames, sizeof(*ms), compare_ms);
	const char *styles[] = {"plain", "native-SSD-style", "outline"};
	const char *motions[] = {"translation", "resize", "static/synthetic-cursor-outside", "static/interior-damage"};
	printf("%-16s shadow=%d %-31s windows=%d scale=%.2f rendered=%d/%d "
		"median=%.3f p95=%.3f max=%.3f ms corner-producer-passes/frame=%.2f\n",
		styles[style], shadow, motions[motion], sparse ? WINDOWS : 1, scale, frames, frames,
		(ms[(frames - 1) / 2] + ms[frames / 2]) / 2, ms[(int)ceil(.95 * frames) - 1],
		ms[frames - 1], (double)passes / frames);
	fflush(stdout);
	free(ms);
	wlr_scene_output_destroy(so);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(output);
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
	struct wl_display *display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	renderer = wlr_renderer_autocreate(backend);
	assert(renderer && wlr_renderer_is_gles2(renderer) && renderer->features.rounded_texture);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	printf("Serialized CPU+GPU total: scene updates/build/submit/glFinish/headless commit; "
		"NOT pure GPU time; includes context/sync overhead. GLES2 timeline=%d; "
		"%d measured + %d warmup frames/case; real-pixel smoke check/case. "
		"Native-SSD-style means two rounded corners, not labwc SSD bitmap generation; "
		"plain+shadow uses a rectangular translucent shade.\n",
		renderer->features.timeline, frames, WARMUP);
	const double scales[] = {1, 1.25, 1.5};
	for (size_t s = 0; s < sizeof(scales) / sizeof(scales[0]); s++) {
		for (enum style style = PLAIN; style <= OUTLINE; style++) {
			for (int shadow = 0; shadow <= 1; shadow++) {
				for (enum motion motion = TRANSLATE; motion <= SPARSE_INTERIOR; motion++) {
					bench(style, shadow, motion, scales[s], frames);
				}
			}
		}
	}
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	return 0;
}
