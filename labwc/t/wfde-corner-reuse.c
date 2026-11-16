/* Corner tiles reused across moves must equal freshly produced ones.
 * A persistent output keeps its rounded corner caches while the window moves by
 * fractional steps and its content changes; every frame is compared with a
 * newly created output at the same place, which always produces from scratch. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <GLES2/gl2.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/gles2.h>
#include <wlr/render/pass.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include "render/wlr_renderer.h"
#include "render/gles2.h"
#include "render/egl.h"
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/rounded_shadow.h>
#include <wlr/util/transform.h>

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;

/* Link wrappers stay inactive outside the focused GLES2 output-wait fixture. */
static struct {
	struct wlr_scene_output *output;
	struct wlr_render_pass *pass;
	struct wlr_drm_syncobj_timeline *timeline;
	uint64_t published;
	size_t draws, exports, waits;
	bool drawing, fail_export, fail_wait;
} wait_probe;
static PFNEGLWAITSYNCKHRPROC real_wait;

static EGLint probe_wait(EGLDisplay display, EGLSyncKHR sync, EGLint flags) {
	if (wait_probe.drawing) {
		wait_probe.waits++;
		if (wait_probe.fail_wait) {
			wait_probe.fail_wait = false;
			return EGL_FALSE;
		}
	}
	return real_wait(display, sync, flags);
}

struct wlr_render_pass *__real_wlr_renderer_begin_buffer_pass(struct wlr_renderer *,
	struct wlr_buffer *, const struct wlr_buffer_pass_options *);
struct wlr_render_pass *__wrap_wlr_renderer_begin_buffer_pass(struct wlr_renderer *,
	struct wlr_buffer *, const struct wlr_buffer_pass_options *);
void __real_wlr_render_pass_add_texture(struct wlr_render_pass *, const struct wlr_render_texture_options *);
void __wrap_wlr_render_pass_add_texture(struct wlr_render_pass *, const struct wlr_render_texture_options *);
int __real_wlr_drm_syncobj_timeline_export_sync_file(struct wlr_drm_syncobj_timeline *, uint64_t);
int __wrap_wlr_drm_syncobj_timeline_export_sync_file(struct wlr_drm_syncobj_timeline *, uint64_t);

struct wlr_render_pass *__wrap_wlr_renderer_begin_buffer_pass(struct wlr_renderer *r,
		struct wlr_buffer *buffer, const struct wlr_buffer_pass_options *options) {
	struct wlr_render_pass *pass = __real_wlr_renderer_begin_buffer_pass(r, buffer, options);
	if (wait_probe.output && options && options->signal_timeline) {
		if (options->signal_timeline == wait_probe.output->in_timeline) {
			wait_probe.pass = pass;
		} else {
			wait_probe.pass = NULL;
			/* This fixture has one cache and no client acquire/release timelines. */
			assert(!wait_probe.timeline || wait_probe.timeline == options->signal_timeline);
			wait_probe.timeline = options->signal_timeline;
			if (options->signal_point > wait_probe.published) wait_probe.published = options->signal_point;
		}
	}
	return pass;
}

void __wrap_wlr_render_pass_add_texture(struct wlr_render_pass *pass,
		const struct wlr_render_texture_options *options) {
	bool corner = wait_probe.output && pass == wait_probe.pass && options->wait_timeline;
	if (corner) {
		assert(options->wait_timeline == wait_probe.timeline);
		assert(options->wait_point == wait_probe.published && options->wait_point > 0);
		wait_probe.draws++;
		wait_probe.drawing = true;
	}
	__real_wlr_render_pass_add_texture(pass, options);
	wait_probe.drawing = false;
}

int __wrap_wlr_drm_syncobj_timeline_export_sync_file(struct wlr_drm_syncobj_timeline *timeline,
		uint64_t point) {
	if (wait_probe.drawing) {
		assert(timeline == wait_probe.timeline && point == wait_probe.published);
		wait_probe.exports++;
		if (wait_probe.fail_export) {
			wait_probe.fail_export = false;
			return -1;
		}
	}
	return __real_wlr_drm_syncobj_timeline_export_sync_file(timeline, point);
}

static struct wlr_output *make_output(int w, int h, double scale, enum wl_output_transform transform) {
	struct wlr_output *output = wlr_headless_add_output(backend, w, h);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, w, h, 60000);
	wlr_output_state_set_scale(&state, scale);
	wlr_output_state_set_transform(&state, transform);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	return output;
}

static uint32_t *capture(struct wlr_scene_output *scene_output, size_t *passes) {
	struct wlr_output *output = scene_output->output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL) && state.buffer);
	*passes = scene_output->rounded_stats.passes;
	uint32_t *pixels = calloc((size_t)output->width * output->height, 4);
	assert(pixels);
	if (wlr_renderer_is_gles2(output->renderer)) {
		struct wlr_gles2_renderer *gles = gles2_get_renderer(output->renderer);
		struct wlr_egl_context previous;
		assert(wlr_egl_make_current(gles->egl, &previous));
		struct wlr_gles2_buffer *buffer = gles2_buffer_get_or_create(gles, state.buffer);
		assert(buffer);
		glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(buffer));
		glFinish();
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, output->width, output->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		assert(glGetError() == GL_NO_ERROR);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		wlr_egl_restore_context(&previous);
	} else {
		struct wlr_texture *texture = wlr_texture_from_buffer(output->renderer, state.buffer);
		assert(texture && wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
			.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = output->width * 4}));
		wlr_texture_destroy(texture);
	}
	if (scene_output->in_timeline) {
		/* Readback completed GPU work; headless has no presentation fence. */
		assert(wlr_drm_syncobj_timeline_signal(state.signal_timeline, state.signal_point));
		wlr_drm_syncobj_timeline_unref(state.wait_timeline);
		wlr_drm_syncobj_timeline_unref(state.signal_timeline);
		state.wait_timeline = state.signal_timeline = NULL;
		state.committed &= ~(WLR_OUTPUT_STATE_WAIT_TIMELINE | WLR_OUTPUT_STATE_SIGNAL_TIMELINE);
	}
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	return pixels;
}

static void paint(struct wlr_buffer *buffer, int seed);

static void check_result_waits(void) {
	if (!wlr_renderer_is_gles2(renderer) || !renderer->features.timeline) return;
	struct wlr_output *output = make_output(240, 180, 1, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_output *fresh_output = make_output(240, 180, 1, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_scene *scene = wlr_scene_create();
	wlr_scene_rect_create(&scene->tree, 240, 180, (float[4]){.1, .3, .5, 1});
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	wlr_scene_rect_create(content, 120, 90, (float[4]){.2, .8, .3, 1});
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, 4, 4, format);
	assert(buffer);
	paint(buffer, 0);
	struct wlr_scene_buffer *child = wlr_scene_buffer_create(content, buffer);
	wlr_scene_node_set_position(&child->node, 2, 2);
	wlr_scene_node_set_position(&window->node, 40, 30);
	wlr_scene_tree_set_rounded(content, frame, 120, 90, 10, 1, true, (float[4]){.6, .6, .6, 1});
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	/* Exercise DRM output dependencies on headless, which has no backend DRM FD. */
	int drm_fd = wlr_renderer_get_drm_fd(renderer);
	so->in_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
	so->out_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
	assert(so->in_timeline && so->out_timeline);
	wait_probe.output = so;
	struct wlr_egl *egl = gles2_get_renderer(renderer)->egl;
	real_wait = egl->procs.eglWaitSyncKHR;
	assert(real_wait);
	egl->procs.eglWaitSyncKHR = probe_wait;
	size_t passes, fresh_passes;
	for (int step = 0; step < 8; step++) {
		/* Drain age damage, then damage just the bottom-left corner. The retained
		 * maximum belongs to bottom-right, which is not drawn on this frame. */
		for (int i = 0; i < 4; i++) free(capture(so, &passes));
		uint64_t previous = wait_probe.published;
		if (step == 2) {
			wlr_damage_ring_add_box(&so->damage_ring, &(struct wlr_box){39, 111, 10, 10});
		} else if (step == 3) {
			/* Only top-left is produced: other corners retain older generations. */
			paint(buffer, 1);
			pixman_region32_t damage;
			pixman_region32_init_rect(&damage, 0, 0, 4, 4);
			wlr_scene_buffer_set_buffer_with_damage(child, buffer, &damage);
			pixman_region32_fini(&damage);
		} else {
			wlr_damage_ring_add_whole(&so->damage_ring);
		}
		wait_probe.draws = wait_probe.exports = wait_probe.waits = 0;
		wait_probe.fail_export = step == 5;
		wait_probe.fail_wait = step == 6;
		uint32_t *cached = capture(so, &passes);
		assert(wait_probe.draws == (step == 2 || step == 3 ? 1 : 4));
		assert(wait_probe.exports == (step == 5 || step == 6 ? 2 : 1));
		assert(wait_probe.waits == (step == 6 ? 2 : 1));
		assert(!wait_probe.fail_export && !wait_probe.fail_wait);
		if (step == 2) assert(passes == 0 && wait_probe.published == previous);
		if (step == 3) assert(passes == 2 && wait_probe.published > previous);
		if (step == 0 || step == 1) assert(passes == 0); /* New pass waits again. */
		/* Failed export/wait skips its draw; remaining corners retry the same
		 * key. Compare fresh pixels on every complete (including recovery) frame. */
		if (step != 5 && step != 6) {
			wait_probe.output = NULL;
			struct wlr_scene_output *fso = wlr_scene_output_create(scene, fresh_output);
			assert(fso);
			uint32_t *fresh = capture(fso, &fresh_passes);
			wlr_scene_output_destroy(fso);
			assert(memcmp(cached, fresh, 240 * 180 * sizeof(*cached)) == 0);
			free(fresh);
			wait_probe.output = so;
		}
		free(cached);
	}
	wait_probe.output = NULL;
	egl->procs.eglWaitSyncKHR = real_wait;
	wlr_scene_output_destroy(so);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(output);
	wlr_output_destroy(fresh_output);
	puts("corner result waits: common published maximum, partial generations, export/wait retry and pass-local dedup OK");
}

static void paint(struct wlr_buffer *buffer, int seed) {
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
	assert(pass);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, buffer->width, buffer->height}, .color = {.9f, .9f, seed ? .2f : .7f, 1},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	/* Distinct per-cell content in the corners exposes stale or shifted tiles. */
	for (int y = 0; y < buffer->height; y += 3) {
		for (int x = 0; x < buffer->width; x += 3) {
			if ((x >= 24 && x < buffer->width - 24) || (y >= 24 && y < buffer->height - 24)) continue;
			float v = ((x / 3 + y / 3 + seed) % 5) / 4.0f;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, 3, 3}, .color = {v, 1 - v, seed ? .2f : .7f, 1},
				.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		}
	}
	assert(wlr_render_pass_submit(pass));
}

static void reshape_style(struct wlr_scene_tree *content, struct wlr_scene_tree *frame,
		struct wlr_scene_tree *shadow, const struct wlr_rounded_shadow *material,
		struct wlr_scene_rect *stroke, struct wlr_scene_buffer *client, int w, int h,
		int radius, bool four, int border, const float color[static 4]) {
	wlr_scene_buffer_set_dest_size(client, w, h);
	wlr_scene_rect_set_size(stroke, w, h);
	stroke->node.frame_client = (struct wlr_fbox){0, 0, w, h};
	wlr_scene_node_set_frame(&stroke->node, radius, border, true, false);
	pixman_region32_t clip;
	pixman_region32_init(&clip);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		if (wlr_rounded_inside(x + .5, y + .5, w, h, radius - border, four)) {
			pixman_region32_union_rect(&clip, &clip, x, y, 1, 1);
		}
	}
	wlr_scene_tree_set_clip_region(content, &clip);
	pixman_region32_fini(&clip);
	wlr_scene_rect_set_color(stroke, color);
	wlr_scene_tree_set_rounded(content, frame, w, h, radius, border, four, color);
	wlr_scene_tree_set_rounded_shadow(content, shadow, material);
}

static void reshape(struct wlr_scene_tree *content, struct wlr_scene_tree *frame,
		struct wlr_scene_tree *shadow, const struct wlr_rounded_shadow *material,
		struct wlr_scene_rect *stroke, struct wlr_scene_buffer *client, int w, int h,
		int radius, bool four) {
	reshape_style(content, frame, shadow, material, stroke, client, w, h,
		radius, four, 1, (float[4]){.6, .6, .6, 1});
}

/* Reference scene_output_damage's atomic-corner closure, without frame scheduling. */
static void close_damage(pixman_region32_t *damage, const struct wlr_box tiles[8], int w, int h) {
	pixman_region32_intersect_rect(damage, damage, 0, 0, w, h);
	bool changed;
	do {
		changed = false;
		for (int i = 0; i < 8; i++) {
			struct wlr_box box = tiles[i];
			pixman_box32_t bounds = {box.x, box.y, box.x + box.width, box.y + box.height};
			if (pixman_region32_contains_rectangle(damage, &bounds) != PIXMAN_REGION_PART) continue;
			pixman_region32_union_rect(damage, damage, box.x, box.y, box.width, box.height);
			changed = true;
		}
	} while (changed);
	pixman_region32_intersect_rect(damage, damage, 0, 0, w, h);
}

static void check_damage_batch(void) {
	/* Two groups with overlapping corners, seen by two offset outputs. Compare
	 * old per-corner submissions with one union, including offscreen closure. */
	const int moves[] = {-40, -3, 1, 37};
	for (int t = 0; t < 8; t++) for (int output = 0; output < 2; output++) {
		for (int m = 0; m < 4; m++) for (int four = 0; four < 2; four++) {
			int w = t & WL_OUTPUT_TRANSFORM_90 ? 60 : 80;
			int h = t & WL_OUTPUT_TRANSFORM_90 ? 80 : 60;
			struct wlr_box tiles[8];
			for (int i = 0; i < 8; i++) {
				tiles[i] = (struct wlr_box){
					8 + (i & 1) * 24 + (i / 4) * 12 - output * 35,
					8 + ((i & 2) / 2) * 24 + (i / 4) * 12 - output * 7, 16, 16};
				wlr_box_transform(&tiles[i], &tiles[i], wlr_output_transform_invert(t), 80, 60);
			}
			pixman_region32_t sequential, batch;
			pixman_region32_init(&sequential);
			pixman_region32_init(&batch);
			for (int i = four ? 0 : 2; i < 4; i++) {
				struct wlr_box old = tiles[i];
				struct wlr_box next = {8 + (i & 1) * 24 - output * 35 + moves[m],
					8 + ((i & 2) / 2) * 24 - output * 7 + 3, 16, 16};
				wlr_box_transform(&next, &next, wlr_output_transform_invert(t), 80, 60);
				pixman_region32_t one;
				pixman_region32_init_rect(&one, old.x, old.y, old.width, old.height);
				pixman_region32_union_rect(&one, &one, next.x, next.y, next.width, next.height);
				pixman_region32_union(&batch, &batch, &one);
				close_damage(&one, tiles, w, h);
				pixman_region32_union(&sequential, &sequential, &one);
				pixman_region32_fini(&one);
			}
			close_damage(&batch, tiles, w, h);
			assert(pixman_region32_equal(&sequential, &batch));
			pixman_region32_fini(&sequential);
			pixman_region32_fini(&batch);
		}
	}
}

static size_t check(double scale, enum wl_output_transform transform, bool four, bool shadow) {
	int lw = 260, lh = 200;
	int tw = ceil(lw * scale), th = ceil(lh * scale);
	int ow = transform & WL_OUTPUT_TRANSFORM_90 ? th : tw;
	int oh = transform & WL_OUTPUT_TRANSFORM_90 ? tw : th;
	struct wlr_output *output = make_output(ow, oh, scale, transform);
	struct wlr_output *fresh_output = make_output(ow, oh, scale, transform);

	struct wlr_scene *scene = wlr_scene_create();
	wlr_scene_rect_create(&scene->tree, lw, lh, (float[4]){.1, .3, .5, 1});
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *shadow_tree = wlr_scene_tree_create(window);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	content->node.projection_anchor = true;
	int w = 120, h = 90;
	struct wlr_scene_rect *shade = wlr_scene_rect_create(shadow_tree, w + 40, h + 40, (float[4]){0, 0, 0, .25});
	wlr_scene_node_set_position(&shade->node, -20, -20);
	struct wlr_scene_rect *stroke = wlr_scene_rect_create(frame, w, h, (float[4]){.6, .6, .6, 1});
	stroke->node.input_disabled = true;
	stroke->node.frame_reference = window;
	stroke->node.frame_client = (struct wlr_fbox){0, 0, w, h};
	window->node.frame_reference_root = true;
	wlr_scene_node_set_frame(&stroke->node, 10, 1, true, false);
	wlr_scene_rect_set_frame_top_color(stroke, (float[4]){.2, .4, .1, .7}, 3);

	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffers[2];
	for (int i = 0; i < 2; i++) {
		buffers[i] = wlr_allocator_create_buffer(allocator, round(w * scale), round(h * scale), format);
		assert(buffers[i]);
		paint(buffers[i], i);
	}
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, buffers[0]);
	client->native_size = true;
	/* A subsurface-like child near a corner moves relative to the group. */
	struct wlr_scene_rect *child = wlr_scene_rect_create(content, 9, 7, (float[4]){1, 0, 1, 1});
	wlr_scene_node_set_position(&child->node, 2, 3);

	struct wlr_rounded_shadow material = {.size = 20, .inset = 6, .color = {0, 0, 0, .4}};
	reshape(content, frame, shadow ? shadow_tree : NULL, &material, stroke, client, w, h, 10, four);
	wlr_scene_node_set_enabled(&shadow_tree->node, shadow);

	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	size_t reused = 0, passes, fresh_passes;
	double x = 40, y = 30;
	int cw = w;
	for (int step = 0; step < 56; step++) {
		/* Fractional, integral and backwards motion, sometimes no motion at all. */
		static const double dx[] = {.37, 1, -.625, 0, 2.125, .5, -1, .875};
		if (step < 40) {
			x += dx[step % 8]; y += dx[(step + 3) % 8] * .7;
			wlr_scene_node_set_position(&window->node, x, y);
		} else {
			x += .375; y += .625;
			/* Move the rounded root itself, not only its parent. Keep sibling
			 * decorations aligned, including negative/offscreen translations. */
			if (step == 40) {
				wlr_scene_node_set_position(&window->node, 0, 0);
				reshape(content, frame, shadow ? shadow_tree : NULL, &material,
					stroke, client, w, h, 10, four);
				x = 40; y = 30;
			} else if (step == 48) {
				x = -4.375; y = -3.625;
			}
			if (step >= 52) {
				/* A fixed ancestor clip cuts a different part of the left corners. */
				if (step == 52) {
					pixman_region32_t clip;
					pixman_region32_init_rect(&clip, 45, 0, 300, 200);
					wlr_scene_tree_set_clip_region(window, &clip);
					pixman_region32_fini(&clip);
				}
				x = 40 + step % 2; y = 30;
			}
			uint64_t revision = content->node.visual_revision;
			uint64_t position = content->node.local_position_revision;
			bool moved = content->node.x != x || content->node.y != y;
			wlr_scene_node_set_position(&content->node, x, y);
			assert(content->node.visual_revision == revision + moved);
			assert(content->node.local_position_revision == position + moved);
			wlr_scene_node_set_position(&frame->node, x, y);
			wlr_scene_node_set_position(&shadow_tree->node, x, y);
			if (step == 46) wlr_scene_node_set_position(&child->node, 5, 4);
		}
		if (step < 40 && step % 7 == 3) {
			/* Same-size buffer swap: pixel damage only, no geometry change. */
			pixman_region32_t damage;
			pixman_region32_init_rect(&damage, 0, 0, buffers[0]->width, buffers[0]->height);
			wlr_scene_buffer_set_buffer_with_damage(client, buffers[step % 2], &damage);
			pixman_region32_fini(&damage);
		}
		if (step < 40 && (step % 9 == 4 || step % 13 == 6)) {
			/* Interactive resize, then a radius change at an unchanged size. */
			if (step % 9 == 4) cw = w + (step % 2 ? 3 : -2);
			int radius = step % 13 == 6 ? 11 + step % 2 : 10;
			reshape(content, frame, shadow ? shadow_tree : NULL, &material, stroke, client,
				cw, h, radius, four);
		}
		if (step < 40 && step % 11 == 5) {
			wlr_scene_node_set_position(&child->node, 2 + step % 3, 3 + step % 2);
		}
		uint32_t *cached = capture(so, &passes);
		if (step > 40) {
			/* Relative child motion must invalidate; root-only motion must not. */
			if (!(step == 46 || step >= 52 ? passes > 0 : passes == 0)) {
				fprintf(stderr, "unexpected passes scale=%g transform=%d four=%d shadow=%d step=%d passes=%zu\n",
					scale, transform, four, shadow, step, passes);
				abort();
			}
		}
		struct wlr_scene_output *fso = wlr_scene_output_create(scene, fresh_output);
		assert(fso);
		uint32_t *fresh = capture(fso, &fresh_passes);
		wlr_scene_output_destroy(fso);
		if (step > 0 && passes == 0) reused++;
		for (int i = 0; i < ow * oh; i++) {
			if (cached[i] != fresh[i]) {
				fprintf(stderr, "mismatch scale=%g transform=%d four=%d shadow=%d step=%d pixel=%d,%d cached=%08x fresh=%08x\n",
					scale, transform, four, shadow, step, i % ow, i / ow, cached[i], fresh[i]);
				abort();
			}
		}
		free(cached);
		free(fresh);
	}
	/* Stationary sparse updates must equal a fresh full-damage render. */
	wlr_scene_tree_set_clip_region(window, NULL);
	wlr_scene_node_set_position(&window->node, 40, 30);
	wlr_scene_node_set_position(&content->node, 0, 0);
	wlr_scene_node_set_position(&frame->node, 0, 0);
	wlr_scene_node_set_position(&shadow_tree->node, 0, 0);
	reshape(content, frame, shadow ? shadow_tree : NULL, &material, stroke, client, w, h, 10, four);
	struct wlr_scene_rect *outside = wlr_scene_rect_create(&scene->tree, 5, 5, (float[4]){1, 0, 0, 1});
	wlr_scene_node_set_position(&outside->node, 8, 8);
	wlr_scene_buffer_set_buffer(client, buffers[0]);
	struct wlr_scene_rect *occluder = wlr_scene_rect_create(&scene->tree, 30, 20, (float[4]){.2, .7, .3, 1});
	wlr_scene_node_set_position(&occluder->node, 38, 30 + h - 15);
	wlr_scene_node_set_enabled(&occluder->node, false);
	for (int step = 0; step < 12; step++) {
		/* Drain buffer-age damage so each update tests only its own region. */
		for (int i = 0; i < 4; i++) free(capture(so, &passes));
		if (step < 6) {
			/* Outside and center changes must not hide a later corner revision. */
			float color[4] = {0, step < 3 ? 1 : 0, step < 3 ? 0 : 1, 1};
			if (step % 3 == 0) {
				wlr_scene_rect_set_color(outside, color);
			} else {
				struct wlr_box box = {
					.x = round((step % 3 == 1 ? w / 2 : 2) * scale),
					.y = round((step % 3 == 1 ? h / 2 : h - 7) * scale),
					.width = round(5 * scale), .height = round(5 * scale),
				};
				struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffers[0], NULL);
				assert(pass);
				wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
					.box = box, .color = {color[0], color[1], color[2], color[3]},
					.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
				assert(wlr_render_pass_submit(pass));
				pixman_region32_t damage;
				pixman_region32_init_rect(&damage, box.x, box.y, box.width, box.height);
				wlr_scene_buffer_set_buffer_with_damage(client, buffers[0], &damage);
				pixman_region32_fini(&damage);
			}
		} else if (step == 6) {
			wlr_scene_node_set_enabled(&occluder->node, true);
		} else if (step == 7) {
			wlr_scene_node_set_position(&occluder->node, 45, 30 + h - 15);
		} else if (step == 8) {
			wlr_scene_node_set_enabled(&occluder->node, false);
		} else if (step < 11) {
			/* New ancestor clips cut both frame bins and cached corners. */
			pixman_region32_t clip;
			pixman_region32_init_rect(&clip, step == 9 ? 4 : 7, 0, w - 12, h);
			wlr_scene_tree_set_clip_region(window, &clip);
			pixman_region32_fini(&clip);
		} else {
			wlr_scene_tree_set_clip_region(window, NULL);
		}
		uint32_t *partial = capture(so, &passes);
		if (step < 6) {
			assert(step % 3 == 2 ? passes > 0 : passes == 0);
		}
		struct wlr_scene_output *fso = wlr_scene_output_create(scene, fresh_output);
		assert(fso);
		uint32_t *full = capture(fso, &fresh_passes);
		wlr_scene_output_destroy(fso);
		for (int i = 0; i < ow * oh; i++) {
			if (partial[i] != full[i]) {
				fprintf(stderr, "sparse mismatch scale=%g transform=%d four=%d shadow=%d step=%d pixel=%d,%d partial=%08x full=%08x\n",
					scale, transform, four, shadow, step, i % ow, i / ow, partial[i], full[i]);
				abort();
			}
		}
		free(partial);
		free(full);
	}
	/* Fixed-shape resizes must refresh raw content even when coverage survives.
	 * Cross the conservative bound in both directions, then change shape/style. */
	double extent = 9 * scale + floor(scale);
	int threshold = 2 * (ceil(extent) + 1) + 2;
	int near = ceil(threshold / scale);
	const int sizes[][2] = {
		{120, 90}, {121, 90}, {120, 90}, {120, 91}, {120, 90},
		{121, 91}, {120, 90}, {near + 2, near + 2},
		{near + 1, near + 2}, {near, near + 2}, {near - 1, near + 2},
		{near, near + 2}, {near + 2, near + 2}, {near + 2, near + 1},
		{near + 2, near}, {near + 2, near - 1}, {near + 2, near},
		{near - 1, near - 1}, {near, near}, {near + 1, near + 1},
		{120, 92}, {124, 92}, {120, 92}, {124, 92},
	};
	wlr_scene_tree_set_clip_region(window, NULL);
	wlr_scene_node_set_position(&window->node, 40, 30);
	for (int step = 0; step < 40; step++) {
		int rw = step < 24 ? sizes[step][0] : 120 + step % 2;
		int rh = step < 24 ? sizes[step][1] : 90 + step % 2;
		if (step == 34 || step == 35) { rw = 121; rh = 91; }
		int radius = step >= 24 && step < 28 ? 12 : 10;
		int border = step >= 26 && step < 30 ? 2 : 1;
		float color[4] = {.6, .6, step >= 30 ? .2 : .6, step >= 30 ? .5 : 1};
		if (step == 28) material.inset = 16; /* Extended top shadow tiles. */
		if (step == 29) material.size = 17;
		/* Exact native extents, including both one-device-pixel corrections. */
		int bw = round(rw * scale), bh = round(rh * scale);
		if (step >= 20 && step < 24) {
			bw += step % 2 ? 1 : -1;
			bh += step % 2 ? -1 : 1;
		}
		if (step != 34 && step != 35) {
			struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, bw, bh, format);
			assert(buffer);
			paint(buffer, step % 2);
			wlr_scene_buffer_set_buffer(client, buffer);
			wlr_buffer_drop(buffer);
		}
		if (step == 25 || step == 27) {
			/* A later dimension-only setter must not erase pending shape changes. */
			reshape_style(content, frame, shadow ? shadow_tree : NULL, &material,
				stroke, client, rw + 1, rh, radius + 1, four, border + 1, color);
		}
		reshape_style(content, frame, shadow ? shadow_tree : NULL, &material,
			stroke, client, rw, rh, radius, four, border, color);
		if (step >= 24 && step <= 27) {
			reshape_style(content, frame, shadow ? shadow_tree : NULL, &material,
				stroke, client, rw + 1, rh, radius, four, border, color);
		}
		/* Resize while right corners are hidden; expose them on a later frame. */
		if (step >= 32) {
			wlr_scene_rect_set_size(occluder, 100, 150);
			wlr_scene_node_set_position(&occluder->node, 100, 20);
			wlr_scene_node_set_enabled(&occluder->node, step < 35);
		}
		uint32_t *cached = capture(so, &passes);
		struct wlr_scene_output *fso = wlr_scene_output_create(scene, fresh_output);
		assert(fso);
		uint32_t *fresh = capture(fso, &fresh_passes);
		wlr_scene_output_destroy(fso);
		for (int i = 0; i < ow * oh; i++) {
			if (cached[i] != fresh[i]) {
				fprintf(stderr, "resize mismatch scale=%g transform=%d four=%d shadow=%d step=%d pixel=%d,%d cached=%08x fresh=%08x\n",
					scale, transform, four, shadow, step, i % ow, i / ow, cached[i], fresh[i]);
				abort();
			}
		}
		free(cached);
		free(fresh);
	}
	/* Both outputs now retain caches. A second group overlaps corner repaint
	 * units while fractional moves cross each output's edges. */
	struct wlr_scene_tree *overlap = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *overlap_frame = wlr_scene_tree_create(overlap);
	struct wlr_scene_tree *overlap_content = wlr_scene_tree_create(overlap);
	wlr_scene_rect_create(overlap_content, 34, 28, (float[4]){.8, .2, .3, 1});
	wlr_scene_tree_set_rounded(overlap_content, overlap_frame, 34, 28, 10, 1, true,
		(float[4]){.6, .6, .6, 1});
	wlr_scene_node_set_position(&overlap->node, 145, 100);
	struct wlr_scene_output *second = wlr_scene_output_create(scene, fresh_output);
	assert(second);
	wlr_scene_output_set_position(second, 70, -10);
	struct wlr_output *oracle = make_output(ow, oh, scale, transform);
	struct wlr_scene_output *outputs[] = {so, second};
	for (int step = 0; step < 12; step++) {
		static const double positions[][2] = {{40, 30}, {40.375, 30.625}, {41, 31},
			{-4.375, -3.625}, {65.5, 100.25}, {210.375, 170.625}};
		wlr_scene_node_set_position(&window->node, positions[step % 6][0], positions[step % 6][1]);
		for (int o = 0; o < 2; o++) {
			uint32_t *cached = capture(outputs[o], &passes);
			struct wlr_scene_output *fso = wlr_scene_output_create(scene, oracle);
			assert(fso);
			wlr_scene_output_set_position(fso, outputs[o]->x, outputs[o]->y);
			uint32_t *fresh = capture(fso, &fresh_passes);
			wlr_scene_output_destroy(fso);
			for (int i = 0; i < ow * oh; i++) {
				if (cached[i] != fresh[i]) {
					fprintf(stderr, "multi-output mismatch scale=%g transform=%d four=%d shadow=%d step=%d output=%d pixel=%d,%d\n",
						scale, transform, four, shadow, step, o, i % ow, i / ow);
					abort();
				}
			}
			free(cached);
			free(fresh);
		}
	}
	wlr_scene_output_destroy(second);
	wlr_output_destroy(oracle);
	wlr_scene_output_destroy(so);
	wlr_scene_node_destroy(&scene->tree.node);
	for (int i = 0; i < 2; i++) wlr_buffer_drop(buffers[i]);
	wlr_output_destroy(output);
	wlr_output_destroy(fresh_output);
	return reused;
}

int main(void) {
	check_damage_batch();
	struct wl_display *display = wl_display_create();
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	renderer = getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	check_result_waits();
	const double scales[] = {1, 1.25, 1.5, 2};
	const enum wl_output_transform transforms[] = {
		WL_OUTPUT_TRANSFORM_NORMAL, WL_OUTPUT_TRANSFORM_90,
		WL_OUTPUT_TRANSFORM_180, WL_OUTPUT_TRANSFORM_270,
		WL_OUTPUT_TRANSFORM_FLIPPED, WL_OUTPUT_TRANSFORM_FLIPPED_90,
		WL_OUTPUT_TRANSFORM_FLIPPED_180, WL_OUTPUT_TRANSFORM_FLIPPED_270,
	};
	size_t reused = 0;
	for (size_t s = 0; s < 4; s++) for (size_t t = 0; t < 8; t++) {
		for (int four = 0; four < 2; four++) for (int shadow = 0; shadow < 2; shadow++) {
			reused += check(scales[s], transforms[t], four, shadow);
		}
	}
	/* Moves without content changes must not run offscreen corner passes. */
	printf("corner reuse: %zu frames without producer passes\n", reused);
	assert(reused > 4 * 2 * 4 * 20);
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	puts("corner reuse: cached tiles equal fresh tiles across moves, resizes and content changes OK");
	return 0;
}
