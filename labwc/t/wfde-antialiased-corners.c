/* Isolated renderer/reference check; no compositor session or client needed. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <wayland-server-core.h>
#include <drm_fourcc.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/gles2.h>
#include <wlr/render/vulkan.h>
#include <wlr/render/pass.h>
#include <wlr/render/drm_format_set.h>
#include "render/wlr_renderer.h"
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/transform.h>

static bool inside(double x, double y, double w, double h, double r)
{
	if (x < 0 || y < 0 || x >= w || y >= h) return false;
	r = fmin(r, fmin(w / 2, h / 2));
	double dx = x < r ? r - x : x > w - r ? x - w + r : 0;
	double dy = y < r ? r - y : y > h - r ? y - h + r : 0;
	return dx * dx + dy * dy <= r * r;
}

static bool corner_axis(int pixel, double origin, double length, double scale)
{
	int start = round(origin * scale), size = round(length * scale), b = floor(2 * scale);
	double radius = 10 * scale;
	return (pixel >= start - b && pixel < ceil(start + radius)) ||
		(pixel >= floor(start + size - radius) && pixel < start + size + b);
}

static void linearize(double color[4])
{
	for (int k = 0; k < 3; k++) color[k] = color[3] ? pow(color[k] / color[3], 2.2) * color[3] : 0;
}

static void over(double dst[4], const double src[4])
{
	for (int k = 0; k < 4; k++) dst[k] = src[k] + dst[k] * (1 - src[3]);
}

static uint32_t *capture(struct wlr_scene_output *output, int width, int height)
{
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(output, &state, NULL));
	assert(state.buffer);
	struct wlr_texture *texture = wlr_texture_from_buffer(output->output->renderer, state.buffer);
	assert(texture);
	uint32_t *pixels = calloc(width * height, 4);
	assert(pixels);
	assert(wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options) {
		.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = width * 4,
	}));
	wlr_texture_destroy(texture);
	assert(wlr_output_commit_state(output->output, &state));
	wlr_output_state_finish(&state);
	return pixels;
}

static void image(const char *directory, float scale, uint32_t *pixels, int width, int height)
{
	if (!directory) return;
	char path[512];
	snprintf(path, sizeof(path), "%s/corners-%.2f.ppm", directory, scale);
	FILE *file = fopen(path, "wb");
	assert(file);
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (int i = 0; i < width * height; i++) {
		unsigned char rgb[3] = {pixels[i] >> 16, pixels[i] >> 8, pixels[i]};
		assert(fwrite(rgb, 3, 1, file) == 1);
	}
	assert(!fclose(file));
}

static void blend_shortcuts(struct wlr_renderer *renderer, struct wlr_allocator *allocator)
{
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *target = wlr_allocator_create_buffer(allocator, 1, 1, format);
	assert(target);
	uint32_t red = 0xffff0000;
	struct wlr_texture *opaque = wlr_texture_from_pixels(renderer, DRM_FORMAT_XRGB8888, 4, 1, 1, &red);
	assert(opaque);
	for (int mode = -1; mode < 3; mode++) {
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, target, NULL);
		assert(pass);
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
			.box = { .width = 1, .height = 1 }, .color = {0, .1, 0, .1},
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		});
		if (mode == 0) {
			wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options) {
				.texture = opaque, .blend_mode = WLR_RENDER_BLEND_MODE_ADD,
			});
		} else if (mode > 0) {
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
				.box = { .width = 1, .height = 1 },
				.color = {mode == 1 ? 1 : .5, 0, 0, mode == 1 ? 1 : .5},
				.blend_mode = mode == 1 ? WLR_RENDER_BLEND_MODE_ADD : WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
			});
		}
		assert(wlr_render_pass_submit(pass));
		struct wlr_texture *result = wlr_texture_from_buffer(renderer, target);
		assert(result);
		uint32_t pixel = 0;
		assert(wlr_texture_read_pixels(result, &(struct wlr_texture_read_pixels_options) {
			.data = &pixel, .format = DRM_FORMAT_ARGB8888, .stride = 4,
		}));
		int green = (pixel >> 8) & 255;
		if (getenv("WFDE_TEST_VERBOSE")) fprintf(stderr, "blend mode=%d pixel=%08x\n", mode, pixel);
		if (mode == -1) {
			assert(abs(green - 26) <= 2);
		} else if (mode < 2) {
			/* Alpha exceeds one here deliberately: retain destination, don't
			 * take the opaque texture/rect replacement shortcut. */
			assert(green > 5);
		} else {
			int expected = wlr_renderer_is_vk(renderer) ? 47 : 13;
			assert(abs(green - expected) <= 3);
		}
		wlr_texture_destroy(result);
	}
	wlr_texture_destroy(opaque);
	wlr_buffer_drop(target);
}

static void check(float scale, float child_alpha, float border_alpha, const char *directory)
{
	struct wl_display *display = wl_display_create();
	struct wlr_backend *backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	struct wlr_renderer *renderer = getenv("WFDE_TEST_RENDERER") ?
		wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(renderer);
	bool linear = wlr_renderer_is_vk(renderer);
	printf("RENDERER %s\n", linear ? "vulkan" : wlr_renderer_is_gles2(renderer) ? "gles2" : "pixman");
	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator);
	blend_shortcuts(renderer, allocator);
	enum wl_output_transform transform = getenv("WFDE_TEST_TRANSFORM") ?
		atoi(getenv("WFDE_TEST_TRANSFORM")) : WL_OUTPUT_TRANSFORM_NORMAL;
	assert(transform >= 0 && transform <= WL_OUTPUT_TRANSFORM_FLIPPED_270);
	int logical_width = round(160 * scale), logical_height = round(120 * scale);
	int width = transform & WL_OUTPUT_TRANSFORM_90 ? logical_height : logical_width;
	int height = transform & WL_OUTPUT_TRANSFORM_90 ? logical_width : logical_height;
	struct wlr_output *output = wlr_headless_add_output(backend, width, height);
	assert(output && wlr_output_init_render(output, allocator, renderer));
	assert(wlr_backend_start(backend));
	struct wlr_output_state initial;
	wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, width, height, 60000);
	wlr_output_state_set_scale(&initial, scale);
	wlr_output_state_set_transform(&initial, transform);
	assert(wlr_output_commit_state(output, &initial));
	wlr_output_state_finish(&initial);
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_rect *background[20][15];
	for (int y = 0; y < 15; y++) for (int x = 0; x < 20; x++) {
		float c = (x + y) % 2 ? .2 : .8;
		background[x][y] = wlr_scene_rect_create(&scene->tree, 8, 8, (float[4]){c, .1, 1-c, 1});
		wlr_scene_node_set_position(&background[x][y]->node, x * 8, y * 8);
	}
	struct wlr_scene_tree *frame = wlr_scene_tree_create(&scene->tree);
	float border[4] = {.1 * border_alpha, .7 * border_alpha, .2 * border_alpha, border_alpha};
	struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, 64, 48, border);
	wlr_scene_node_set_position(&edge->node, 24, 24);
	wlr_scene_node_set_frame(&edge->node, 12, 2, true, false);
	struct wlr_scene_tree *content = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_set_position(&content->node, 24, 24);
	/* Patterned translucent root, plus overlapping child: group alpha must be
	 * applied once, not 0.5 + 0.5*(1-0.5) = 0.75 at half coverage. */
	const struct wlr_drm_format *client_format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	struct wlr_buffer *root_buffer = wlr_allocator_create_buffer(allocator, 80, 64, client_format);
	struct wlr_buffer *child_buffer = wlr_allocator_create_buffer(allocator, 1, 1, client_format);
	assert(root_buffer && child_buffer);
	struct wlr_render_pass *paint = wlr_renderer_begin_buffer_pass(renderer, root_buffer, NULL);
	assert(paint);
	for (int x = 0; x < 10; x++) {
		float r = x % 2 ? .4 : .1;
		wlr_render_pass_add_rect(paint, &(struct wlr_render_rect_options) {
			.box = {.x = x*8, .width = 8, .height = 64}, .color = {r, .1, .05, .5},
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		});
	}
	assert(wlr_render_pass_submit(paint));
	paint = wlr_renderer_begin_buffer_pass(renderer, child_buffer, NULL);
	assert(paint);
	wlr_render_pass_add_rect(paint, &(struct wlr_render_rect_options) {
		.box = {.width = 1, .height = 1}, .color = {.05, .2, .8, 1},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	assert(wlr_render_pass_submit(paint));
	struct wlr_scene_buffer *root_client = wlr_scene_buffer_create(content, root_buffer);
	struct wlr_scene_buffer *child_client = wlr_scene_buffer_create(content, child_buffer);
	assert(root_client && child_client);
	wlr_scene_buffer_set_source_box(root_client, &(struct wlr_fbox){8, 8, 64, 48});
	wlr_scene_buffer_set_transform(root_client, WL_OUTPUT_TRANSFORM_180);
	wlr_scene_buffer_set_dest_size(root_client, 64, 48);
	wlr_scene_buffer_set_filter_mode(root_client, WLR_SCALE_FILTER_NEAREST);
	wlr_scene_buffer_set_dest_size(child_client, 64, 48);
	wlr_scene_buffer_set_opacity(child_client, child_alpha);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, 64, 48);
	wlr_scene_buffer_set_opaque_region(child_client, &clip);
	pixman_region32_clear(&clip);
	for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) {
		if (inside(x+.5, y+.5, 64, 48, 10)) pixman_region32_union_rect(&clip, &clip, x, y, 1, 1);
	}
	wlr_scene_tree_set_clip_region(content, &clip);
	bool hard = getenv("WFDE_TEST_HARD_CLIP");
	struct wlr_scene_output *scene_output = wlr_scene_output_create(scene, output);
	assert(scene_output);
	uint32_t *baseline = capture(scene_output, width, height);
	if (!hard) wlr_scene_tree_set_rounded(content, frame, 64, 48, 12, 2, true, border);
	uint32_t *pixels = hard ? baseline : capture(scene_output, width, height);
	if (hard) {
		assert(scene_output->rounded_stats.passes == 0);
		image(directory, scale, pixels, width, height);
		goto done;
	}
	assert(scene_output->rounded_stats.passes == 8);
	assert(scene_output->rounded_stats.allocations == 8);
	printf("COST scale=%g passes=%zu draws=%zu allocations=%zu target-pixels=%zu\n", scale,
		scene_output->rounded_stats.passes, scene_output->rounded_stats.draws,
		scene_output->rounded_stats.allocations, scene_output->rounded_stats.pixels);
	image(directory, scale, pixels, width, height);
	int fringe = 0, checked = 0;
	for (int y = round(22 * scale); y < round(74 * scale); y++) {
		for (int x = round(22 * scale); x < round(90 * scale); x++) {
			bool corner_x = corner_axis(x, 24, 64, scale);
			bool corner_y = corner_axis(y, 24, 48, scale);
			if (!corner_x || !corner_y) continue;
			int outer = 0, inner = 0;
			for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 8; sx++) {
				double px = x + (sx + .5)/8 - round(24 * scale);
				double py = y + (sy + .5)/8 - round(24 * scale);
				int b = floor(2 * scale);
				double w = round(64 * scale), h = round(48 * scale), r = 10 * scale;
				bool o = inside(px+b, py+b, w+2*b, h+2*b, r+b);
				outer += o;
				inner += o && inside(px, py, w, h, r);
			}
			/* Same normal device-pixel stripe sampling as the direct scene path. */
			int stripe = 0;
			while (stripe < 7 && x >= round((24 + (stripe + 1)*8)*scale)) stripe++;
			double root[4] = {stripe % 2 ? .4 : .1, .1, .05, .5};
			double child[4] = {.05 * child_alpha, .2 * child_alpha, .8 * child_alpha, child_alpha};
			if (linear) { linearize(root); linearize(child); }
			over(root, child);
			int bx = 0, by = 0;
			while (bx < 19 && x >= round((bx+1)*8*scale)) bx++;
			while (by < 14 && y >= round((by+1)*8*scale)) by++;
			double c = (bx+by)%2 ? .2 : .8;
			double expected[4] = {c, .1, 1-c, 1};
			double ring[4] = {border[0], border[1], border[2], border[3]};
			if (linear) { linearize(expected); linearize(ring); }
			double group[4];
			for (int k = 0; k < 4; k++) group[k] = root[k]*inner/64.0 + ring[k]*(outer-inner)/64.0;
			over(expected, group);
			if (linear) for (int k = 0; k < 3; k++) expected[k] = pow(expected[k], 1/2.2);
			struct wlr_box pixel_box = {.x = x, .y = y, .width = 1, .height = 1};
			wlr_box_transform(&pixel_box, &pixel_box, wlr_output_transform_invert(transform),
				logical_width, logical_height);
			uint32_t pixel = pixels[pixel_box.y*width+pixel_box.x];
			for (int k = 0; k < 3; k++) {
				int actual = (pixel >> (16 - 8*k)) & 255;
				if (abs(actual - (int)round(expected[k]*255)) > 4) {
					fprintf(stderr, "scale=%g child=%g border=%g pixel=%d,%d channel=%d actual=%d expected=%g inner=%d outer=%d\n",
						scale, child_alpha, border_alpha, x,y,k,actual,expected[k]*255,inner,outer);
					abort();
				}
			}
			fringe += inner > 0 && inner < 64;
			checked++;
		}
	}
	assert(fringe > 0 && checked > 0);
	/* Tiles and normal rendering must be disjoint, including the one-pixel
	 * conservative visibility expansion at fractional scales. */
	for (int y = 0; y < logical_height; y++) for (int x = 0; x < logical_width; x++) {
		bool cx = corner_axis(x, 24, 64, scale);
		bool cy = corner_axis(y, 24, 48, scale);
		if (cx && cy) continue;
		struct wlr_box box = {.x = x, .y = y, .width = 1, .height = 1};
		wlr_box_transform(&box, &box, wlr_output_transform_invert(transform), logical_width, logical_height);
		int index = box.y*width+box.x;
		assert(pixels[index] == baseline[index]);
	}
	free(baseline);
	/* Straight-edge damage must retain exact coverage without visiting corner bins. */
	struct wlr_box strip = {round(44 * scale), round(22 * scale),
		round(8 * scale), (int)floor(2 * scale)};
	wlr_box_transform(&strip, &strip, wlr_output_transform_invert(transform),
		logical_width, logical_height);
	pixman_region32_t strip_damage;
	pixman_region32_init_rect(&strip_damage, strip.x, strip.y, strip.width, strip.height);
	wlr_damage_ring_add(&scene_output->damage_ring, &strip_damage);
	pixman_region32_fini(&strip_damage);
	uint32_t *straight = capture(scene_output, width, height);
	assert(!memcmp(straight, pixels, width * height * 4));
	assert(scene_output->rounded_stats.passes == 0);
	free(straight);
	/* Changing only one background checker must repaint exposed corner fringe. */
	wlr_scene_rect_set_color(background[3][3], (float[4]){1, 1, 0, 1});
	uint32_t *partial = capture(scene_output, width, height);
	assert(memcmp(partial, pixels, width*height*4));
	assert(scene_output->rounded_stats.allocations == 0);
	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	uint32_t *full = capture(scene_output, width, height);
	assert(!memcmp(partial, full, width*height*4));
	free(full);
	free(partial);
	/* Device-pixel phase changes rebuild bins, not render targets. */
	wlr_scene_node_set_position(&content->node, 25, 25);
	wlr_scene_node_set_position(&frame->node, 1, 1);
	partial = capture(scene_output, width, height);
	assert(scene_output->rounded_stats.allocations == 0);
	free(partial);
	/* A buffer-local partial update must invalidate the transformed/cropped
	 * corner, not reuse its previous composed texture. */
	paint = wlr_renderer_begin_buffer_pass(renderer, root_buffer, NULL);
	assert(paint);
	wlr_render_pass_add_rect(paint, &(struct wlr_render_rect_options) {
		.box = {.x = 8, .y = 8, .width = 8, .height = 8},
		.color = {.5, 0, 0, .5}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	assert(wlr_render_pass_submit(paint));
	pixman_region32_clear(&clip);
	pixman_region32_union_rect(&clip, &clip, 8, 8, 8, 8);
	wlr_scene_buffer_set_buffer_with_options(root_client, root_buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &clip});
	partial = capture(scene_output, width, height);
	assert(scene_output->rounded_stats.allocations == 0);
	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	full = capture(scene_output, width, height);
	if (memcmp(partial, full, width*height*4)) {
		for (int i = 0, n = 0; i < width*height && n < 8; i++) if (partial[i] != full[i]) {
			fprintf(stderr, "partial damage mismatch %d,%d: %08x vs %08x\n", i%width, i/width, partial[i], full[i]);
			n++;
		}
		abort();
	}
	free(partial);
	free(full);
	/* Non-SDR source metadata must keep the unchanged hard clipping path. */
	if (scale == 1 && child_alpha == 1) {
		const struct wlr_drm_format *format = wlr_drm_format_set_get(
			wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
		struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, 1, 1, format);
		assert(buffer);
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
		assert(pass);
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
			.box = {.width = 1, .height = 1}, .color = {0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		});
		assert(wlr_render_pass_submit(pass));
		struct wlr_scene_buffer *wide = wlr_scene_buffer_create(content, buffer);
		assert(wide);
		wlr_scene_buffer_set_dest_size(wide, 64, 48);
		wlr_scene_buffer_set_primaries(wide, WLR_COLOR_NAMED_PRIMARIES_BT2020);
		partial = capture(scene_output, width, height);
		assert(scene_output->rounded_stats.passes == 0);
		free(partial);
		wlr_scene_node_destroy(&wide->node);
		wlr_buffer_drop(buffer);
		partial = capture(scene_output, width, height);
		assert(scene_output->rounded_stats.passes > 0);
		free(partial);
	}
done:
	free(pixels);
	pixman_region32_fini(&clip);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_buffer_drop(root_buffer);
	wlr_buffer_drop(child_buffer);
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	if (!hard) printf("PASS scale=%g overlapping-child-alpha=%g border-alpha=%g: %d corner pixels, %d fringe pixels, partial damage\n",
		scale, child_alpha, border_alpha, checked, fringe);
}

int main(int argc, char **argv)
{
	float scales[] = {1, 2, 1.25, 1.5};
	for (int i = 0; i < 4; i++) {
		check(scales[i], 1, .5, NULL);
		check(scales[i], .5, .5, argc > 1 ? argv[1] : NULL);
		check(scales[i], .5, 0, NULL);
	}
	return 0;
}
