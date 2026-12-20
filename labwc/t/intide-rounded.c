#define _POSIX_C_SOURCE 200809L
/*
 * Rounded scene shapes on GLES2: tree clips, rect holes and shadows are
 * drawn with antialiased coverage, cut into opaque regions, and survive
 * output scale and transform. Skips without a GLES2 render node.
 */
#include <assert.h>
#include <math.h>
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
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include "render/gles2.h"
#include "render/egl.h"
#include "render/wlr_renderer.h"

static struct wlr_backend *backend;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;

/* Not black: the scene skips black rects, which would allow direct scanout */
static const float black[4] = {0, 0, .004, 1};
static const float green[4] = {0, 1, 0, 1};

/* Opaque white client buffer */
static struct wlr_buffer *white_buffer(int width, int height) {
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_XRGB8888);
	assert(format);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(allocator, width, height, format);
	assert(buffer);
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, buffer, NULL);
	assert(pass);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, width, height}, .color = {1, 1, 1, 1},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE});
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

struct fixture {
	struct wlr_output *output;
	struct wlr_scene *scene;
	struct wlr_scene_output *scene_output;
	int width, height;
	uint8_t *pixels; /* RGBA, top-down, buffer pixels */
};

static void fixture_init(struct fixture *f, int width, int height, float scale,
		enum wl_output_transform transform, const float background[4]) {
	f->output = wlr_headless_add_output(backend, width, height);
	assert(f->output && wlr_output_init_render(f->output, allocator, renderer));
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, width, height, 60000);
	wlr_output_state_set_scale(&state, scale);
	wlr_output_state_set_transform(&state, transform);
	assert(wlr_output_commit_state(f->output, &state));
	wlr_output_state_finish(&state);
	f->scene = wlr_scene_create();
	assert(f->scene);
	assert(wlr_scene_rect_create(&f->scene->tree, 10000, 10000, background));
	f->scene_output = wlr_scene_output_create(f->scene, f->output);
	assert(f->scene_output);
	f->width = width;
	f->height = height;
	f->pixels = NULL;
}

static void fixture_render(struct fixture *f) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(f->scene_output, &state, NULL) && state.buffer);
	struct wlr_gles2_renderer *gles = gles2_get_renderer(renderer);
	struct wlr_egl_context previous;
	assert(wlr_egl_make_current(gles->egl, &previous));
	struct wlr_gles2_buffer *buffer = gles2_buffer_get_or_create(gles, state.buffer);
	assert(buffer);
	glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(buffer));
	free(f->pixels);
	int w = state.buffer->width, h = state.buffer->height;
	f->pixels = malloc((size_t)w * h * 4);
	assert(f->pixels);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, f->pixels);
	assert(glGetError() == GL_NO_ERROR);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	wlr_egl_restore_context(&previous);
	assert(wlr_output_commit_state(f->output, &state));
	wlr_output_state_finish(&state);
	wlr_damage_ring_add_whole(&f->scene_output->damage_ring);
}

/* Channel @c of buffer pixel @x/@y */
static int pixel(struct fixture *f, int x, int y, int c) {
	return f->pixels[((size_t)y * f->width + x) * 4 + c];
}

static void fixture_finish(struct fixture *f) {
	free(f->pixels);
	wlr_scene_output_destroy(f->scene_output);
	wlr_scene_node_destroy(&f->scene->tree.node);
	wlr_output_destroy(f->output);
}

/* A white window clipped with radius 10 over a green rect, at 1x. */
static void test_clip(void) {
	struct fixture f;
	fixture_init(&f, 200, 120, 1, WL_OUTPUT_TRANSFORM_NORMAL, black);
	struct wlr_scene_rect *behind = wlr_scene_rect_create(&f.scene->tree, 100, 60, green);
	wlr_scene_node_set_position(&behind->node, 50, 30);
	struct wlr_scene_tree *content = wlr_scene_tree_create(&f.scene->tree);
	wlr_scene_node_set_position(&content->node, 50, 30);
	struct wlr_buffer *white = white_buffer(100, 60);
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, white);
	wlr_scene_tree_set_rounded_clip(content, &(struct wlr_fbox){0, 0, 100, 60}, 10);

	/* The client no longer hides what is behind its corners */
	assert(pixman_region32_contains_point(&behind->node.visible, 50, 30, NULL));
	assert(!pixman_region32_contains_point(&behind->node.visible, 100, 60, NULL));

	fixture_render(&f);
	/* Corner pixel: green behind shows through */
	assert(pixel(&f, 50, 30, 0) == 0 && pixel(&f, 50, 30, 1) == 255);
	/* Core and straight edges: exactly white */
	assert(pixel(&f, 100, 60, 0) == 255 && pixel(&f, 100, 60, 2) == 255);
	assert(pixel(&f, 50, 60, 0) == 255 && pixel(&f, 149, 60, 0) == 255);
	assert(pixel(&f, 100, 30, 0) == 255 && pixel(&f, 100, 89, 0) == 255);
	/* On the arc: partial coverage, white over green */
	int r = pixel(&f, 52, 33, 0), g = pixel(&f, 52, 33, 1);
	assert(r > 10 && r < 245 && g == 255);
	/* Outside the window: untouched */
	assert(pixel(&f, 49, 60, 1) == 0 && pixel(&f, 49, 60, 0) == 0);

	/* No clip: square again, and the client hides the corner */
	wlr_scene_tree_set_rounded_clip(content, NULL, 0);
	assert(!pixman_region32_contains_point(&behind->node.visible, 50, 30, NULL));
	fixture_render(&f);
	assert(pixel(&f, 50, 30, 0) == 255);

	wlr_scene_node_destroy(&client->node);
	wlr_buffer_drop(white);
	fixture_finish(&f);
}

/* An outline ring: rect clipped to the outer frame with the inner one cut out */
static void test_hole(void) {
	struct fixture f;
	fixture_init(&f, 200, 120, 1, WL_OUTPUT_TRANSFORM_NORMAL, black);
	struct wlr_scene_rect *ring = wlr_scene_rect_create(&f.scene->tree, 102, 62,
		(float[4]){1, 0, 0, 1});
	wlr_scene_node_set_position(&ring->node, 49, 29);
	wlr_scene_rect_set_rounded(ring, &(struct wlr_fbox){0, 0, 102, 62}, 8,
		&(struct wlr_fbox){1, 1, 100, 60}, 7);
	fixture_render(&f);
	assert(pixel(&f, 100, 60, 0) == 0); /* hole */
	assert(pixel(&f, 100, 29, 0) == 255); /* top edge, one pixel */
	assert(pixel(&f, 100, 30, 0) == 0);
	assert(pixel(&f, 49, 60, 0) == 255); /* left edge */
	assert(pixel(&f, 49, 29, 0) < 40); /* outside the outer arc */
	fixture_finish(&f);
}

/* Shadow: falls off away from the frame, nothing under the frame */
static void test_shadow(void) {
	struct fixture f;
	fixture_init(&f, 300, 200, 1, WL_OUTPUT_TRANSFORM_NORMAL, (float[4]){1, 1, 1, 1});
	struct wlr_scene_rect *shadow = wlr_scene_rect_create(&f.scene->tree, 160, 120,
		(float[4]){0, 0, 0, 1});
	wlr_scene_node_set_position(&shadow->node, 70, 40);
	struct wlr_fbox frame = {30, 30, 100, 60};
	wlr_scene_rect_set_shadow(shadow, &frame, 8, 10);
	wlr_scene_rect_set_rounded(shadow, NULL, 0, &frame, 8);
	fixture_render(&f);
	int at_edge = pixel(&f, 99, 100, 0); /* just outside the frame's left edge */
	int near = pixel(&f, 90, 100, 0);
	int far = pixel(&f, 72, 100, 0);
	assert(at_edge < near && near < far);
	assert(at_edge > 100 && at_edge < 160); /* about half covered at the edge */
	assert(far > 245);
	assert(pixel(&f, 150, 100, 0) == 255); /* under the frame: cut out */
	fixture_finish(&f);
}

/* Fractional scale and rotation: the clip follows the client */
static void test_transform(void) {
	struct fixture f;
	fixture_init(&f, 240, 300, 1.5, WL_OUTPUT_TRANSFORM_90, black);
	struct wlr_scene_tree *content = wlr_scene_tree_create(&f.scene->tree);
	wlr_scene_node_set_position(&content->node, 40, 20);
	struct wlr_buffer *white = white_buffer(150, 90);
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(content, white);
	wlr_scene_buffer_set_dest_size(client, 100, 60);
	wlr_scene_tree_set_rounded_clip(content, &(struct wlr_fbox){0, 0, 100, 60}, 10);
	fixture_render(&f);
	/* Count white-ish pixels: the full rect minus four rounded corners */
	int count = 0;
	for (int y = 0; y < f.height; y++) {
		for (int x = 0; x < f.width; x++) {
			count += pixel(&f, x, y, 0) > 127;
		}
	}
	double expected = 150 * 90 - (4 - 3.14159265358979) * 15 * 15;
	assert(fabs(count - expected) < 30);
	wlr_scene_node_destroy(&client->node);
	wlr_buffer_drop(white);
	fixture_finish(&f);
}

int main(void) {
	struct wl_display *display = wl_display_create();
	assert(display);
	backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	renderer = wlr_renderer_autocreate(backend);
	if (!renderer || !wlr_renderer_is_gles2(renderer) || !renderer->features.rounded) {
		fprintf(stderr, "skip: no GLES2 renderer with rounded shapes\n");
		return 77;
	}
	allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator && wlr_backend_start(backend));
	test_clip();
	test_hole();
	test_shadow();
	test_transform();
	wlr_backend_destroy(backend);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wl_display_destroy(display);
	return 0;
}
