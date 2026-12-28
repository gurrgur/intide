/* Production scene/render regression; no session, socket or host display. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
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
#include "render/wlr_renderer.h"
#include "render/gles2.h"
#include "render/egl.h"
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/transform.h>
#include "types/wlr_scene.h"

static struct wl_display *display;
static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;
static struct wlr_drm_syncobj_timeline *paint_timeline;
static uint64_t paint_point;

static uint32_t *capture(struct wlr_scene_output *scene_output) {
	struct wlr_output *output = scene_output->output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL) && state.buffer);
	uint32_t *pixels = calloc((size_t)output->width * output->height, 4);
	assert(pixels);
	if (wlr_renderer_is_gles2(output->renderer)) {
		/* Read the actual target FBO, without a second EGLImage/DMA-BUF round-trip. */
		struct wlr_gles2_renderer *gles = gles2_get_renderer(output->renderer);
		struct wlr_egl_context previous;
		assert(wlr_egl_make_current(gles->egl, &previous));
		struct wlr_gles2_buffer *buffer = gles2_buffer_get_or_create(gles, state.buffer);
		assert(buffer);
		GLuint fbo = gles2_buffer_get_fbo(buffer);
		assert(fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glFinish();
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, output->width, output->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		assert(glGetError() == GL_NO_ERROR);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		wlr_egl_restore_context(&previous);
		for (int i = 0; i < output->width * output->height; i++) {
			uint32_t p = pixels[i];
			pixels[i] = (p & 0xff00ff00) | (p & 255) << 16 | (p >> 16 & 255);
		}
	} else {
		struct wlr_texture *texture = wlr_texture_from_buffer(output->renderer, state.buffer);
		assert(texture && wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
			.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = output->width * 4}));
		wlr_texture_destroy(texture);
	}
	if (scene_output->in_timeline) {
		/* Readback completed GPU work; headless has no explicit presentation fence. */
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

static uint32_t pixel(uint32_t *pixels, struct wlr_output *output, int x, int y) {
	int w, h;
	wlr_output_transformed_resolution(output, &w, &h);
	struct wlr_box box = {x, y, 1, 1};
	wlr_box_transform(&box, &box, wlr_output_transform_invert(output->transform), w, h);
	assert(box.x >= 0 && box.x < output->width && box.y >= 0 && box.y < output->height);
	return pixels[box.y * output->width + box.x] & 0xffffff;
}

static void paint(struct wlr_renderer *target_renderer, struct wlr_buffer *buffer, bool change) {
	paint_point = paint_timeline ? paint_point + 1 : 0;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(target_renderer, buffer,
		&(struct wlr_buffer_pass_options){.signal_timeline = paint_timeline, .signal_point = paint_point});
	assert(pass);
	if (change) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {buffer->width / 2 - 1, buffer->height / 2 - 1, 3, 2}, .color = {1, 1, 1, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	} else {
		for (int y = 0; y < buffer->height; y++) for (int x = 0; x < buffer->width; x++) {
			float v = (x + y) % 2 ? 240.0 / 255 : 16.0 / 255;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, 1, 1}, .color = {v, v, v, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		}
	}
	assert(wlr_render_pass_submit(pass));
}


static void compare(uint32_t *a, uint32_t *b, int w, int h, const char *what,
		double scale, enum wl_output_transform transform) {
	if (!memcmp(a, b, (size_t)w * h * 4)) return;
	for (int i = 0; i < w * h; i++) {
		if (a[i] != b[i]) {
			fprintf(stderr, "%s scale=%g transform=%d pixel=%d,%d partial=%08x full=%08x\n",
				what, scale, transform, i % w, i / w, a[i], b[i]);
			break;
		}
	}
	abort();
}

/* Square SSD model: a client buffer framed by four plain border rects, all at
 * fractional logical positions. Partial repaints must equal full repaints. */
static void check(double scale, enum wl_output_transform transform) {
	int tw = ceil(180 * scale), th = ceil(140 * scale);
	int ow = transform & WL_OUTPUT_TRANSFORM_90 ? th : tw;
	int oh = transform & WL_OUTPUT_TRANSFORM_90 ? tw : th;
	struct wlr_output *output = wlr_headless_add_output(backend, ow, oh);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state initial;
	wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, ow, oh, 60000);
	wlr_output_state_set_scale(&initial, scale);
	wlr_output_state_set_transform(&initial, transform);
	assert(wlr_output_commit_state(output, &initial));
	wlr_output_state_finish(&initial);
	double other_scale = scale == 1.25 ? 1.75 : 1.25;
	int other_w = ceil(180 * other_scale), other_h = ceil(140 * other_scale);
	struct wlr_output *other = wlr_headless_add_output(backend, other_w, other_h);
	assert(other && wlr_output_init_render(other, allocator, renderer));
	wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, other_w, other_h, 60000);
	wlr_output_state_set_scale(&initial, other_scale);
	assert(wlr_output_commit_state(other, &initial));
	wlr_output_state_finish(&initial);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_rect *background = wlr_scene_rect_create(&scene->tree, 400, 400, (float[4]){0, 0, 1, 1});
	assert(background);
	wlr_scene_node_set_position(&background->node, -100, -100);
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	assert(window && frame && content);
	content->node.projection_anchor = true;
	const float green[4] = {0, 1, 0, 1};
	/* labwc's squared SSD: a 4px caption above the client, the top border above
	 * the caption, and side borders spanning caption and client. */
	const struct wlr_box edges[5] = {{-1, -5, 33, 1}, {-1, 23, 33, 1}, {-1, -4, 1, 27}, {31, -4, 1, 27},
		{0, -4, 31, 4}};
	for (int i = 0; i < 5; i++) {
		struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, edges[i].width, edges[i].height,
			i == 4 ? (float[4]){1, 0, 0, 1} : green);
		assert(edge);
		wlr_scene_node_set_position(&edge->node, edges[i].x, edges[i].y);
		/* Same contract as labwc's SSD: edges follow the client projection. */
		edge->node.frame_reference = window;
		edge->node.frame_client = (struct wlr_fbox){-edges[i].x, -edges[i].y, 31, 23};
		edge->node.frame_caption = 4;
	}
	window->node.frame_reference_root = true;
	int nw = round(31 * scale), nh = round(23 * scale);
	/* Source viewport and buffer transform both reach the production renderer. */
	enum wl_output_transform bt = transform;
	int bw = bt & WL_OUTPUT_TRANSFORM_90 ? nh + 8 : nw + 4;
	int bh = bt & WL_OUTPUT_TRANSFORM_90 ? nw + 4 : nh + 8;
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, bw, bh, format);
	assert(buffer);
	paint(renderer, buffer, false);
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, buffer);
	assert(client);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
	client->native_size = true;
	wlr_scene_buffer_set_dest_size(client, 31, 23);
	struct wlr_fbox source = {2, 4, nw, nh};
	if (bt & WL_OUTPUT_TRANSFORM_90) source = (struct wlr_fbox){4, 2, nh, nw};
	wlr_scene_buffer_set_source_box(client, &source);
	wlr_scene_buffer_set_transform(client, bt);
	/* No nearest filter: test fails on resampling and on duplicated/dropped pixels. */
	assert(client->filter_mode == WLR_SCALE_FILTER_BILINEAR);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	wlr_scene_output_set_position(so, -30, 7);
	struct wlr_scene_output *other_so = wlr_scene_output_create(scene, other);
	assert(other_so);
	wlr_scene_output_set_position(other_so, -31, 7);
	const double positions[][2] = {{-10, 27}, {-9, 27}, {-10, 28}, {-9, 28}, {-8.625, 29.375}, {-7.125, 30.875}};
	uint32_t *pixels = NULL, *full;
	for (size_t p = 0; p < sizeof(positions) / sizeof(positions[0]); p++) {
		wlr_scene_node_set_position(&window->node, positions[p][0], positions[p][1]);
		double x, y;
		wlr_scene_node_coords_f(&client->node, &x, &y);
		assert(x == positions[p][0] && y == positions[p][1]);
		double rx, ry;
		assert(wlr_scene_node_at(&window->node, x + 10.25, y + 10.75, &rx, &ry) == &client->node);
		assert(fabs(rx - 10.25) < 1e-9 && fabs(ry - 10.75) < 1e-9);
		free(pixels); pixels = capture(so);
		/* Native client pixels: an exact checkerboard, no resampling. */
		int ix = round((x - so->x) * scale), iy = round((y - so->y) * scale);
		for (int cy = 0; cy < nh; cy++) {
			for (int cx = 0; cx < nw; cx++) {
				uint32_t c = pixel(pixels, output, ix + cx, iy + cy);
				assert(c == 0x101010 || c == 0xf0f0f0);
				if (cx + 1 < nw) assert(c != pixel(pixels, output, ix + cx + 1, iy + cy));
				if (cy + 1 < nh) assert(c != pixel(pixels, output, ix + cx, iy + cy + 1));
			}
		}
		/* Decorations meet the client without gaps or overlap, and their
		 * thickness is floored to whole device pixels (at least one). */
		int t = floor(scale + 1e-6) > 0 ? floor(scale + 1e-6) : 1;
		int cap = floor(4 * scale + 1e-6);
		for (int k = 1; k <= t; k++) {
			assert(pixel(pixels, output, ix - k, iy + nh / 2) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw - 1 + k, iy + nh / 2) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw / 2, iy + nh - 1 + k) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw / 2, iy - cap - k) == 0x00ff00);
		}
		assert(pixel(pixels, output, ix - t - 1, iy + nh / 2) == 0x0000ff);
		assert(pixel(pixels, output, ix + nw + t, iy + nh / 2) == 0x0000ff);
		assert(pixel(pixels, output, ix + nw / 2, iy + nh + t) == 0x0000ff);
		assert(pixel(pixels, output, ix + nw / 2, iy - cap - t - 1) == 0x0000ff);
		for (int k = 1; k <= cap; k++) {
			assert(pixel(pixels, output, ix + nw / 2, iy - k) == 0xff0000);
		}
		wlr_damage_ring_add_whole(&so->damage_ring);
		full = capture(so);
		compare(pixels, full, ow, oh, "move", scale, transform);
		free(full);
		/* The same surface must genuinely rescale on a different output. */
		uint32_t *mixed = capture(other_so);
		int mx = round((x - other_so->x) * other_scale), my = round((y - other_so->y) * other_scale);
		int mh = round(23 * other_scale);
		assert(pixel(mixed, other, mx - 1, my + mh / 2) == 0x00ff00);
		wlr_damage_ring_add_whole(&other_so->damage_ring);
		full = capture(other_so);
		compare(mixed, full, other_w, other_h, "mixed", other_scale, 0);
		free(mixed); free(full);
	}
	/* Transformed/cropped buffer-local damage must match a forced full repaint. */
	paint(renderer, buffer, true);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, bw / 2 - 1, bh / 2 - 1, 3, 2);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &clip,
			.wait_timeline = paint_timeline, .wait_point = paint_point});
	pixman_region32_fini(&clip);
	uint32_t *partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	compare(partial, full, ow, oh, "buffer damage", scale, transform);
	free(partial); free(full);
	/* Fractional source crops genuinely resample; damage cannot truncate their origin. */
	struct wlr_fbox fractional = source;
	fractional.x += .25; fractional.y += .375;
	fractional.width -= .5; fractional.height -= .625;
	wlr_scene_buffer_set_source_box(client, &fractional);
	partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	compare(partial, full, ow, oh, "fractional crop", scale, transform);
	free(partial); free(full);
	wlr_scene_buffer_set_source_box(client, &source);
	paint(renderer, buffer, false);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
	/* An overview snapshot preserves the exact device-pixel phase. */
	uint32_t *live = capture(so);
	struct wlr_scene_snapshot_image image;
	assert(wlr_scene_tree_snapshot_image(window, output, scale, &image));
	struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&image, &scene->tree, output);
	assert(proxy);
	assert(fabs(proxy->dst_width * scale - proxy->buffer_width) < 1e-4);
	assert(fabs(proxy->dst_height * scale - proxy->buffer_height) < 1e-4);
	wlr_scene_node_set_enabled(&window->node, false);
	uint32_t *retained = capture(so);
	for (int i = 0; i < ow * oh; i++) {
		for (int channel = 0; channel < 4; channel++) {
			int a = (retained[i] >> (8 * channel)) & 255, b = (live[i] >> (8 * channel)) & 255;
			if (abs(a - b) > 2) {
				fprintf(stderr, "snapshot scale=%g transform=%d pixel=%d,%d retained=%08x live=%08x\n",
					scale, transform, i % ow, i / ow, retained[i], live[i]);
				abort();
			}
		}
	}
	free(retained); free(live); free(pixels);
	wlr_scene_node_destroy(&proxy->node);
	wlr_scene_snapshot_image_finish(&image);
	wlr_scene_node_set_enabled(&window->node, true);
	/* Negative fractional positions keep partial and full repaints identical. */
	wlr_scene_node_set_position(&window->node, -35.25, 27.625);
	partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	compare(partial, full, ow, oh, "negative", scale, transform);
	free(partial); free(full);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(other);
	wlr_output_destroy(output);
}

static void precise_geometry(void) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_set_position(&tree->node, .375, -.625);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, 2.25, 3.75, (float[4]){1, 1, 1, 1});
	assert(rect && rect->width == 2.25 && rect->height == 3.75);
	wlr_scene_node_set_position(&rect->node, .125, .25);
	double x, y;
	wlr_scene_node_coords_f(&rect->node, &x, &y);
	assert(x == .5 && y == -.375);
	struct wlr_box bounds;
	scene_node_get_bounds(&rect->node, x, y, &bounds);
	assert(bounds.x == 0 && bounds.y == -1 && bounds.width == 3 && bounds.height == 5);
	assert(wlr_scene_node_at(&tree->node, x + 2.249, y + .5, NULL, NULL) == &rect->node);
	assert(!wlr_scene_node_at(&tree->node, x + 2.251, y + .5, NULL, NULL));
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, 1, 1);
	wlr_scene_tree_set_clip_region(tree, &clip);
	assert(wlr_scene_node_at(&tree->node, .375 + .999, -.625 + .999, NULL, NULL) == &rect->node);
	assert(!wlr_scene_node_at(&tree->node, .375 + 1.001, -.625 + .999, NULL, NULL));
	pixman_region32_fini(&clip);
	struct wlr_scene_buffer *buffer = wlr_scene_buffer_create(tree, NULL);
	assert(buffer);
	wlr_scene_buffer_set_dest_size(buffer, 31.375, 23.625);
	assert(buffer->dst_width == 31.375 && buffer->dst_height == 23.625);
	wlr_scene_node_destroy(&scene->tree.node);
}

/*
 * An outline around a client's own frame (CSD with a shadow inset) meets the
 * edges the client rounds on its own: Chromium draws geometry 3,3 45x25 at
 * 1.5 from pixel round(4.5) = 5 to round(48 * 1.5) = 72, not to
 * 5 + round(67.5) = 73, which left a one-pixel gap.
 */
static void csd_inset_edges(void) {
	const double scale = 1.5;
	struct wlr_output *output = wlr_headless_add_output(backend, 200, 150);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state initial;
	wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, 200, 150, 60000);
	wlr_output_state_set_scale(&initial, scale);
	assert(wlr_output_commit_state(output, &initial));
	wlr_output_state_finish(&initial);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	assert(wlr_scene_rect_create(&scene->tree, 200, 150, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	/* Above the client here, so its white inset shows any unshaded seam. */
	struct wlr_scene_tree *shadow_tree = wlr_scene_tree_create(window);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	assert(window && shadow_tree && content && frame);
	window->node.frame_reference_root = true;
	const struct wlr_fbox geometry = {3, 3, 45, 25};
	/* labwc's drop shadow: the outline's outer box cut out of a blurred rect */
	struct wlr_scene_rect *shadow = wlr_scene_rect_create(shadow_tree, 67, 47, (float[4]){0, 0, 0, .5});
	assert(shadow);
	wlr_scene_node_set_position(&shadow->node, -8, -8);
	wlr_scene_rect_set_shadow(shadow, &(struct wlr_fbox){10, 10, 47, 27}, 0, 3);
	wlr_scene_rect_set_rounded(shadow, NULL, 0, &(struct wlr_fbox){10, 10, 47, 27}, 0);
	shadow->node.frame_reference = window;
	shadow->node.frame_client = (struct wlr_fbox){geometry.x + 8, geometry.y + 8,
		geometry.width, geometry.height};
	const struct wlr_box edges[4] = {{2, 2, 47, 1}, {2, 28, 47, 1}, {2, 3, 1, 25}, {48, 3, 1, 25}};
	for (int i = 0; i < 4; i++) {
		struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, edges[i].width, edges[i].height,
			(float[4]){0, 1, 0, 1});
		assert(edge);
		wlr_scene_node_set_position(&edge->node, edges[i].x, edges[i].y);
		edge->node.frame_reference = window;
		edge->node.frame_client = (struct wlr_fbox){geometry.x - edges[i].x,
			geometry.y - edges[i].y, geometry.width, geometry.height};
	}
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, 77, 47, format);
	assert(buffer);
	paint(renderer, buffer, false);
	/* The CSD inset around the geometry, white. */
	paint_point = paint_timeline ? paint_point + 1 : 0;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer,
		&(struct wlr_buffer_pass_options){.signal_timeline = paint_timeline, .signal_point = paint_point});
	assert(pass);
	const struct wlr_box insets[4] = {{0, 0, 77, 5}, {0, 42, 77, 5}, {0, 5, 5, 37}, {72, 5, 5, 37}};
	for (int i = 0; i < 4; i++) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.box = insets[i],
			.color = {1, 1, 1, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	}
	assert(wlr_render_pass_submit(pass));
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, buffer);
	assert(client);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
	client->native_size = true;
	wlr_scene_buffer_set_dest_size(client, 51, 31);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	wlr_scene_node_set_position(&window->node, 10, 10);
	uint32_t *pixels = capture(so);
	/* Surface at pixel 15; geometry spans pixels 20..86 x 20..56. */
	for (int k = 0; k < 2; k++) {
		int x = k ? 86 : 20, y = k ? 56 : 20;
		assert(pixel(pixels, output, x, 40) != 0x00ff00 && pixel(pixels, output, x, 40) != 0x0000ff);
		assert(pixel(pixels, output, 50, y) != 0x00ff00 && pixel(pixels, output, 50, y) != 0x0000ff);
	}
	assert(pixel(pixels, output, 19, 40) == 0x00ff00 && pixel(pixels, output, 87, 40) == 0x00ff00);
	assert(pixel(pixels, output, 50, 19) == 0x00ff00 && pixel(pixels, output, 50, 57) == 0x00ff00);
	if (renderer->features.rounded) {
		/* The shadow's cut-out ends at the outline: no unshaded seam outside it. */
		const int seam[4][2] = {{18, 40}, {88, 40}, {50, 18}, {50, 58}};
		for (int i = 0; i < 4; i++) {
			uint32_t c = pixel(pixels, output, seam[i][0], seam[i][1]);
			if ((c & 0xff) > 0xe0) {
				fprintf(stderr, "unshaded seam beside the outline at %d,%d: %06x\n",
					seam[i][0], seam[i][1], c);
				abort();
			}
		}
	}
	free(pixels);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(output);
	puts("CSD inset: outline meets the client's own rounded edges and its shadow at 1.5 OK");
}

/*
 * A client may build its window from adjacent surfaces: Intty and libdecor put
 * the titlebar in a subsurface above the content, so no buffer holds the whole
 * window. Its outline still follows the buffers: one pixel thick, flush, and
 * the same size wherever the window is.
 */
static void split_client_edges(bool anchored) {
	const double scale = 1.5;
	struct wlr_output *output = wlr_headless_add_output(backend, 200, 150);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state initial;
	wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, 200, 150, 60000);
	wlr_output_state_set_scale(&initial, scale);
	assert(wlr_output_commit_state(output, &initial));
	wlr_output_state_finish(&initial);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	assert(wlr_scene_rect_create(&scene->tree, 200, 150, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *content = wlr_scene_tree_create(window);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
	assert(window && content && frame);
	window->node.frame_reference_root = true;
	/* As in an XDG surface tree: parts keep fixed pixel offsets. */
	content->node.projection_anchor = anchored;
	/* 45x35 window: 10 logical pixels of titlebar, 25 of content, and a
	 * resize handle outside its left edge. Odd sizes end in half a pixel. */
	const struct { struct wlr_box logical; int width, height; } parts[] = {
		{{0, 10, 45, 25}, 68, 38}, {{0, 0, 45, 10}, 68, 15}, {{-5, 0, 5, 35}, 8, 53},
	};
	const struct wlr_drm_format_set *formats = wlr_renderer_get_render_formats(renderer);
	const struct wlr_drm_format *format = wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *buffers[3];
	for (int i = 0; i < 3; i++) {
		buffers[i] = wlr_allocator_create_buffer(allocator, parts[i].width, parts[i].height, format);
		assert(buffers[i]);
		paint_point = paint_timeline ? paint_point + 1 : 0;
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffers[i],
			&(struct wlr_buffer_pass_options){.signal_timeline = paint_timeline, .signal_point = paint_point});
		assert(pass);
		/* The handle is transparent, the window red. */
		float alpha = i < 2 ? 1 : 0;
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, parts[i].width, parts[i].height},
			.color = {alpha, 0, 0, alpha}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		assert(wlr_render_pass_submit(pass));
		struct wlr_scene_buffer *part = wlr_scene_buffer_create(content, buffers[i]);
		assert(part);
		wlr_scene_buffer_set_buffer_with_options(part, buffers[i],
			&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
		part->native_size = true;
		wlr_scene_buffer_set_dest_size(part, parts[i].logical.width, parts[i].logical.height);
		wlr_scene_node_set_position(&part->node, parts[i].logical.x, parts[i].logical.y);
	}
	const struct wlr_box edges[4] = {{-1, -1, 47, 1}, {-1, 35, 47, 1}, {-1, 0, 1, 35}, {45, 0, 1, 35}};
	for (int i = 0; i < 4; i++) {
		struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, edges[i].width, edges[i].height,
			(float[4]){0, 1, 0, 1});
		assert(edge);
		wlr_scene_node_set_position(&edge->node, edges[i].x, edges[i].y);
		edge->node.frame_reference = window;
		edge->node.frame_client = (struct wlr_fbox){-edges[i].x, -edges[i].y, 45, 35};
	}
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	for (int step = 0; step < 8; step++) {
		/* Half logical pixels too: labwc keeps fractional positions. */
		double at = 20 + step * .5;
		wlr_scene_node_set_position(&window->node, at, at);
		uint32_t *pixels = capture(so);
		int origin = round(at * scale);
		for (int axis = 0; axis < 2; axis++) {
			/* Across the middle of the window: blue, 1 green, red, 1 green, blue */
			int size = axis ? 53 : 68, across = origin + 30;
			for (int i = origin - 4; i < origin + size + 4; i++) {
				uint32_t want = i < origin - 1 || i > origin + size ? 0x0000ff :
					i < origin || i == origin + size ? 0x00ff00 : 0xff0000;
				uint32_t got = axis ? pixel(pixels, output, across, i) : pixel(pixels, output, i, across);
				if (got != want) {
					fprintf(stderr, "split client at %.1f: %s pixel %d is %06x, not %06x\n",
						at, axis ? "vertical" : "horizontal", i - origin, got, want);
					abort();
				}
			}
		}
		free(pixels);
	}
	wlr_scene_node_destroy(&scene->tree.node);
	for (int i = 0; i < 3; i++) wlr_buffer_drop(buffers[i]);
	wlr_output_destroy(output);
	printf("split client%s: outline stays one pixel and flush while moving at 1.5 OK\n",
		anchored ? " (anchored)" : "");
}

int main(void) {
	precise_geometry();
	/* One renderer, like a compositor: reconfigure outputs, not EGL contexts. */
	display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	renderer = getenv("INTIDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	printf("fractional renderer timeline=%d\n", renderer->features.timeline);
	fflush(stdout);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	if (renderer->features.timeline) {
		paint_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		assert(paint_timeline);
	}
	csd_inset_edges();
	split_client_edges(false);
	split_client_edges(true);
	const double scales[] = {.75, 1, 1.25, 1.5, 1.75, 1.99, 2, 2.25};
	for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
		for (int transform = 0; transform < 8; transform++) {
			check(scales[i], transform);
		}
	}
	wlr_drm_syncobj_timeline_unref(paint_timeline);
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	puts("fractional scene: float/input/native viewport/transforms/borders/damage/snapshots OK");
	return 0;
}
