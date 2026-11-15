/* Private overview image regression: isolated headless outputs, no client IPC. */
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
#include <wlr/render/interface.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/transform.h>
#include "render/wlr_renderer.h"
#include "render/gles2.h"
#include "render/egl.h"

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;

static uint32_t *read_buffer(struct wlr_buffer *target) {
	uint32_t *pixels = calloc((size_t)target->width * target->height, 4);
	assert(pixels);
	if (wlr_renderer_is_gles2(renderer)) {
		/* Read the original FBO, not a second imported DMA-BUF view. */
		struct wlr_gles2_renderer *gles = gles2_get_renderer(renderer);
		struct wlr_egl_context previous;
		assert(wlr_egl_make_current(gles->egl, &previous));
		struct wlr_gles2_buffer *buffer = gles2_buffer_get_or_create(gles, target);
		assert(buffer);
		GLuint fbo = gles2_buffer_get_fbo(buffer);
		assert(fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glFinish();
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, target->width, target->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		assert(glGetError() == GL_NO_ERROR);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		wlr_egl_restore_context(&previous);
		for (int i = 0; i < target->width * target->height; i++) {
			uint32_t p = pixels[i];
			pixels[i] = (p & 0xff00ff00) | (p & 255) << 16 | (p >> 16 & 255);
		}
	} else {
		struct wlr_texture *texture = wlr_texture_from_buffer(renderer, target);
		assert(texture && wlr_texture_read_pixels(texture,
			&(struct wlr_texture_read_pixels_options){.data = pixels,
				.format = DRM_FORMAT_ARGB8888, .stride = target->width * 4}));
		wlr_texture_destroy(texture);
	}
	return pixels;
}

static uint32_t *capture(struct wlr_scene_output *so) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_damage_ring_add_whole(&so->damage_ring);
	assert(wlr_scene_output_build_state(so, &state, NULL) && state.buffer);
	uint32_t *pixels = read_buffer(state.buffer);
	if (so->in_timeline) {
		assert(wlr_drm_syncobj_timeline_signal(state.signal_timeline, state.signal_point));
		wlr_drm_syncobj_timeline_unref(state.wait_timeline);
		wlr_drm_syncobj_timeline_unref(state.signal_timeline);
		state.wait_timeline = state.signal_timeline = NULL;
		state.committed &= ~(WLR_OUTPUT_STATE_WAIT_TIMELINE | WLR_OUTPUT_STATE_SIGNAL_TIMELINE);
	}
	assert(wlr_output_commit_state(so->output, &state));
	wlr_output_state_finish(&state);
	return pixels;
}

static struct wlr_output *output_create(float scale, enum wl_output_transform transform) {
	int tw = round(128 * scale), th = round(96 * scale);
	int w = transform & 1 ? th : tw, h = transform & 1 ? tw : th;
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

static uint32_t pixel(uint32_t *pixels, struct wlr_output *output, int x, int y) {
	int w, h;
	wlr_output_transformed_resolution(output, &w, &h);
	struct wlr_box box = {x, y, 1, 1};
	wlr_box_transform(&box, &box, wlr_output_transform_invert(output->transform), w, h);
	assert(box.x >= 0 && box.y >= 0 && box.x < output->width && box.y < output->height);
	return pixels[box.y * output->width + box.x];
}

struct destruction {
	struct wl_listener listener;
	int count;
};

static void destroyed(struct wl_listener *listener, void *data) {
	struct destruction *watch = wl_container_of(listener, watch, listener);
	watch->count++;
	wl_list_remove(&watch->listener.link);
}

static void shared_image(float scale, enum wl_output_transform transform) {
	struct wlr_output *output = output_create(scale, transform);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	assert(wlr_scene_rect_create(&scene->tree, 256, 256, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_tree *live = wlr_scene_tree_create(&scene->tree);
	assert(live);
	assert(wlr_scene_rect_create(live, 32, 24, (float[4]){1, 0, 0, 1}));
	struct wlr_scene_rect *right = wlr_scene_rect_create(live, 16, 24, (float[4]){0, 1, 0, 1});
	assert(right);
	wlr_scene_node_set_position(&right->node, 16, 0);
	wlr_scene_node_set_position(&live->node, -7.625, 19.375);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	wlr_scene_output_set_position(so, -30, 7);
	uint32_t *before = capture(so);
	assert(wlr_scene_output_snapshot_supported(output));
	struct wlr_scene_snapshot_image image;
	assert(wlr_scene_tree_snapshot_image(live, output, scale, &image));
	assert(!live->node.render_suppressed && live->node.enabled);
	int left = round((floor(live->node.x) - so->x) * scale);
	int top = round((floor(live->node.y) - so->y) * scale);
	int width = round((ceil(live->node.x + 32) - so->x) * scale) - left;
	int height = round((ceil(live->node.y + 24) - so->y) * scale) - top;
	assert(image.buffer->width == width && image.buffer->height == height);
	assert(fabs(image.box.x - (so->x + left / (double)scale)) < 1e-6);
	assert(fabs(image.box.y - (so->y + top / (double)scale)) < 1e-6);
	assert(fabs(image.box.width * scale - width) < 1e-4);
	assert(fabs(image.box.height * scale - height) < 1e-4);
	uint32_t *sample = read_buffer(image.buffer);
	assert(sample[(height / 2) * width + width / 4] == 0xffff0000);
	assert(sample[(height / 2) * width + 3 * width / 4] == 0xff00ff00);
	free(sample);
	uint32_t *after = capture(so);
	size_t bytes = (size_t)output->width * output->height * 4;
	assert(!memcmp(before, after, bytes));
	free(after);

	struct wlr_scene_tree *parents[2] = {
		wlr_scene_tree_create(&scene->tree), wlr_scene_tree_create(&scene->tree)};
	assert(parents[0] && parents[1]);
	wlr_scene_node_set_position(&parents[0]->node, .375, -.625);
	wlr_scene_node_set_position(&parents[1]->node, -1.125, 2.375);
	struct wlr_scene_buffer *proxies[2];
	for (int i = 0; i < 2; i++) {
		proxies[i] = wlr_scene_snapshot_image_present(&image, parents[i], output);
		assert(proxies[i] && proxies[i]->buffer == image.buffer);
		assert(proxies[i]->dst_width == image.box.width && proxies[i]->dst_height == image.box.height);
		double x, y;
		wlr_scene_node_coords_f(&proxies[i]->node, &x, &y);
		assert(fabs(x - image.box.x) < 1e-6 && fabs(y - image.box.y) < 1e-6);
		assert(!wlr_scene_node_at(&parents[i]->node, x + 8, y + 8, NULL, NULL));
	}
	assert(proxies[0]->buffer == proxies[1]->buffer);
	wlr_scene_node_set_enabled(&parents[1]->node, false);
	struct destruction watch = {.listener.notify = destroyed};
	wl_signal_add(&image.buffer->events.destroy, &watch.listener);
	wlr_scene_snapshot_image_finish(&image);
	assert(!image.buffer && !image.timeline && !image.renderer && !image.scale && !image.opaque);
	wlr_scene_snapshot_image_finish(&image);
	assert(!watch.count);
	assert(!wlr_scene_snapshot_image_present(&image, parents[0], output));
	/* Suppressed sources remain capturable; capture never unsuppresses them. */
	wlr_scene_node_set_render_suppressed(&live->node, true);
	assert(wlr_scene_tree_snapshot_image(live, output, scale, &image));
	assert(live->node.render_suppressed && !image.opaque);
	struct destruction image_watch = {.listener.notify = destroyed};
	wl_signal_add(&image.buffer->events.destroy, &image_watch.listener);
	struct wlr_scene_buffer *temporary = wlr_scene_snapshot_image_present(&image, parents[0], output);
	assert(temporary);
	wlr_scene_node_destroy(&temporary->node);
	assert(!image_watch.count);
	/* Reverse ownership order: destroying presentations leaves the image usable. */
	sample = read_buffer(image.buffer);
	assert(sample[(height / 2) * width + width / 4] == 0xffff0000);
	free(sample);
	wlr_scene_snapshot_image_finish(&image);
	assert(image_watch.count == 1);
	after = capture(so);
	assert(!memcmp(before, after, bytes));
	free(after);
	wlr_scene_node_destroy(&proxies[0]->node);
	assert(!watch.count);
	wlr_scene_node_destroy(&live->node);
	wlr_scene_node_set_enabled(&parents[1]->node, true);
	after = capture(so);
	assert(!memcmp(before, after, bytes));
	free(after);
	wlr_scene_node_destroy(&proxies[1]->node);
	assert(watch.count == 1);
	after = capture(so);
	assert(pixel(after, output, round(30 * scale), round(24 * scale)) == 0xff0000ff);
	free(after); free(before);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

static bool inside(double x, double y, double w, double h, double radius) {
	if (x < 0 || y < 0 || x >= w || y >= h) return false;
	double dx = fmax(fmax(radius - x, x - w + radius), 0);
	double dy = fmax(fmax(radius - y, y - h + radius), 0);
	return dx * dx + dy * dy <= radius * radius;
}

static void rounded_card(float scale, enum wl_output_transform transform) {
	struct wlr_output *output = output_create(scale, transform);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	assert(wlr_scene_rect_create(&scene->tree, 128, 96, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	struct wlr_scene_tree *source = wlr_scene_tree_create(&scene->tree);
	assert(so && source);
	assert(wlr_scene_rect_create(source, 64, 48, (float[4]){1, 0, 0, 1}));
	wlr_scene_node_set_enabled(&source->node, false);
	struct wlr_scene_snapshot_image image;
	assert(wlr_scene_tree_snapshot_image(source, output, scale, &image));
	struct wlr_scene_tree *card = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(&scene->tree);
	assert(card && frame);
	wlr_scene_node_set_position(&card->node, 20.375, 18.625);
	wlr_scene_node_set_position(&frame->node, 20.375, 18.625);
	struct wlr_scene_rect *fill = wlr_scene_rect_create(card, 32, 24, (float[4]){0, 1, 0, 1});
	assert(fill);
	struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&image, card, output);
	assert(proxy);
	wlr_scene_node_set_position(&proxy->node, 0, 0);
	wlr_scene_buffer_set_dest_size(proxy, 32, 24);
	wlr_scene_buffer_set_filter_mode(proxy, WLR_SCALE_FILTER_BILINEAR);
	wlr_scene_snapshot_image_finish(&image);
	wlr_scene_tree_set_rounded(card, frame, 32, 24, 8, 0, true, (float[4]){0, 1, 0, 1});
	uint32_t *pixels = capture(so);
	int ox = round(card->node.x * scale), oy = round(card->node.y * scale);
	int w = round(32 * scale), h = round(24 * scale), partial = 0;
	for (int y = -1; y <= h; y++) for (int x = -1; x <= w; x++) {
		int coverage = 0;
		for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 8; sx++)
			coverage += inside(x + (sx + .5) / 8, y + (sy + .5) / 8, w, h, 8 * scale);
		uint32_t p = pixel(pixels, output, ox + x, oy + y);
		assert(abs((int)(p >> 24) - 255) <= 1);
		assert(abs((int)((p >> 16) & 255) - (int)round(255 * coverage / 64.0)) <= 4);
		assert(((p >> 8) & 255) <= 4);
		assert(abs((int)(p & 255) - (int)round(255 * (64 - coverage) / 64.0)) <= 4);
		partial += coverage > 0 && coverage < 64;
	}
	assert(partial > 0);
	if (renderer->features.rounded_texture) {
		wlr_scene_tree_set_rounded(card, NULL, 0, 0, 0, 0, true, (float[4]){0});
		wlr_scene_node_set_enabled(&fill->node, false);
		wlr_scene_buffer_set_corner_radius(proxy, 8);
		uint32_t *direct = capture(so);
		assert(so->rounded_stats.passes == 0);
		for (int i = 0; i < output->width * output->height; i++) {
			for (int shift = 0; shift < 32; shift += 8) {
				assert(abs((int)((pixels[i] >> shift) & 255) -
					(int)((direct[i] >> shift) & 255)) <= 4);
			}
		}
		free(direct);
	}
	free(pixels);
	/* Rounded presentation must also survive being captured for another proxy. */
	assert(wlr_scene_tree_snapshot_image(card, output, scale, &image));
	assert(!image.opaque);
	struct wlr_scene_buffer *retained = wlr_scene_snapshot_image_present(&image, &scene->tree, output);
	assert(retained);
	wlr_scene_snapshot_image_finish(&image);
	wlr_scene_node_set_enabled(&card->node, false);
	pixels = capture(so);
	assert(pixel(pixels, output, ox + w / 2, oy + h / 2) == 0xffff0000);
	assert(pixel(pixels, output, ox, oy) == 0xff0000ff);
	free(pixels);
	wlr_scene_tree_set_rounded(card, NULL, 0, 0, 0, 0, true, (float[4]){0});
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

/* Flattening backgrounds must copy the captured device pixels, not blur them. */
static void native_copy(float scale) {
	struct wlr_output *output = output_create(scale, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_scene *scene = wlr_scene_create();
	struct wlr_scene_tree *source = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *copy = wlr_scene_tree_create(&scene->tree);
	assert(source && copy);
	assert(wlr_scene_rect_create(source, 64, 48, (float[4]){0, 0, 1, 1}));
	for (int y = 0; y < 24; y++) for (int x = 0; x < 32; x++) {
		float v = (x + y) % 2 ? 1 : 0;
		struct wlr_scene_rect *dot = wlr_scene_rect_create(source, 1, 1, (float[4]){v, 1 - v, 0, 1});
		assert(dot);
		wlr_scene_node_set_position(&dot->node, x + .375, y + .625);
	}
	struct wlr_scene_snapshot_image original, flattened;
	assert(wlr_scene_tree_snapshot_image(source, output, scale, &original));
	struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&original, copy, output);
	assert(proxy);
	proxy->native_size = false;
	assert(wlr_scene_tree_snapshot_image(copy, output, scale, &flattened));
	assert(original.buffer->width == flattened.buffer->width &&
		original.buffer->height == flattened.buffer->height);
	uint32_t *before = read_buffer(original.buffer), *after = read_buffer(flattened.buffer);
	assert(!memcmp(before, after, (size_t)original.buffer->width * original.buffer->height * 4));
	free(before); free(after);
	wlr_scene_snapshot_image_finish(&original);
	wlr_scene_snapshot_image_finish(&flattened);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

static void downsample_and_crop(void) {
	struct wlr_output *output = output_create(1, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_tree *source = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *scratch = wlr_scene_tree_create(&scene->tree);
	assert(source && scratch);
	wlr_scene_node_set_enabled(&source->node, false);
	wlr_scene_node_set_enabled(&scratch->node, false);
	for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) {
		float v = (x + y) % 2 ? 1 : 0;
		struct wlr_scene_rect *dot = wlr_scene_rect_create(source, 1, 1, (float[4]){v, v, v, 1});
		assert(dot);
		wlr_scene_node_set_position(&dot->node, x, y);
	}
	struct wlr_scene_snapshot_image image;
	assert(wlr_scene_tree_snapshot_image(source, output, 1, &image));
	for (int pass = 0; pass < 4; pass++) {
		struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&image, scratch, output);
		assert(proxy);
		/* Logical bounds, not native-window padding. */
		proxy->native_size = false;
		wlr_scene_buffer_set_filter_mode(proxy, WLR_SCALE_FILTER_BILINEAR);
		struct wlr_scene_snapshot_image next;
		float scale = image.scale / 2;
		assert(wlr_scene_tree_snapshot_image(scratch, output, scale, &next));
		assert(next.buffer->width == (64 >> (pass + 1)));
		assert(next.buffer->height == (48 >> (pass + 1)));
		assert(next.box.x == 0 && next.box.y == 0 && next.box.width == 64 && next.box.height == 48);
		uint32_t *pixels = read_buffer(next.buffer);
		for (int i = 0; i < next.buffer->width * next.buffer->height; i++) {
			assert((pixels[i] >> 24) == 255);
			for (int channel = 0; channel < 3; channel++)
				assert(abs((int)((pixels[i] >> (8 * channel)) & 255) - 128) <= 2);
		}
		free(pixels);
		wlr_scene_node_destroy(&proxy->node);
		wlr_scene_snapshot_image_finish(&image);
		image = next;
	}
	assert(wlr_scene_rect_create(&scene->tree, 128, 96, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_tree *stage = wlr_scene_tree_create(&scene->tree);
	assert(stage);
	wlr_scene_node_set_position(&stage->node, 20, 20);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, 32, 24);
	wlr_scene_tree_set_clip_region(stage, &clip);
	pixman_region32_fini(&clip);
	struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&image, stage, output);
	assert(proxy);
	wlr_scene_node_set_position(&proxy->node, -8, -6);
	wlr_scene_buffer_set_filter_mode(proxy, WLR_SCALE_FILTER_BILINEAR);
	wlr_scene_snapshot_image_finish(&image);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(so);
	uint32_t *pixels = capture(so);
	for (int y = 0; y < output->height; y++) for (int x = 0; x < output->width; x++) {
		uint32_t p = pixels[y * output->width + x];
		if (x >= 20 && x < 52 && y >= 20 && y < 44) {
			for (int channel = 0; channel < 3; channel++)
				assert(abs((int)((p >> (8 * channel)) & 255) - 128) <= 2);
		} else assert(p == 0xff0000ff);
	}
	free(pixels);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

static const struct wlr_drm_format_set *unsupported_formats(struct wlr_renderer *unused) {
	static const struct wlr_drm_format_set empty;
	return &empty;
}

static const struct wlr_drm_format_set *unsupported_textures(struct wlr_renderer *unused, uint32_t caps) {
	return unsupported_formats(unused);
}

static void rejection_and_budget(void) {
	struct wlr_output *output = output_create(1, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&scene->tree, 32, 24, (float[4]){1, 0, 0, 1});
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(rect && so);
	uint32_t *before = capture(so);
	struct wlr_scene_snapshot_image image;
	/* A renderer advertising no ARGB8888 must fail before any pass/allocation. */
	const struct wlr_renderer_impl unsupported_impl = {
		.get_render_formats = unsupported_formats, .get_texture_formats = unsupported_textures};
	struct wlr_renderer unsupported = {.impl = &unsupported_impl};
	output->renderer = &unsupported;
	assert(!wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
	assert(!image.buffer && !image.timeline && !scene->tree.node.render_suppressed);
	output->renderer = renderer;
	const float invalid[] = {0, -1, NAN, INFINITY};
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		assert(!wlr_scene_tree_snapshot_image(&scene->tree, output, invalid[i], &image));
		assert(!image.buffer);
	}
	wlr_scene_rect_set_size(rect, 4097, 1);
	assert(!wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
	/* Limit device allocation, not the original wallpaper's logical dimensions. */
	wlr_scene_rect_set_size(rect, 8192, 4096);
	assert(wlr_scene_tree_snapshot_image(&scene->tree, output, .125, &image));
	assert(image.buffer->width == 1024 && image.buffer->height == 512);
	assert(image.box.width == 8192 && image.box.height == 4096);
	uint32_t *scaled = read_buffer(image.buffer);
	assert(scaled[256 * 1024 + 512] == 0xffff0000);
	free(scaled);
	wlr_scene_snapshot_image_finish(&image);
	wlr_scene_rect_set_size(rect, 32, 24);
	uint32_t *after = capture(so);
	assert(!memcmp(before, after, (size_t)output->width * output->height * 4));
	free(before); free(after);
	/* Pixman reaches the global 128 MiB cap without GPU-memory pressure. */
	if (wlr_renderer_is_pixman(renderer)) {
		wlr_scene_rect_set_size(rect, 4096, 4096);
		struct wlr_scene_snapshot_image held[2];
		for (int i = 0; i < 2; i++) assert(wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &held[i]));
		assert(!wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
		struct wlr_scene_tree *proxy_tree = wlr_scene_tree_create(&scene->tree);
		assert(proxy_tree);
		struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&held[0], proxy_tree, output);
		assert(proxy);
		wlr_scene_snapshot_image_finish(&held[0]);
		/* Finishing the handle cannot release budget while its proxy owns pixels. */
		assert(!wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
		wlr_scene_node_destroy(&proxy_tree->node);
		assert(wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
		wlr_scene_snapshot_image_finish(&image);
		wlr_scene_snapshot_image_finish(&held[1]);
		wlr_scene_rect_set_size(rect, 32, 24);
		assert(wlr_scene_tree_snapshot_image(&scene->tree, output, 1, &image));
		wlr_scene_snapshot_image_finish(&image);
	}
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

/* Repeating a settled shape must not damage the scene every frame. */
static void rounded_noop(void) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(&scene->tree);
	assert(tree && frame);
	float color[4] = { 1, 0, 0, 1 };
	wlr_scene_tree_set_rounded(tree, frame, 120, 80, 12, 2, true, color);
	uint64_t tree_revision = tree->node.visual_revision;
	uint64_t frame_revision = frame->node.visual_revision;
	wlr_scene_tree_set_rounded(tree, frame, 120, 80, 12, 2, true, color);
	assert(tree->node.visual_revision == tree_revision);
	assert(frame->node.visual_revision == frame_revision);
	/* A changed shape still damages and keeps the group. */
	wlr_scene_tree_set_rounded(tree, frame, 121, 80, 12, 2, true, color);
	assert(tree->node.visual_revision > tree_revision);
	/* Square cards (radius 0) disable the group; repeating that is a no-op. */
	wlr_scene_tree_set_rounded(tree, NULL, 0, 0, 0, 0, true, color);
	tree_revision = tree->node.visual_revision;
	wlr_scene_tree_set_rounded(tree, NULL, 0, 0, 0, 0, true, color);
	assert(tree->node.visual_revision == tree_revision);
	wlr_scene_node_destroy(&scene->tree.node);
}

static struct wlr_scene_buffer *opaque_source(struct wlr_scene_tree *tree, uint32_t format) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_render_formats(renderer);
	const struct wlr_drm_format *drm = wlr_drm_format_set_get(formats, format);
	assert(drm);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, 16, 24, drm);
	assert(buffer);
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
	assert(pass);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, 16, 24}, .color = {1, 0, 0, 1},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	assert(wlr_render_pass_submit(pass));
	uint32_t *pixels = read_buffer(buffer);
	free(pixels);
	struct wlr_scene_buffer *source = wlr_scene_buffer_create(tree, buffer);
	wlr_buffer_drop(buffer);
	assert(source);
	return source;
}

static void opacity_coverage(float scale) {
	struct wlr_output *output = output_create(scale, WL_OUTPUT_TRANSFORM_NORMAL);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_output *so = wlr_scene_output_create(scene, output);
	assert(wlr_scene_rect_create(&scene->tree, 128, 96, (float[4]){0, 0, 1, 1}));
	struct wlr_scene_tree *source = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *stage = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *source_frame = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_tree *stage_frame = wlr_scene_tree_create(&scene->tree);
	assert(so && source && stage && source_frame && stage_frame);
	/* Two leaves are needed to cover the image; neither covers it alone. */
	struct wlr_scene_buffer *left = opaque_source(source, DRM_FORMAT_XRGB8888);
	struct wlr_scene_buffer *right = opaque_source(source, DRM_FORMAT_XRGB8888);
	wlr_scene_node_set_position(&right->node, 16, 0);
	for (int mode = 0; mode < 9; mode++) {
		pixman_region32_t clip;
		pixman_region32_init_rect(&clip, 0, 0, 31, 24);
		if (mode == 1) wlr_scene_node_set_position(&right->node, 17, 0); // hole
		if (mode == 2) wlr_scene_tree_set_clip_region(source, &clip);
		if (mode == 3) wlr_scene_tree_set_rounded(source, source_frame, 32, 24, 6, 0, true, (float[4]){0});
		if (mode == 4) wlr_scene_buffer_set_opacity(right, .5);
		if (mode == 5) wlr_scene_node_set_render_suppressed(&right->node, true);
		if (mode == 6) left->native_size = true;
		if (mode == 7) {
			struct wlr_scene_buffer *argb = opaque_source(source, DRM_FORMAT_ARGB8888);
			wlr_scene_buffer_set_buffer(left, argb->buffer);
			wlr_scene_node_destroy(&argb->node);
			assert(!left->buffer_is_opaque);
		}
		if (mode == 8) {
			pixman_region32_t partial;
			pixman_region32_init_rect(&partial, 1, 0, 15, 24);
			wlr_scene_buffer_set_opaque_region(left, &partial);
			pixman_region32_fini(&partial);
		}
		struct wlr_scene_snapshot_image image;
		assert(wlr_scene_tree_snapshot_image(source, output, scale, &image));
		assert(image.opaque == (mode == 0));
		uint32_t *pixels = read_buffer(image.buffer);
		if (image.opaque) for (int i = 0; i < image.buffer->width * image.buffer->height; i++)
			assert(pixels[i] >> 24 == 255);
		free(pixels);
		struct wlr_scene_buffer *proxy = wlr_scene_snapshot_image_present(&image, stage, output);
		assert(proxy && proxy->buffer_is_opaque == image.opaque);
		wlr_scene_node_set_position(&proxy->node, 0, 0);
		wlr_scene_buffer_set_dest_size(proxy, 24, 18);
		wlr_scene_buffer_set_filter_mode(proxy, WLR_SCALE_FILTER_BILINEAR);
		wlr_scene_buffer_set_opacity(proxy, mode == 4 ? .5 : 1);
		wlr_scene_tree_set_rounded(stage, stage_frame, 24, 18, 5, 0, true, (float[4]){0});
		wlr_scene_node_set_position(&stage->node, 20.375, 18.625);
		wlr_scene_node_set_position(&stage_frame->node, 20.375, 18.625);
		/* Compare optimized metadata/visibility against forced blending. */
		uint32_t *optimized = capture(so);
		proxy->buffer_is_opaque = false;
		scene->calculate_visibility = false;
		uint32_t *blended = capture(so);
		assert(!memcmp(optimized, blended, (size_t)output->width * output->height * 4));
		free(optimized); free(blended);
		scene->calculate_visibility = true;
		if (mode == 0) {
			proxy->buffer_is_opaque = true;
			/* Replacing a private opaque snapshot must drop its provenance. */
			wlr_scene_buffer_set_buffer(proxy, image.buffer);
			assert(!proxy->buffer_is_opaque);
		}
		wlr_scene_node_destroy(&proxy->node);
		wlr_scene_snapshot_image_finish(&image);
		wlr_scene_node_set_position(&right->node, 16, 0);
		wlr_scene_tree_set_clip_region(source, NULL);
		wlr_scene_tree_set_rounded(source, NULL, 0, 0, 0, 0, true, (float[4]){0});
		wlr_scene_buffer_set_opacity(right, 1);
		wlr_scene_node_set_render_suppressed(&right->node, false);
		left->native_size = false;
		pixman_region32_fini(&clip);
	}
	wlr_scene_tree_set_rounded(stage, NULL, 0, 0, 0, 0, true, (float[4]){0});
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_output_destroy(output);
}

int main(void) {
	struct wl_display *display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	renderer = getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	assert(wlr_renderer_is_pixman(renderer) || wlr_renderer_is_gles2(renderer));
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	const float scales[] = {.5, 1, 1.25, 1.75, 2};
	for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
		for (int transform = 0; transform < 8; transform++) shared_image(scales[i], transform);
	}
	const float card_scales[] = {1, 1.25, 1.75, 2};
	for (size_t i = 0; i < sizeof(card_scales) / sizeof(card_scales[0]); i++) {
		for (int transform = 0; transform < 8; transform++) rounded_card(card_scales[i], transform);
	}
	for (size_t i = 0; i < sizeof(card_scales) / sizeof(card_scales[0]); i++) {
		opacity_coverage(card_scales[i]);
		native_copy(card_scales[i]);
	}
	rejection_and_budget();
	downsample_and_crop();
	rounded_noop();
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	puts("overview proxy: shared pixels/ownership/fractional bounds/transforms/suppression/rounded cards/downsample+crop/rounded no-op/format rejection/budget OK");
	return 0;
}
