#define _POSIX_C_SOURCE 200809L
/* Interactive-move cost of rounded/outlined/shadowed windows; prints ms/frame.
 * Benchmark only: run manually, optionally with WFDE_TEST_RENDERER=1 for GL. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/pass.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include "render/wlr_renderer.h"
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/rounded_shadow.h>

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void bench(const char *name, double scale, bool rounded, bool four, bool shadow, double step,
		bool resize) {
	int ow = ceil(1280 * scale), oh = ceil(800 * scale);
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
	wlr_scene_rect_create(&scene->tree, 1280, 800, (float[4]){.2, .3, .4, 1});
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *shadow_tree = wlr_scene_tree_create(window);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	int w = 640, h = 420;
	struct wlr_scene_rect *shade = wlr_scene_rect_create(shadow_tree, w + 60, h + 60, (float[4]){0, 0, 0, .2});
	wlr_scene_node_set_position(&shade->node, -30, -30);
	struct wlr_scene_rect *stroke = wlr_scene_rect_create(frame, w, h, (float[4]){.5, .5, .5, 1});
	stroke->node.input_disabled = true;
	stroke->node.frame_reference = window;
	stroke->node.frame_client = (struct wlr_fbox){0, 0, w, h};
	window->node.frame_reference_root = true;
	wlr_scene_node_set_frame(&stroke->node, rounded ? 8 : 0, 1, true, false);
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator,
		round(w * scale), round(h * scale), format);
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, buffer->width, buffer->height}, .color = {1, 1, 1, 1}});
	assert(wlr_render_pass_submit(pass));
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, buffer);
	wlr_scene_buffer_set_dest_size(client, w, h);
	if (rounded) {
		pixman_region32_t clip;
		pixman_region32_init(&clip);
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				if (wlr_rounded_inside(x + .5, y + .5, w, h, 7, four)) {
					pixman_region32_union_rect(&clip, &clip, x, y, 1, 1);
				}
			}
		}
		wlr_scene_tree_set_clip_region(content, &clip);
		pixman_region32_fini(&clip);
		wlr_scene_tree_set_rounded(content, frame, w, h, 8, 1, four, (float[4]){.5, .5, .5, 1});
		struct wlr_rounded_shadow material = {.size = 50, .inset = 15, .color = {0, 0, 0, .37}};
		wlr_scene_tree_set_rounded_shadow(content, shadow ? shadow_tree : NULL, &material);
	}
	wlr_scene_node_set_enabled(&shadow_tree->node, shadow);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	if (getenv("WFDE_BENCH_TIMELINE") && renderer->features.timeline) {
		/* DRM outputs with explicit sync give corner caches their own timeline. */
		so->in_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		so->out_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		assert(so->in_timeline && so->out_timeline);
	}
	const int frames = 240;
	double x = 100, y = 100, total = 0, worst = 0;
	size_t passes = 0, pixels = 0;
	for (int i = -10; i < frames; i++) {
		x += step; y += step * .61;
		double t0 = now_ms();
		if (resize) {
			/* Interactive resize: the client grows by one logical pixel per frame. */
			int rw = w - 40 + (i + 10) % 40;
			wlr_scene_buffer_set_dest_size(client, rw, h);
			wlr_scene_rect_set_size(stroke, rw, h);
			stroke->node.frame_client = (struct wlr_fbox){0, 0, rw, h};
			if (rounded) {
				wlr_scene_tree_set_rounded(content, frame, rw, h, 8, 1, four, (float[4]){.5, .5, .5, 1});
				struct wlr_rounded_shadow material = {.size = 50, .inset = 15, .color = {0, 0, 0, .37}};
				wlr_scene_tree_set_rounded_shadow(content, shadow ? shadow_tree : NULL, &material);
			}
		} else {
			wlr_scene_node_set_position(&window->node, x, y);
		}
		struct wlr_output_state frame_state;
		wlr_output_state_init(&frame_state);
		assert(wlr_scene_output_build_state(so, &frame_state, NULL));
		/* Headless rejects explicit-sync commits; timing ends after rendering. */
		if (!so->in_timeline) assert(wlr_output_commit_state(output, &frame_state));
		wlr_output_state_finish(&frame_state);
		double t = now_ms() - t0;
		if (i >= 0) {
			total += t;
			worst = fmax(worst, t);
			passes += so->rounded_stats.passes;
			pixels += so->rounded_stats.pixels;
		}
	}
	printf("%-28s scale=%.2f avg=%.3fms worst=%.3fms corner-passes/frame=%.1f\n",
		name, scale, total / frames, worst, (double)passes / frames);
	(void)pixels;
	wlr_scene_output_destroy(so);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(output);
}

int main(int argc, char **argv) {
	struct wl_display *display = wl_display_create();
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	renderer = getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(renderer && allocator && wlr_backend_start(backend));
	const double scales[] = {1, 1.25};
	for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
		double s = scales[i];
		bench("plain", s, false, false, false, 1.37, false);
		bench("rounded native (2 tiles)", s, true, false, false, 1.37, false);
		bench("rounded native + shadow", s, true, false, true, 1.37, false);
		bench("outline", s, true, true, false, 1.37, false);
		bench("outline + shadow", s, true, true, true, 1.37, false);
		bench("outline + shadow int-step", s, true, true, true, 1, false);
		bench("resize plain", s, false, false, false, 0, true);
		bench("resize outline + shadow", s, true, true, true, 0, true);
	}
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	return 0;
}
