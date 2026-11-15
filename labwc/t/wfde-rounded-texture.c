/* Direct GLES2 quad coverage against the scene producer's 8x8 CPU rule. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/gles2.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include "render/wlr_renderer.h"

static double coverage(int x, int y, struct wlr_box box, double radius)
{
	if (x < box.x || y < box.y || x >= box.x + box.width || y >= box.y + box.height) return 0;
	if (!(radius > 0)) return 1;
	radius = fmin(radius, fmin(box.width, box.height) / 2.0);
	int covered = 0;
	for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 8; sx++) {
		double px = x - box.x + (sx + .5) / 8, py = y - box.y + (sy + .5) / 8;
		double dx = fmax(radius - fmin(px, box.width - px), 0);
		double dy = fmax(radius - fmin(py, box.height - py), 0);
		covered += dx * dx + dy * dy <= radius * radius;
	}
	return covered / 64.0;
}

static uint32_t *draw(struct wlr_renderer *renderer, struct wlr_buffer *target,
		struct wlr_texture *texture, struct wlr_box box, int transform,
		float radius, float alpha, pixman_region32_t *clip, bool background)
{
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, target, NULL);
	assert(pass);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
		.color = background ? (struct wlr_render_color){.125, .25, .375, .5} :
			(struct wlr_render_color){0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options) {
		.texture = texture, .dst_box = box, .src_box = {2, 1, 11, 9},
		.transform = transform, .corner_radius = radius, .alpha = &alpha, .clip = clip,
		.filter_mode = WLR_SCALE_FILTER_NEAREST,
		/* Rounded draws must override this opaque replacement request. */
		.blend_mode = radius > 0 ? WLR_RENDER_BLEND_MODE_NONE : WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
	});
	assert(wlr_render_pass_submit(pass));
	struct wlr_texture *result = wlr_texture_from_buffer(renderer, target);
	assert(result);
	uint32_t *pixels = calloc((size_t)target->width * target->height, 4);
	assert(pixels && wlr_texture_read_pixels(result, &(struct wlr_texture_read_pixels_options) {
		.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = target->width * 4,
	}));
	wlr_texture_destroy(result);
	return pixels;
}

static void check(struct wlr_renderer *renderer, struct wlr_allocator *allocator,
		bool opaque, bool large, int tiny)
{
	int width = large ? 2880 : 61, height = large ? 1800 : 53;
	struct wlr_box box = large ? (struct wlr_box){2701, 1603, 151, 139} :
		(struct wlr_box){7, 9, tiny ? tiny : 37, tiny ? tiny : 29};
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *target = wlr_allocator_create_buffer(allocator, width, height, format);
	assert(target);
	uint32_t source[16 * 12];
	for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) {
		int a = opaque ? 255 : 128;
		source[y * 16 + x] = (a << 24) | ((x * 7) << 16) | ((y * 9) << 8) | 31;
	}
	struct wlr_texture *texture = wlr_texture_from_pixels(renderer,
		opaque ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_ARGB8888, 16 * 4, 16, 12, source);
	assert(texture);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, box.x, box.y, box.width, box.height);
	/* Split draw geometry, cut through a corner and leave an interior hole. */
	pixman_region32_t hole;
	pixman_region32_init_rect(&hole, box.x + 3, box.y + 2, 2, tiny ? 0 : box.height - 4);
	pixman_region32_subtract(&clip, &clip, &hole);
	pixman_region32_fini(&hole);
	float radii[] = {0, .3, 4.25, 14.5, 99, 37.375, .5};
	for (int transform = 0; transform < (large ? 1 : 8); transform++) {
		for (int opacity = 0; opacity < (large ? 1 : 2); opacity++) {
			float alpha = opacity ? .625 : 1;
			uint32_t *plain = draw(renderer, target, texture, box, transform, 0, alpha, &clip, false);
			for (int r = large ? 5 : 0; r < (large ? 6 : 7); r++) {
				uint32_t *pixels = draw(renderer, target, texture, box, transform, radii[r], alpha, &clip, true);
				for (int y = 0; y < height; y++) for (int x = 0; x < width; x++) {
					double c = coverage(x, y, box, radii[r]);
					if (!pixman_region32_contains_point(&clip, x, y, NULL)) c = 0;
					uint32_t src = plain[y * width + x], got = pixels[y * width + x];
					double a = ((src >> 24) & 255) / 255.0 * c;
					const double bg[] = {95.625, 63.75, 31.875, 127.5};
					for (int k = 0; k < 4; k++) {
						int expected = lround(((src >> (k * 8)) & 255) * c + bg[k] * (1 - a));
						int actual = (got >> (k * 8)) & 255;
						if (abs(actual - expected) > 2) {
							fprintf(stderr, "opaque=%d transform=%d alpha=%g radius=%g xy=%d,%d channel=%d got=%d expected=%d coverage=%g\n",
								opaque, transform, alpha, radii[r], x, y, k, actual, expected, c);
							abort();
						}
					}
				}
				free(pixels);
			}
			free(plain);
		}
	}
	pixman_region32_fini(&clip);
	wlr_texture_destroy(texture);
	wlr_buffer_drop(target);
}

int main(void)
{
	if (!getenv("WFDE_TEST_RENDERER")) return 77;
	struct wl_display *display = wl_display_create();
	struct wlr_backend *backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	struct wlr_renderer *renderer = wlr_renderer_autocreate(backend);
	assert(renderer && wlr_renderer_is_gles2(renderer) && renderer->features.rounded_texture);
	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator);
	check(renderer, allocator, false, false, 0);
	check(renderer, allocator, true, false, 0);
	check(renderer, allocator, true, true, 0);
	check(renderer, allocator, false, false, 1);
	check(renderer, allocator, true, false, 3);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(display);
	puts("rounded texture: CPU 8x8 coverage, transforms, crop, clip, alpha, RGBX, 2880x1800 passed");
	return 0;
}
