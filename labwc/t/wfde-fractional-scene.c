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
static size_t corner_flushes, captures;
static PFNEGLWAITSYNCKHRPROC real_wait_sync;
static size_t skipped_waits, later_waits;

static EGLint skip_first_output_wait(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags) {
	GLint viewport[4];
	glGetIntegerv(GL_VIEWPORT, viewport);
	/* Cache producers use small tiles; fail only the first output consumer. */
	if (viewport[2] > 100 && viewport[3] > 100) {
		if (!skipped_waits) {
			skipped_waits++;
			return EGL_FALSE;
		}
		later_waits++;
	}
	return real_wait_sync(dpy, sync, flags);
}

static bool amd_dcc(struct wlr_buffer *buffer) {
	struct wlr_dmabuf_attributes dmabuf;
	return wlr_buffer_get_dmabuf(buffer, &dmabuf) &&
		IS_AMD_FMT_MOD(dmabuf.modifier) && AMD_FMT_MOD_GET(DCC, dmabuf.modifier);
}

static uint32_t *capture(struct wlr_scene_output *scene_output) {
	struct wlr_output *output = scene_output->output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(scene_output, &state, NULL) && state.buffer);
	/* Fixture has at most one drawn rounded group per output pass. */
	assert(scene_output->rounded_stats.flushes <= 1);
	if (real_wait_sync) {
		assert(skipped_waits == 1 && later_waits > 0);
		assert(scene_output->rounded_stats.flushes == (size_t)amd_dcc(state.buffer));
	}
	if (!wlr_renderer_is_gles2(output->renderer) || !amd_dcc(state.buffer))
		assert(scene_output->rounded_stats.flushes == 0);
	corner_flushes += scene_output->rounded_stats.flushes;
	captures++;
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

static bool inside(double x, double y, double w, double h, double r) {
	if (x < 0 || y < 0 || x >= w || y >= h) return false;
	r = fmin(r, fmin(w / 2, h / 2));
	double dx = fmax(fmax(r - x, x - w + r), 0);
	double dy = fmax(fmax(r - y, y - h + r), 0);
	return dx * dx + dy * dy <= r * r;
}

static void paint(struct wlr_renderer *target_renderer, struct wlr_buffer *buffer, bool change) {
	paint_point = paint_timeline ? paint_point + 1 : 0;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(target_renderer, buffer,
		&(struct wlr_buffer_pass_options){.signal_timeline = paint_timeline, .signal_point = paint_point});
	assert(pass);
	if (change) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {buffer->width / 2 - 1, buffer->height / 2 - 1, 3, 2}, .color = {1, 0, 0, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	} else {
		for (int y = 0; y < buffer->height; y++) for (int x = 0; x < buffer->width; x++) {
			float v = (x + y) % 2 ? 240.0 / 255 : 16.0 / 255;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, 1, 1}, .color = {v, v, v, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		}
	}
	assert(wlr_render_pass_submit(pass));
}

static void check(double scale, enum wl_output_transform transform, bool rounded) {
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
	struct wlr_scene_rect *stroke = wlr_scene_rect_create(frame, 31, 23, (float[4]){0, 1, 0, 1});
	assert(stroke);
	stroke->node.input_disabled = true;
	stroke->node.frame_reference = window;
	stroke->node.frame_client = (struct wlr_fbox){0, 0, 31, 23};
	wlr_scene_node_set_frame(&stroke->node, rounded ? 8 : 0, 1, true, false);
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
	pixman_region32_t clip;
	pixman_region32_init(&clip);
	for (int y = 0; y < 23; y++) for (int x = 0; x < 31; x++) {
		if (inside(x + .5, y + .5, 31, 23, rounded ? 7 : 0))
			pixman_region32_union_rect(&clip, &clip, x, y, 1, 1);
	}
	if (rounded) {
		wlr_scene_tree_set_clip_region(content, &clip);
		wlr_scene_tree_set_rounded(content, frame, 31, 23, 8, 1, true, (float[4]){0, 1, 0, 1});
	}
	pixman_region32_fini(&clip);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	if (wlr_renderer_is_gles2(renderer) && paint_timeline && rounded &&
			scale == 1.75 && transform == WL_OUTPUT_TRANSFORM_270) {
		/* Exercise the DRM output's explicit cache dependencies on headless too. */
		so->in_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		so->out_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		assert(so->in_timeline && so->out_timeline);
	}
	wlr_scene_output_set_position(so, -30, 7);
	struct wlr_scene_output *other_so = wlr_scene_output_create(scene, other);
	assert(other_so);
	wlr_scene_output_set_position(other_so, -31, 7);
	const double positions[][2] = {{-10, 27}, {-9, 27}, {-10, 28}, {-9, 28}, {-8.625, 29.375}, {-7.125, 30.875}};
	uint32_t *pixels = NULL;
	for (size_t p = 0; p < sizeof(positions) / sizeof(positions[0]); p++) {
		wlr_scene_node_set_position(&window->node, positions[p][0], positions[p][1]);
		double x, y;
		wlr_scene_node_coords_f(&client->node, &x, &y);
		assert(x == positions[p][0] && y == positions[p][1]);
		double rx, ry;
		assert(wlr_scene_node_at(&window->node, x + 10.25, y + 10.75, &rx, &ry) == &client->node);
		assert(fabs(rx - 10.25) < 1e-9 && fabs(ry - 10.75) < 1e-9);
		free(pixels); pixels = capture(so);
		if (!rounded) assert(so->rounded_stats.flushes == 0);
		int ix = round((x - so->x) * scale), iy = round((y - so->y) * scale), b = floor(scale);
		for (int cy = 8 * scale; cy < nh - 8 * scale; cy++) {
			for (int cx = 8 * scale; cx < nw - 8 * scale; cx++) {
				uint32_t c = pixel(pixels, output, ix + cx, iy + cy);
				assert(c == 0x101010 || c == 0xf0f0f0);
				assert(c != pixel(pixels, output, ix + cx + 1, iy + cy));
				assert(c != pixel(pixels, output, ix + cx, iy + cy + 1));
			}
		}
		for (int k = 1; k <= b; k++) {
			assert(pixel(pixels, output, ix - k, iy + nh / 2) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw - 1 + k, iy + nh / 2) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw / 2, iy - k) == 0x00ff00);
			assert(pixel(pixels, output, ix + nw / 2, iy + nh - 1 + k) == 0x00ff00);
		}
		assert(pixel(pixels, output, ix - b - 1, iy + nh / 2) == 0x0000ff);
		assert(pixel(pixels, output, ix + nw + b, iy + nh / 2) == 0x0000ff);
		/* Ring joins and client AA use one physical model, not two masks. */
		for (int cy = -b; cy < nh + b; cy++) for (int cx = -b; cx < nw + b; cx++) {
			int inner = 0, outer = 0;
			for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 8; sx++) {
				double px = cx + (sx + .5) / 8, py = cy + (sy + .5) / 8;
				inner += inside(px, py, nw, nh, rounded ? 7 * scale : 0);
				outer += inside(px + b, py + b, nw + 2*b, nh + 2*b, rounded ? 7*scale + b : 0);
			}
			uint32_t c = pixel(pixels, output, ix + cx, iy + cy);
			bool match = false;
			for (int v = 16; v <= 240; v += 224) {
				int red = round(v * inner / 64.0);
				int green = round(v * inner / 64.0 + 255 * (outer - inner) / 64.0);
				int blue = round(v * inner / 64.0 + 255 * (64 - outer) / 64.0);
				match |= abs((int)(c >> 16) - red) <= 4 && abs((int)((c >> 8) & 255) - green) <= 4 &&
					abs((int)(c & 255) - blue) <= 4;
			}
			if (!match) {
				fprintf(stderr, "join scale=%g transform=%d rounded=%d phase=%zu pixel=%d,%d color=%06x inner=%d outer=%d\n",
					scale, transform, rounded, p, cx, cy, c, inner, outer);
				abort();
			}
		}
		wlr_damage_ring_add_whole(&so->damage_ring);
		uint32_t *full = capture(so);
		assert(!memcmp(pixels, full, (size_t)ow * oh * 4));
		free(full);
		if (wlr_renderer_is_gles2(renderer) && paint_timeline && rounded &&
				scale == 1.75 && transform == WL_OUTPUT_TRANSFORM_270 && p == 0) {
			struct wlr_gles2_renderer *gles = gles2_get_renderer(renderer);
			real_wait_sync = gles->egl->procs.eglWaitSyncKHR;
			gles->egl->procs.eglWaitSyncKHR = skip_first_output_wait;
			wlr_damage_ring_add_whole(&so->damage_ring);
			uint32_t *skipped = capture(so);
			free(skipped);
			gles->egl->procs.eglWaitSyncKHR = real_wait_sync;
			real_wait_sync = NULL;
			/* Failure injection must not alter subsequent complete rendering. */
			wlr_damage_ring_add_whole(&so->damage_ring);
			full = capture(so);
			assert(!memcmp(pixels, full, (size_t)ow * oh * 4));
			free(full);
			puts("cached-corner skipped first producer wait: later draw consumes boundary OK");
		}
		/* The same surface must genuinely rescale on a different output. */
		uint32_t *mixed = capture(other_so);
		int mx = round((x - other_so->x) * other_scale), my = round((y - other_so->y) * other_scale);
		int mw = round(31 * other_scale), mh = round(23 * other_scale);
		assert(pixel(mixed, other, mx - 1, my + mh / 2) == 0x00ff00);
		assert(pixel(mixed, other, mx + mw, my + mh / 2) == 0x00ff00);
		wlr_damage_ring_add_whole(&other_so->damage_ring);
		full = capture(other_so);
		assert(!memcmp(mixed, full, (size_t)other_w * other_h * 4));
		free(mixed); free(full);
	}
	/* Transformed/cropped buffer-local damage must match a forced full repaint. */
	paint(renderer, buffer, true);
	pixman_region32_init_rect(&clip, bw / 2 - 1, bh / 2 - 1, 3, 2);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &clip,
			.wait_timeline = paint_timeline, .wait_point = paint_point});
	pixman_region32_fini(&clip);
	uint32_t *partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	uint32_t *full = capture(so);
	assert(!memcmp(partial, full, (size_t)ow * oh * 4));
	free(partial); free(full);
	partial = capture(other_so);
	wlr_damage_ring_add_whole(&other_so->damage_ring);
	full = capture(other_so);
	assert(!memcmp(partial, full, (size_t)other_w * other_h * 4));
	free(partial); free(full);
	/* Fractional source crops genuinely resample; damage cannot truncate their origin. */
	struct wlr_fbox fractional = source;
	fractional.x += .25; fractional.y += .375;
	fractional.width -= .5; fractional.height -= .625;
	wlr_scene_buffer_set_source_box(client, &fractional);
	uint32_t *cropped = capture(so);
	paint(renderer, buffer, false);
	pixman_region32_init_rect(&clip, bw / 2 - 1, bh / 2 - 1, 3, 2);
	wlr_scene_buffer_set_buffer_with_options(client, buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &clip,
			.wait_timeline = paint_timeline, .wait_point = paint_point});
	pixman_region32_fini(&clip);
	partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	assert(!memcmp(partial, full, (size_t)ow * oh * 4));
	assert(memcmp(cropped, full, (size_t)ow * oh * 4));
	free(cropped); free(partial); free(full);
	wlr_scene_buffer_set_source_box(client, &source);
	/* A snapshot must preserve the exact device-pixel phase on every output transform. */
	struct wlr_scene_buffer *snapshot = wlr_scene_tree_snapshot(window, &scene->tree, output, scale);
	assert(snapshot);
	assert(fabs(snapshot->dst_width * scale - snapshot->buffer_width) < 1e-4);
	assert(fabs(snapshot->dst_height * scale - snapshot->buffer_height) < 1e-4);
	wlr_scene_node_set_render_suppressed(&window->node, true);
	uint32_t *single = capture(so);
	struct wlr_scene_buffer *incoming = wlr_scene_tree_snapshot(window, &scene->tree, output, scale);
	assert(incoming);
	struct wlr_scene_buffer *pair = wlr_scene_buffer_snapshot_pair(snapshot, incoming, &scene->tree, output, scale, .5);
	assert(pair);
	wlr_scene_node_set_enabled(&snapshot->node, false);
	wlr_scene_node_set_enabled(&incoming->node, false);
	wlr_scene_node_set_render_suppressed(&window->node, true);
	uint32_t *retained = capture(so);
	wlr_scene_node_destroy(&snapshot->node);
	wlr_scene_node_destroy(&incoming->node);
	wlr_scene_node_destroy(&pair->node);
	wlr_scene_node_set_render_suppressed(&window->node, false);
	full = capture(so);
	assert(!memcmp(single, full, (size_t)ow * oh * 4));
	free(single);
	for (int i = 0; i < ow * oh; i++) {
		for (int channel = 0; channel < 4; channel++) {
			int a = (retained[i] >> (8 * channel)) & 255, b = (full[i] >> (8 * channel)) & 255;
			if (abs(a - b) > 2) {
				fprintf(stderr, "snapshot pair scale=%g transform=%d rounded=%d pixel=%d,%d retained=%08x live=%08x\n",
					scale, transform, rounded, i % ow, i / ow, retained[i], full[i]);
				abort();
			}
		}
	}
	free(retained); free(full); free(pixels);
	wlr_scene_node_set_position(&window->node, -35.25, 27.625);
	partial = capture(so);
	int negx = round((window->node.x - so->x) * scale), negy = round((window->node.y - so->y) * scale);
	uint32_t visible = pixel(partial, output, negx + nw / 2, negy + nh / 2);
	assert(visible == 0x101010 || visible == 0xf0f0f0);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	assert(!memcmp(partial, full, (size_t)ow * oh * 4));
	free(partial); free(full);
	wlr_scene_node_set_position(&window->node, positions[5][0], positions[5][1]);
	if (rounded) {
		/* Exceed the bounded AA tile allocation: actual production hard-mask fallback. */
		wlr_scene_tree_set_rounded(content, frame, 31, 23, 1000, 1, true, (float[4]){0, 1, 0, 1});
		partial = capture(so);
		assert(so->rounded_stats.passes == 0);
		int fx = round((window->node.x - so->x) * scale), fy = round((window->node.y - so->y) * scale);
		assert(pixel(partial, output, fx, fy) == 0x0000ff);
		assert(pixel(partial, output, fx + nw - 1, fy) == 0x0000ff);
		assert(pixel(partial, output, fx, fy + nh - 1) == 0x0000ff);
		assert(pixel(partial, output, fx + nw - 1, fy + nh - 1) == 0x0000ff);
		wlr_damage_ring_add_whole(&so->damage_ring);
		full = capture(so);
		assert(!memcmp(partial, full, (size_t)ow * oh * 4));
		free(partial); free(full);
	}
	wlr_scene_tree_set_rounded(content, NULL, 0, 0, 0, 0, false, (float[4]){0});
	wlr_scene_node_set_frame(&stroke->node, rounded ? 7 : 0, 0, true, false);
	pixels = capture(so);
	int zx = round((window->node.x - so->x) * scale), zy = round((window->node.y - so->y) * scale);
	assert(pixel(pixels, output, zx - 1, zy + nh / 2) == 0x0000ff);
	assert(pixel(pixels, output, zx + nw, zy + nh / 2) == 0x0000ff);
	free(pixels);
	/* A viewport-only native extent change must repaint sibling captions too. */
	struct wlr_scene_tree *caption_tree = wlr_scene_tree_create(window);
	assert(caption_tree);
	wlr_scene_node_set_position(&caption_tree->node, 0, -4);
	struct wlr_scene_rect *caption = wlr_scene_rect_create(caption_tree, 31, 4, (float[4]){1, 0, 0, 1});
	assert(caption);
	caption->node.frame_reference = window;
	caption->node.frame_client = (struct wlr_fbox){0, 4, 31, 23};
	wlr_scene_node_set_frame(&caption->node, 7, 0, false, true);
	wlr_scene_rect_set_size(stroke, 31, 27);
	wlr_scene_node_set_position(&stroke->node, 0, -4);
	stroke->node.frame_client = (struct wlr_fbox){0, 4, 31, 23};
	wlr_scene_node_set_frame(&stroke->node, 8, 1, true, false);
	wlr_scene_tree_set_rounded_frame(caption_tree, frame, content, 31, 23, 4, 8, 1, (float[4]){0, 1, 0, 1});
	pixels = capture(so);
	int top_x = round((window->node.x - so->x) * scale);
	int cap_height = round(4 * scale), top_y = round((window->node.y - so->y) * scale) - cap_height;
	int border = floor(scale), frame_height = nh + cap_height;
	for (int y = -border; y < ceil(7 * scale); y++) for (int x = -border; x < nw + border; x++) {
		if (x >= ceil(7 * scale) && x < floor(nw - 7 * scale)) continue;
		int inner = 0, outer = 0;
		for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 8; sx++) {
			double px = x + (sx + .5) / 8, py = y + (sy + .5) / 8;
			inner += inside(px, py, nw, frame_height, 7 * scale);
			outer += inside(px + border, py + border, nw + 2*border, frame_height + 2*border, 7*scale + border);
		}
		uint32_t c = pixel(pixels, output, top_x + x, top_y + y);
		bool match = false;
		for (int v = 16; v <= 240; v += 224) {
			int red = round((y < cap_height ? 255 : v) * inner / 64.0);
			int green = round((y < cap_height ? 0 : v) * inner / 64.0 + 255 * (outer - inner) / 64.0);
			int blue = round((y < cap_height ? 0 : v) * inner / 64.0 + 255 * (64 - outer) / 64.0);
			match |= abs((int)(c >> 16) - red) <= 4 && abs((int)((c >> 8) & 255) - green) <= 4 && abs((int)(c & 255) - blue) <= 4;
		}
		if (!match) {
			fprintf(stderr, "caption join scale=%g transform=%d pixel=%d,%d color=%06x inner=%d outer=%d\n",
				scale, transform, x, y, c, inner, outer);
			abort();
		}
	}
	free(pixels);
	struct wlr_fbox narrower = source;
	narrower.width -= 1;
	wlr_scene_buffer_set_source_box(client, &narrower);
	partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	assert(!memcmp(partial, full, (size_t)ow * oh * 4));
	free(partial); free(full);
	wlr_scene_buffer_set_source_box(client, &source);
	partial = capture(so);
	wlr_damage_ring_add_whole(&so->damage_ring);
	full = capture(so);
	assert(!memcmp(partial, full, (size_t)ow * oh * 4));
	free(partial);
	snapshot = wlr_scene_tree_snapshot(window, &scene->tree, output, scale);
	assert(snapshot);
	wlr_scene_node_set_render_suppressed(&window->node, true);
	retained = capture(so);
	assert(!memcmp(retained, full, (size_t)ow * oh * 4));
	free(retained); free(full);
	wlr_scene_node_destroy(&snapshot->node);
	wlr_scene_node_set_render_suppressed(&window->node, false);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(buffer);
	wlr_output_destroy(other);
	wlr_output_destroy(output);
}

/* Root and child native extents disagree: clipping remains a shared boundary. */
static void shared_clip(double scale, enum wl_output_transform transform, bool rounded) {
	int tw = ceil(180 * scale), th = ceil(140 * scale);
	int ow = transform & 1 ? th : tw, oh = transform & 1 ? tw : th;
	struct wlr_output *output = wlr_headless_add_output(backend, ow, oh);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, ow, oh, 60000);
	wlr_output_state_set_scale(&state, scale);
	wlr_output_state_set_transform(&state, transform);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	for (int correction = -1; correction <= 1; correction += 2) {
		struct wlr_scene *scene = wlr_scene_create();
		assert(scene);
		struct wlr_scene_rect *background = wlr_scene_rect_create(&scene->tree, 400, 400, (float[4]){0, 0, 1, 1});
		assert(background);
		wlr_scene_node_set_position(&background->node, -100, -100);
		struct wlr_scene_tree *window = wlr_scene_tree_create(&scene->tree);
		struct wlr_scene_tree *frame = wlr_scene_tree_create(window);
		struct wlr_scene_tree *content = wlr_scene_tree_create(window);
		content->node.projection_anchor = true;
		pixman_region32_t clip;
		pixman_region32_init_rect(&clip, 0, 0, 100, 40);
		wlr_scene_tree_set_clip_region(content, &clip);
		pixman_region32_fini(&clip);
		struct wlr_buffer *buffers[2];
		for (int i = 0; i < 2; i++) {
			double width = (i ? 20 : 100) * scale;
			int sign = i ? -correction : correction;
			int native_width = sign > 0 ? floor(width) + 1 : ceil(width) - 1;
			buffers[i] = wlr_allocator_create_buffer(allocator, native_width, round(40 * scale), format);
			assert(buffers[i]);
			paint(renderer, buffers[i], false);
			struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, buffers[i]);
			assert(client);
			wlr_scene_buffer_set_buffer_with_options(client, buffers[i],
				&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
			client->native_size = true;
			wlr_scene_buffer_set_dest_size(client, i ? 20 : 100, 40);
			wlr_scene_node_set_position(&client->node, i ? 90 : 0, 0);
		}
		/* Match SSD: outer root at client origin, caption, then button and text. */
		struct wlr_scene_tree *titlebar = wlr_scene_tree_create(window);
		titlebar->node.projection_anchor = true;
		struct wlr_scene_tree *caption = wlr_scene_tree_create(titlebar);
		wlr_scene_node_set_position(&caption->node, 0, -15);
		struct wlr_scene_rect *bar = wlr_scene_rect_create(caption, 100, 15, (float[4]){1, 0, 0, 1});
		bar->node.frame_reference = window;
		bar->node.frame_client = (struct wlr_fbox){0, 15, 100, 40};
		wlr_scene_node_set_frame(&bar->node, 0, 0, false, true);
		struct wlr_scene_tree *button = wlr_scene_tree_create(caption);
		wlr_scene_node_set_position(&button->node, 7, 0);
		assert(wlr_scene_rect_create(button, 13, 15, (float[4]){0, 1, 0, 1}));
		int glyph_size = round(8 * scale), stroke_size = fmax(1, round(scale));
		struct wlr_buffer *glyph = wlr_allocator_create_buffer(allocator, glyph_size, glyph_size, format);
		assert(glyph);
		paint_point = paint_timeline ? paint_point + 1 : 0;
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, glyph,
			&(struct wlr_buffer_pass_options){.signal_timeline = paint_timeline, .signal_point = paint_point});
		assert(pass);
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, glyph_size, glyph_size}, .color = {0, 0, 0, 0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
		/* A transparent T glyph, not a solid buffer bounding box. */
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, glyph_size, 2 * stroke_size}, .color = {1, 1, 1, 1}});
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {glyph_size / 2, 2 * stroke_size, stroke_size, glyph_size - 2 * stroke_size}, .color = {1, 1, 1, 1}});
		assert(wlr_render_pass_submit(pass));
		struct wlr_scene_buffer *icon = wlr_scene_buffer_create(button, NULL);
		struct wlr_scene_buffer *text = wlr_scene_buffer_create(caption, NULL);
		assert(icon && text);
		wlr_scene_buffer_set_buffer_with_options(icon, glyph,
			&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
		wlr_scene_buffer_set_buffer_with_options(text, glyph,
			&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = paint_timeline, .wait_point = paint_point});
		wlr_scene_buffer_set_dest_size(icon, 8, 8);
		wlr_scene_buffer_set_dest_size(text, 8, 8);
		wlr_scene_node_set_position(&icon->node, 3, 3);
		wlr_scene_node_set_position(&text->node, 31, 3);
		if (rounded) wlr_scene_tree_set_rounded(content, frame, 100, 40, 8, 1, true, (float[4]){0, 1, 0, 1});
		struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
		assert(so);
		wlr_scene_output_set_position(so, -30, -20);
		int crop_width = round(100 * scale) + 5, crop_height = ceil(15 * scale) + 4;
		uint32_t *decoration = calloc((size_t)crop_width * crop_height, 4);
		assert(decoration);
		const double positions[][2] = {{-10, 20}, {-9, 20}, {-10, 21}, {-9, 21}, {-8.625, 22.375}, {-7.125, 23.875}};
		for (size_t phase = 0; phase < sizeof(positions) / sizeof(positions[0]); phase++) {
			double x = positions[phase][0], y = positions[phase][1];
			wlr_scene_node_set_position(&window->node, x, y);
			uint32_t *partial = capture(so);
			int root_x = round((x - so->x) * scale), root_y = round((y - so->y) * scale);
			/* Nonzero native-reference width correction must survive the SSD anchor. */
			int caption_right = root_x + round(100 * scale) + correction;
			if (pixel(partial, output, caption_right - 1, root_y - 2) != 0xff0000) {
				fprintf(stderr, "caption correction scale=%g transform=%d rounded=%d correction=%d phase=%zu color=%06x\n",
					scale, transform, rounded, correction, phase, pixel(partial, output, caption_right - 1, root_y - 2));
				abort();
			}
			assert(pixel(partial, output, caption_right, root_y - 2) == 0x0000ff);
			assert(pixel(partial, output, root_x + round(8 * scale), root_y + round(-14 * scale)) == 0x00ff00);
			assert(pixel(partial, output, root_x + round(34 * scale), root_y + round(-12 * scale)) & 0x00ffff);
			/* Compare the whole decoration, aligned only by window-root pixel origin. */
			for (int dy = 0; dy < crop_height; dy++) for (int dx = 0; dx < crop_width; dx++) {
				uint32_t color = pixel(partial, output, root_x + dx - 2, root_y + dy - crop_height);
				if (!phase) decoration[dy * crop_width + dx] = color;
				else if (decoration[dy * crop_width + dx] != color) {
					fprintf(stderr, "SSD crop scale=%g transform=%d rounded=%d correction=%d phase=%zu pixel=%d,%d expected=%06x actual=%06x\n",
						scale, transform, rounded, correction, phase, dx, dy, decoration[dy * crop_width + dx], color);
					abort();
				}
			}
			int right = root_x + round(100 * scale) + (rounded ? correction : 0);
			int cy = root_y + round(20 * scale);
			assert(pixel(partial, output, right, cy) == 0x0000ff);
			uint32_t inside = pixel(partial, output, right - 1, cy);
			if (inside != 0x101010 && inside != 0xf0f0f0) {
				fprintf(stderr, "shared clip scale=%g transform=%d rounded=%d correction=%d phase=%zu right=%d inside=%06x\n", scale, transform, rounded, correction, phase, right, inside);
				abort();
			}
			wlr_damage_ring_add_whole(&so->damage_ring);
			uint32_t *full = capture(so);
			if (memcmp(partial, full, (size_t)ow * oh * 4)) {
				for (int i = 0; i < ow * oh; i++) if (partial[i] != full[i]) {
					fprintf(stderr, "SSD repaint scale=%g transform=%d rounded=%d correction=%d phase=%zu pixel=%d,%d partial=%08x full=%08x\n",
						scale, transform, rounded, correction, phase, i % ow, i / ow, partial[i], full[i]);
					break;
				}
				abort();
			}
			free(partial); free(full);
		}
		wlr_scene_node_destroy(&scene->tree.node);
		for (int i = 0; i < 2; i++) wlr_buffer_drop(buffers[i]);
		wlr_buffer_drop(glyph);
		free(decoration);
	}
	wlr_output_destroy(output);
}

static void submission_boundary(void) {
	uint32_t white = 0xffffffff;
	struct wlr_texture *texture = wlr_texture_from_pixels(renderer, DRM_FORMAT_ARGB8888, 4, 1, 1, &white);
	assert(texture);
	const struct wlr_drm_format *native = wlr_drm_format_set_get(wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(native);
	uint64_t linear = DRM_FORMAT_MOD_LINEAR;
	struct wlr_drm_format linear_format = {.format = DRM_FORMAT_ARGB8888, .len = 1, .capacity = 1, .modifiers = &linear};
	for (int mode = 0; mode < 2; mode++) {
		struct wlr_buffer *target = wlr_allocator_create_buffer(allocator, 8, 8, mode ? &linear_format : native);
		assert(target);
		if (mode) assert(!amd_dcc(target));
		for (int marked = 0; marked < 2; marked++) {
			size_t flushes = 0;
			struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, target, NULL);
			assert(pass);
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.color = {0, 0, 1, 1}});
			wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
				.texture = texture, .dst_box = {0, 0, 8, 8},
				.private_corner_flushes = marked ? &flushes : NULL});
			assert(wlr_render_pass_submit(pass));
			assert(flushes == (size_t)(marked && wlr_renderer_is_gles2(renderer) && amd_dcc(target)));
		}
		wlr_buffer_drop(target);
	}
	wlr_texture_destroy(texture);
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

int main(void) {
	precise_geometry();
	/* One renderer, like a compositor: reconfigure outputs, not EGL contexts. */
	display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	renderer = getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	printf("fractional renderer timeline=%d\n", renderer->features.timeline);
	fflush(stdout);
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	if (renderer->features.timeline) {
		paint_timeline = wlr_drm_syncobj_timeline_create(wlr_renderer_get_drm_fd(renderer));
		assert(paint_timeline);
	}
	submission_boundary();
	const double scales[] = {.75, 1, 1.25, 1.5, 1.75, 1.99, 2, 2.25};
	for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
		for (int transform = 0; transform < 8; transform++) for (int rounded = 0; rounded < 2; rounded++) {
			shared_clip(scales[i], transform, rounded);
			check(scales[i], transform, rounded);
		}
	}
	printf("cached-corner asynchronous flushes=%zu captures=%zu (max 1 per group/pass; linear/unrelated=0)\n", corner_flushes, captures);
	wlr_drm_syncobj_timeline_unref(paint_timeline);
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	puts("fractional scene: float/input/native viewport/transforms/rings/joins/damage/snapshots OK");
	return 0;
}
