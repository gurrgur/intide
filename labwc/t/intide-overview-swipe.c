/*
 * Overview workspace swipe regression: a slow horizontal swipe moves cards
 * (wallpaper snapshot under a fill rect) and a maximized window proxy by small
 * fractional steps. Every incrementally damaged frame must equal a full
 * repaint, and no wallpaper may show inside the window's area.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>

#define W 128
#define H 96
#define GAP 32.0

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;

static uint32_t *read_buffer(struct wlr_buffer *target) {
	uint32_t *pixels = calloc((size_t)target->width * target->height, 4);
	assert(pixels);
	struct wlr_texture *texture = wlr_texture_from_buffer(renderer, target);
	assert(texture && wlr_texture_read_pixels(texture,
		&(struct wlr_texture_read_pixels_options){.data = pixels,
			.format = DRM_FORMAT_ARGB8888, .stride = target->width * 4}));
	wlr_texture_destroy(texture);
	return pixels;
}

/* One output frame; @whole forces a full repaint instead of damage only. */
static uint32_t *frame(struct wlr_scene_output *so, bool whole) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (whole) {
		wlr_damage_ring_add_whole(&so->damage_ring);
	}
	assert(wlr_scene_output_build_state(so, &state, NULL));
	uint32_t *pixels = NULL;
	if (state.buffer) {
		pixels = read_buffer(state.buffer);
		assert(wlr_output_commit_state(so->output, &state));
	}
	wlr_output_state_finish(&state);
	return pixels;
}

static struct wlr_output *output_create(float scale) {
	int w = round(W * scale), h = round(H * scale);
	struct wlr_output *output = wlr_headless_add_output(backend, w, h);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, w, h, 60000);
	wlr_output_state_set_scale(&state, scale);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	return output;
}

struct card {
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *fill;
	struct wlr_scene_buffer *wallpaper;
};

static int swipe(float scale, double step) {
	struct wlr_output *output = output_create(scale);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	/* Reference: same place, always fully repainted. */
	struct wlr_output *ref_output = output_create(scale);
	struct wlr_scene_output *ref = wlr_scene_output_create(scene, ref_output);
	assert(ref);

	/* Sources: a blue wallpaper and a red maximized window below a panel. */
	struct wlr_scene_tree *sources = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *wall_src = wlr_scene_tree_create(sources);
	struct wlr_scene_tree *win_src = wlr_scene_tree_create(sources);
	assert(wlr_scene_rect_create(wall_src, W, H, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_rect *win = wlr_scene_rect_create(win_src, W, H - 8, (float[4]){1, 0, 0, 1});
	assert(win);
	wlr_scene_node_set_position(&win->node, 0, 8);
	struct wlr_scene_snapshot_image wall_img, win_img;
	assert(wlr_scene_tree_snapshot_image(wall_src, output, scale, &wall_img));
	assert(wlr_scene_tree_snapshot_image(win_src, output, scale, &win_img));
	wlr_scene_node_set_enabled(&sources->node, false);

	/* Live desktop under the stage: green wallpaper, the window itself. */
	struct wlr_scene_tree *live = wlr_scene_tree_create(&scene->tree);
	assert(wlr_scene_rect_create(live, W, H, (float[4]){0, 1, 0, 1}));
	struct wlr_scene_rect *live_win = wlr_scene_rect_create(live, W, H - 8, (float[4]){1, 1, 0, 1});
	assert(live_win);
	wlr_scene_node_set_position(&live_win->node, 0, 8);

	/* Stage like overview.c: clipped to the output; base, cards, windows. */
	struct wlr_scene_tree *stage = wlr_scene_tree_create(&scene->tree);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, W, H);
	wlr_scene_tree_set_clip_region(stage, &clip);
	pixman_region32_fini(&clip);
	assert(wlr_scene_rect_create(stage, W, H, (float[4]){.2, .2, .2, 1}));
	struct wlr_scene_tree *cards_tree = wlr_scene_tree_create(stage);
	struct wlr_scene_tree *windows_tree = wlr_scene_tree_create(stage);
	struct card cards[2];
	for (int i = 0; i < 2; i++) {
		cards[i].tree = wlr_scene_tree_create(cards_tree);
		cards[i].fill = wlr_scene_rect_create(cards[i].tree, W, H, (float[4]){.3, .3, .3, 1});
		cards[i].wallpaper = wlr_scene_snapshot_image_present(&wall_img, cards[i].tree, output);
		assert(cards[i].wallpaper);
		wlr_scene_buffer_set_filter_mode(cards[i].wallpaper, WLR_SCALE_FILTER_BILINEAR);
	}
	struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&win_img, windows_tree, output);
	assert(proxy);

	free(frame(so, true));
	free(frame(ref, true));
	int failures = 0;
	size_t bytes = (size_t)output->width * output->height * 4;
	for (double pos = 0; pos <= 1.0 + 1e-9; pos += step) {
		for (int i = 0; i < 2; i++) {
			double x = (i - pos) * (W + GAP);
			wlr_scene_node_set_position(&cards[i].tree->node, x, 0);
			wlr_scene_node_set_position(&cards[i].wallpaper->node, wall_img.box.x, wall_img.box.y);
			wlr_scene_buffer_set_dest_size(cards[i].wallpaper, wall_img.box.width, wall_img.box.height);
		}
		/* Window on card 0. */
		double wx = -pos * (W + GAP);
		wlr_scene_node_set_position(&proxy->node, wx + win_img.box.x, win_img.box.y);
		wlr_scene_buffer_set_dest_size(proxy, win_img.box.width, win_img.box.height);

		uint32_t *inc = frame(so, false);
		uint32_t *full = frame(ref, true);
		if (!inc) {
			free(full);
			continue;
		}
		if (memcmp(inc, full, bytes)) {
			int bad = 0, fx = -1, fy = -1;
			for (int y = 0; y < output->height; y++) for (int x = 0; x < output->width; x++) {
				if (inc[y * output->width + x] != full[y * output->width + x]) {
					if (!bad++) { fx = x; fy = y; }
				}
			}
			if (failures++ < 5) {
				fprintf(stderr, "scale %.2f pos %.4f: %d stale pixels, first (%d,%d) inc %08x full %08x\n",
					scale, pos, bad, fx, fy, inc[fy * output->width + fx], full[fy * output->width + fx]);
			}
		}
		for (int i = 0; i < output->width * output->height; i++) {
			if (full[i] == 0xff00ff00 || full[i] == 0xffffff00 || inc[i] == 0xff00ff00 || inc[i] == 0xffffff00) {
				if (failures++ < 5) {
					fprintf(stderr, "scale %.2f pos %.4f: live desktop at (%d,%d)\n",
						scale, pos, i % output->width, i / output->width);
				}
				break;
			}
		}
		/*
		 * The window covers its card in its rows: no wallpaper there, in
		 * either frame. Skip one pixel per edge, which filtering may blend.
		 */
		int row = output->height / 2;
		int x0 = fmax(0, round(wx * scale) + 1), x1 = fmin(output->width, round((wx + W) * scale) - 1);
		for (int f = 0; f < 2; f++) {
			uint32_t *p = &(f ? inc : full)[row * output->width];
			for (int x = x0; x < x1; x++) {
				if (p[x] != 0xffff0000) {
					if (failures++ < 5) {
						fprintf(stderr, "scale %.2f pos %.4f: wallpaper at x=%d (left %08x right %08x)\n",
							scale, pos, x, x ? p[x - 1] : 0, x + 1 < output->width ? p[x + 1] : 0);
					}
					break;
				}
			}
		}
		free(inc);
		free(full);
	}
	wlr_scene_snapshot_image_finish(&wall_img);
	wlr_scene_snapshot_image_finish(&win_img);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
	wlr_output_destroy(ref_output);
	return failures;
}

int main(void) {
	struct wl_display *display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	renderer = getenv("INTIDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	const float scales[] = {1, 1.25, 1.5, 1.75, 2};
	int failures = 0;
	for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
		failures += swipe(scales[i], 0.00731);
	}
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	if (failures) {
		fprintf(stderr, "overview swipe: %d failing frames\n", failures);
		return 1;
	}
	puts("overview swipe: incremental frames match full repaints OK");
	return 0;
}
