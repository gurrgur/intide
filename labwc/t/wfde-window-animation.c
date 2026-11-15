/* Isolated production scene + lifecycle regression. No installed compositor. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <drm_fourcc.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include "common/window-motion.h"
#include "common/rounded-bottom.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "view.h"
#include "window-animation.h"
#include "workspaces.h"

#define WIDTH 240
#define HEIGHT 180
static uint32_t *capture(struct wlr_scene_output *output) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(output, &state, NULL));
	struct wlr_texture *texture = wlr_texture_from_buffer(output->output->renderer, state.buffer);
	assert(texture);
	uint32_t *pixels = calloc(WIDTH * HEIGHT, 4);
	assert(pixels && wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
		.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = WIDTH * 4}));
	wlr_texture_destroy(texture);
	assert(wlr_output_commit_state(output->output, &state));
	wlr_output_state_finish(&state);
	return pixels;
}
static void image(const char *name, uint32_t *pixels) {
	const char *directory = getenv("WFDE_TEST_IMAGES");
	if (!directory) return;
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.ppm", directory, name);
	FILE *file = fopen(path, "wb"); assert(file);
	fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
	for (int i = 0; i < WIDTH * HEIGHT; i++) {
		unsigned char rgb[3] = {pixels[i] >> 16, pixels[i] >> 8, pixels[i]};
		assert(fwrite(rgb, 3, 1, file) == 1);
	}
	assert(!fclose(file));
}
static void near(uint32_t actual, uint32_t expected) {
	for (int i = 0; i < 3; i++) assert(abs((int)((actual >> (8*i)) & 255) - (int)((expected >> (8*i)) & 255)) <= 4);
}
static void aa_snapshot(struct wlr_scene_output *output) {
	struct wlr_scene_tree *group = wlr_scene_tree_create(&server.scene->tree);
	wlr_scene_node_set_position(&group->node, 30, 30);
	struct wlr_scene_rect *shadow = wlr_scene_rect_create(group, 112, 72, (float[4]){0, 0, 0, .3});
	wlr_scene_node_set_position(&shadow->node, -6, -6);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(group);
	float border[4] = {.05, .35, .1, .5};
	struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, 104, 64, border);
	wlr_scene_node_set_position(&edge->node, -2, -2);
	struct wlr_scene_tree *content = wlr_scene_tree_create(group);
	wlr_scene_rect_create(content, 100, 60, (float[4]){.4, 0, 0, .5});
	struct wlr_scene_rect *child = wlr_scene_rect_create(content, 100, 60, (float[4]){0, .3, 0, .5});
	assert(child);
	pixman_region32_t inner, outer;
	pixman_region32_init(&inner); pixman_region32_init(&outer);
	rounded_frame_region(&inner, 0, 0, 100, 60, 10);
	wlr_scene_tree_set_clip_region(content, &inner);
	rounded_frame_region(&outer, -2, -2, 104, 64, 12);
	pixman_region32_subtract(&outer, &outer, &inner);
	wlr_scene_tree_set_clip_region(frame, &outer);
	wlr_scene_tree_set_rounded(content, frame, 100, 60, 12, 2, true, border);
	uint32_t *normal = capture(output); image("aa-shadow-normal", normal);
	struct wlr_scene_buffer *snapshot = wlr_scene_tree_snapshot(group, &server.scene->tree, output->output, 1);
	assert(snapshot && snapshot->dst_width == 112 && snapshot->dst_height == 72);
	wlr_scene_node_set_render_suppressed(&group->node, true);
	uint32_t *copy = capture(output); image("aa-shadow-snapshot", copy);
	for (int i = 0; i < WIDTH * HEIGHT; i++) near(copy[i], normal[i]);
	free(copy);
	wlr_scene_buffer_set_opacity(snapshot, .5);
	wlr_scene_node_set_position(&snapshot->node, 24, 44); // +20 logical px, no resize
	copy = capture(output); image("aa-shadow-mid-translate", copy);
	for (int y = 44; y < 116; y++) for (int x = 24; x < 136; x++) {
		uint32_t expected = 0xff000000, bg = 0xff1a334d;
		for (int k = 0; k < 3; k++) expected |= (uint32_t)lround((((normal[(y-20)*WIDTH+x] >> (k*8)) & 255) + ((bg >> (k*8)) & 255))/2.0) << (k*8);
		near(copy[y*WIDTH+x], expected);
	}
	free(copy); free(normal);
	wlr_scene_node_destroy(&snapshot->node);
	wlr_scene_node_destroy(&group->node);
	pixman_region32_fini(&inner); pixman_region32_fini(&outer);
}
static void clock_check(void) {
	float alpha; int offset;
	motion_sample(0, true, false, &alpha, &offset); assert(alpha == 0 && offset == 20);
	motion_sample(250, true, false, &alpha, &offset); assert(alpha == 1 && offset == 0);
	motion_sample(0, true, true, &alpha, &offset); assert(alpha == 0 && offset == -20);
	motion_sample(250, true, true, &alpha, &offset); assert(alpha == 1 && offset == 0);
	motion_sample(125, true, false, &alpha, &offset);
	assert(fabs(alpha - .8660254) < .00001 && offset == 1);
	motion_sample(125, true, true, &alpha, &offset);
	assert(fabs(alpha - .8660254) < .00001 && offset == -1);
	const double outside[] = {-250, -1, 251, 500};
	for (size_t i = 0; i < sizeof(outside) / sizeof(outside[0]); i++) {
		for (int upward = 0; upward <= 1; upward++) {
			motion_sample(outside[i], true, upward, &alpha, &offset);
			assert(alpha == (outside[i] < 0 ? 0 : 1));
			assert(offset == (outside[i] < 0 ? (upward ? -20 : 20) : 0));
		}
	}
	for (int ms = 0; ms <= 250; ms++) {
		motion_sample(ms, true, false, &alpha, &offset);
		assert(offset == lround(20 * (1 - motion_curve(ms / 250.0, true))));
		motion_sample(ms, true, true, &alpha, &offset);
		assert(offset == lround(-20 * (1 - motion_curve(ms / 250.0, true))));
	}
	motion_sample(0, false, true, &alpha, &offset); assert(alpha == 1 && offset == 0);
	motion_sample(120, false, true, &alpha, &offset); assert(alpha == 0 && offset == -6);
	motion_sample(120, false, false, &alpha, &offset); assert(alpha == 0 && offset == 6);
	assert(fabs(motion_curve(.5, true) - .966236) < .00001);
	assert(fabs(motion_curve(.5, false) - .684643) < .00001);
	double previous = 0;
	float previous_alpha = 0;
	for (int i = 0; i <= 1000; i++) {
		double value = motion_curve(i / 1000.0, true);
		double p = i / 1000.0;
		assert(value >= previous && value >= 0 && value <= 1); previous = value;
		motion_sample(250 * i / 1000.0, true, false, &alpha, &offset);
		assert(alpha >= previous_alpha && alpha >= 0 && alpha <= 1);
		assert(fabs(alpha - sqrt(p * (2 - p))) < .0000001);
		previous_alpha = alpha;
	}
	struct timespec start = {2, 900000000}, now = {3, 100000000};
	assert(motion_elapsed_ms(&start, &now) == 200);
	assert(motion_elapsed_ms(&now, &start) == 0);
}
static void dispatch_for(int milliseconds) {
	struct timespec start, now;
	clock_gettime(CLOCK_MONOTONIC, &start);
	do {
		assert(wl_event_loop_dispatch(server.wl_event_loop, 10) >= 0);
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while (motion_elapsed_ms(&start, &now) < milliseconds);
}
#include "wfde-window-crossfade.c"
#include "wfde-window-exit.c"
static struct wlr_scene_node *pair_incoming(struct view *view, struct wlr_scene_node *old) {
	struct wlr_scene_node *node;
	wl_list_for_each(node, &view->scene_tree->node.parent->children, link) {
		if (node != old && node->animation_snapshot && !node->enabled) return node;
	}
	assert(false); return NULL;
}
int __wrap_main(void);
int __wrap_main(void) {
	assert(!setenv("GSETTINGS_BACKEND", "memory", 1));
	clock_check();
	server.wl_display = wl_display_create();
	server.wl_event_loop = wl_display_get_event_loop(server.wl_display);
	struct wlr_backend *backend = wlr_headless_backend_create(server.wl_event_loop);
	server.renderer = getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(server.renderer);
	server.allocator = wlr_allocator_autocreate(backend, server.renderer); assert(server.allocator);
	struct wlr_output *wo = wlr_headless_add_output(backend, WIDTH, HEIGHT);
	assert(wo && wlr_output_init_render(wo, server.allocator, server.renderer));
	assert(wlr_backend_start(backend));
	struct wlr_output_state initial; wlr_output_state_init(&initial);
	wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, WIDTH, HEIGHT, 60000);
	assert(wlr_output_commit_state(wo, &initial)); wlr_output_state_finish(&initial);
	server.scene = wlr_scene_create();
	struct output output = {.wlr_output = wo};
	output.scene_output = wlr_scene_output_create(server.scene, wo);
	rc.window_animations = true;
	struct wlr_scene_rect *background = wlr_scene_rect_create(&server.scene->tree, WIDTH, HEIGHT, (float[4]){.1, .2, .3, 1});
	assert(background);
	aa_snapshot(output.scene_output);
	pair_reference_matrix(backend, server.renderer, server.allocator);
	pair_resource_cap(wo);
	exit_band_checks(&output);
	struct view *view = calloc(1, sizeof(*view)); assert(view);
	view->mapped = true; view->output = &output;
	view->current = view->pending = (struct wlr_box){30, 30, 100, 60};
	view->scene_tree = wlr_scene_tree_create(&server.scene->tree);
	wlr_scene_node_set_position(&view->scene_tree->node, 30, 30);
	/* Shadow, caption and overlapping translucent content compose ONCE. */
	struct wlr_scene_rect *shadow = wlr_scene_rect_create(view->scene_tree, 112, 84, (float[4]){0, 0, 0, .3});
	wlr_scene_node_set_position(&shadow->node, -6, -18);
	struct wlr_scene_rect *caption = wlr_scene_rect_create(view->scene_tree, 100, 12, (float[4]){.8, .8, .8, 1});
	wlr_scene_node_set_position(&caption->node, 0, -12);
	struct wlr_scene_rect *root = wlr_scene_rect_create(view->scene_tree, 100, 60, (float[4]){.4, 0, 0, .5});
	struct wlr_scene_rect *child = wlr_scene_rect_create(view->scene_tree, 70, 45, (float[4]){0, .4, 0, .5});
	wlr_scene_node_set_position(&child->node, 20, 10);
	uint32_t *baseline = capture(output.scene_output); image("normal", baseline);
	struct wlr_scene_buffer *snapshot = wlr_scene_tree_snapshot(view->scene_tree, &server.scene->tree, wo, 1);
	assert(snapshot && snapshot->dst_width == 112 && snapshot->dst_height == 84);
	wlr_scene_node_set_render_suppressed(&view->scene_tree->node, true);
	uint32_t *same = capture(output.scene_output);
	for (int i = 0; i < WIDTH * HEIGHT; i++) near(same[i], baseline[i]);
	free(same);
	pixman_region32_t buffer_damage;
	pixman_region32_init(&buffer_damage);
	uint64_t revision = snapshot->node.visual_revision;
	struct wlr_buffer *source_buffer = wlr_buffer_lock(snapshot->buffer);
	wlr_scene_buffer_set_buffer_with_options(snapshot, source_buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &buffer_damage});
	assert(snapshot->node.visual_revision == revision);
	pixman_region32_union_rect(&buffer_damage, &buffer_damage, 1, 1, 1, 1);
	wlr_scene_buffer_set_buffer_with_options(snapshot, source_buffer,
		&(struct wlr_scene_buffer_set_buffer_options){.damage = &buffer_damage});
	assert(snapshot->node.visual_revision != revision);
	wlr_buffer_unlock(source_buffer);
	pixman_region32_fini(&buffer_damage);
	/* Coherent half-opacity, not independent leaf alpha. */
	wlr_scene_buffer_set_opacity(snapshot, .5);
	uint32_t *half = capture(output.scene_output); image("half", half);
	uint32_t bg = 0xff1a334d;
	for (int y = 12; y < 96; y++) for (int x = 24; x < 136; x++) {
		uint32_t expected = 0xff000000;
		for (int k = 0; k < 3; k++) expected |= (uint32_t)lround((((baseline[y*WIDTH+x] >> (k*8)) & 255) + ((bg >> (k*8)) & 255))/2.0) << (k*8);
		near(half[y*WIDTH+x], expected);
	}
	free(half);
	/* Old decorated visual survives geometry/content destruction, never scales. */
	wlr_scene_rect_set_size(root, 150, 90);
	wlr_scene_node_set_position(&view->scene_tree->node, 50, 50);
	wlr_scene_buffer_set_opacity(snapshot, 1);
	same = capture(output.scene_output); image("old-geometry", same);
	for (int i = 0; i < WIDTH * HEIGHT; i++) near(same[i], baseline[i]);
	free(same); free(baseline);
	wlr_scene_buffer_set_primaries(snapshot, WLR_COLOR_NAMED_PRIMARIES_BT2020);
	assert(!wlr_scene_tree_snapshot(&server.scene->tree, &server.scene->tree, wo, 1));
	wlr_scene_buffer_set_primaries(snapshot, WLR_COLOR_NAMED_PRIMARIES_SRGB);
	wlr_scene_node_destroy(&snapshot->node);
	wlr_scene_node_set_render_suppressed(&view->scene_tree->node, false);
	view->current.x = view->pending.x = 50;
	view->current.y = view->pending.y = 50;
	/* Input stays at committed geometry; translated ghosts always pass through. */
	window_animation_open(view); dispatch_for(10);
	assert(view->scene_tree->node.render_suppressed);
	struct wlr_scene_node *visual = wl_container_of(view->scene_tree->node.link.next, visual, link);
	assert(visual->animation_snapshot && visual->y > view->scene_tree->node.y - 18);
	struct wlr_buffer *cached = wlr_scene_buffer_from_node(visual)->buffer;
	dispatch_for(10);
	visual = wl_container_of(view->scene_tree->node.link.next, visual, link);
	assert(wlr_scene_buffer_from_node(visual)->buffer == cached); // no undamaged producer work
	struct wlr_box geometry = view->current;
	double nx, ny;
	assert(wlr_scene_node_at(&server.scene->tree.node, 90, 110, &nx, &ny) == &root->node);
	uint32_t *before_refresh = capture(output.scene_output);
	wlr_scene_rect_set_color(child, (float[4]){0, 0, .4, .5});
	dispatch_for(10); // damages refresh the composed target
	uint32_t *after_refresh = capture(output.scene_output);
	visual = wl_container_of(view->scene_tree->node.link.next, visual, link);
	assert(wlr_scene_buffer_from_node(visual)->buffer != cached);
	/* This point stays inside the translated child across the shorter entrance. */
	assert((after_refresh[95*WIDTH+90] & 255) > (before_refresh[95*WIDTH+90] & 255) + 10);
	free(before_refresh); free(after_refresh);
	assert(wlr_box_equal(&view->current, &geometry));
	window_animation_close(view, false);
	view->maximized = VIEW_AXIS_BOTH; // minimizing a maximized view is NOT unmaximize
	window_animation_open(view); // rapid minimize/restore reversal
	dispatch_for(10);
	visual = wl_container_of(view->scene_tree->node.link.next, visual, link);
	assert(visual->y > view->scene_tree->node.y - 18);
	view->maximized = VIEW_AXIS_NONE;
	window_animation_maximize(view, false);
	struct wlr_scene_node *old_node = wl_container_of(view->scene_tree->node.link.next, old_node, link);
	struct wlr_scene_buffer *old_visual = wlr_scene_buffer_from_node(old_node);
	int old_y = old_node->y;
	view->pending = (struct wlr_box){0, 0, 240, 168};
	view->pending_configure_serial = 42;
	window_animation_geometry(view); // async configure: do not open old geometry
	dispatch_for(210);
	assert(old_visual->opacity == 1 && old_node->y == old_y);
	assert(view->scene_tree->node.render_suppressed);
	/* Mirror XDG's production order for an accepted constrained commit:
	 * apply geometry -> view_moved hook -> pending resync -> commit hook. */
	view->current = (struct wlr_box){0, 0, 223, 157};
	view->pending_configure_serial = 0;
	wlr_scene_rect_set_size(root, 223, 157);
	wlr_scene_node_set_position(&view->scene_tree->node, 0, 0);
	window_animation_geometry(view); dispatch_for(10);
	assert(old_visual->opacity == 1 && old_node->y == old_y);
	view->pending = view->current;
	window_animation_geometry(view); dispatch_for(10);
	assert(old_visual->opacity == 1 && !old_node->enabled);
	struct wlr_scene_node *pair_node = wl_container_of(view->scene_tree->node.link.next, pair_node, link);
	assert(pair_node->animation_snapshot && pair_node->enabled);
	assert(wlr_scene_buffer_from_node(pair_node)->opacity == 1);
	struct wlr_scene_node *new_node = pair_incoming(view, old_node);
	struct wlr_scene_buffer *new_visual = wlr_scene_buffer_from_node(new_node);
	assert(new_visual->opacity == 1 && !new_node->enabled);
	assert(new_node->y > view->scene_tree->node.y - 18); // maximize incoming stays below
	struct wlr_texture *source_texture = new_visual->texture;
	wlr_scene_rect_set_color(root, (float[4]){.1, .2, .1, .5});
	dispatch_for(10);
	new_node = pair_incoming(view, old_node);
	assert(wlr_scene_buffer_from_node(new_node)->texture != source_texture);
	assert(view->scene_tree->node.render_suppressed);
	dispatch_for(150); // OLD source survives past its120ms POSITION duration
	assert(old_visual->texture && old_visual->opacity == 1 && !old_node->enabled);
	assert(old_node->y == old_y - 6);
	dispatch_for(130); assert(!view->scene_tree->node.render_suppressed);
	window_animation_maximize(view, true);
	old_node = wl_container_of(view->scene_tree->node.link.next, old_node, link);
	window_animation_geometry(view); dispatch_for(10);
	new_node = pair_incoming(view, old_node);
	assert(new_node->y < view->scene_tree->node.y - 18); // only unmaximize enters from above
	rc.window_animations = false; dispatch_for(10); // cancel active pair + BOTH sources
	assert(!view->scene_tree->node.render_suppressed);
	rc.window_animations = true; window_animation_finish(view);
	window_animation_maximize(view, false); window_animation_geometry(view); dispatch_for(10);
	assert(view->scene_tree->node.render_suppressed);
	wlr_scene_rect_set_size(root, 5000, 5000); dispatch_for(10); // failed damaged NEW capture
	assert(!view->scene_tree->node.render_suppressed);
	wlr_scene_rect_set_size(root, 223, 157); window_animation_finish(view);
	window_animation_maximize(view, false); // unresponsive configure fallback
	dispatch_for(520); assert(!view->scene_tree->node.render_suppressed);
	window_animation_open(view); dispatch_for(10);
	rc.window_animations = false; dispatch_for(10);
	assert(!view->scene_tree->node.render_suppressed);
	rc.window_animations = true;
	GSettingsSchemaSource *schemas = g_settings_schema_source_get_default();
	GSettingsSchema *schema = schemas ? g_settings_schema_source_lookup(schemas, "org.gnome.desktop.interface", true) : NULL;
	if (schema) {
		GSettings *settings = g_settings_new_full(schema, NULL, NULL);
		assert(g_settings_set_boolean(settings, "enable-animations", false));
		window_animation_open(view); dispatch_for(10);
		assert(!view->scene_tree->node.render_suppressed);
		assert(g_settings_set_boolean(settings, "enable-animations", true));
		window_animation_open(view); dispatch_for(10);
		assert(view->scene_tree->node.render_suppressed);
		assert(g_settings_set_boolean(settings, "enable-animations", false));
		dispatch_for(10); assert(!view->scene_tree->node.render_suppressed);
		assert(g_settings_set_boolean(settings, "enable-animations", true));
		g_object_unref(settings); g_settings_schema_unref(schema);
	}
	window_animation_open(view); dispatch_for(10);
	window_animation_close(view, true);
	window_animation_finish(view);
	wlr_scene_node_destroy(&view->scene_tree->node); free(view);
	dispatch_for(150); // static close tail outlives all client/view memory
	/* Resource/format gates must fail without suppressing normal rendering. */
	struct wlr_scene_tree *huge = wlr_scene_tree_create(&server.scene->tree);
	wlr_scene_rect_create(huge, 5000, 5000, (float[4]){1, 0, 0, 1});
	assert(!wlr_scene_tree_snapshot(huge, &server.scene->tree, wo, 1));
	assert(!huge->node.render_suppressed);
	struct view failed = {.mapped = true, .scene_tree = huge, .output = &output};
	window_animation_open(&failed); dispatch_for(10);
	assert(!huge->node.render_suppressed);
	window_animation_finish(&failed);
	wlr_scene_node_destroy(&huge->node);
	uint32_t format = wo->render_format; wo->render_format = DRM_FORMAT_XRGB2101010;
	assert(!wlr_scene_tree_snapshot(&server.scene->tree, &server.scene->tree, wo, 1));
	wo->render_format = format;
	struct wlr_scene_tree *parent_tree = wlr_scene_tree_create(&server.scene->tree);
	struct view teardown = {.mapped = true, .output = &output,
		.scene_tree = wlr_scene_tree_create(parent_tree)};
	wlr_scene_rect_create(teardown.scene_tree, 20, 20, (float[4]){1, 0, 0, 1});
	window_animation_open(&teardown); dispatch_for(10);
	window_animation_maximize(&teardown, false);
	window_animation_geometry(&teardown); dispatch_for(10);
	wlr_scene_node_destroy(&parent_tree->node); // live callback removes retained siblings
	window_animation_finish(&teardown);
	struct view unplug = {.mapped = true, .output = &output,
		.scene_tree = wlr_scene_tree_create(&server.scene->tree)};
	wlr_scene_rect_create(unplug.scene_tree, 20, 20, (float[4]){1, 0, 0, 1});
	window_animation_open(&unplug); dispatch_for(10);
	assert(unplug.scene_tree->node.render_suppressed);
	window_animation_maximize(&unplug, false); window_animation_geometry(&unplug); dispatch_for(10);
	wlr_backend_destroy(backend); // active pair's output disappears
	assert(!unplug.scene_tree->node.render_suppressed);
	window_animation_finish(&unplug);
	struct wlr_backend *replacement_backend = wlr_headless_backend_create(server.wl_event_loop);
	struct wlr_output *replacement_output = wlr_headless_add_output(replacement_backend, WIDTH, HEIGHT);
	assert(wlr_output_init_render(replacement_output, server.allocator, server.renderer));
	assert(wlr_backend_start(replacement_backend));
	wlr_output_state_init(&initial); wlr_output_state_set_enabled(&initial, true);
	wlr_output_state_set_custom_mode(&initial, WIDTH, HEIGHT, 60000);
	assert(wlr_output_commit_state(replacement_output, &initial)); wlr_output_state_finish(&initial);
	struct output replacement = {.wlr_output = replacement_output};
	replacement.scene_output = wlr_scene_output_create(server.scene, replacement_output);
	struct view renderer_loss = {.mapped = true, .output = &replacement,
		.scene_tree = wlr_scene_tree_create(&server.scene->tree)};
	wlr_scene_rect_create(renderer_loss.scene_tree, 20, 20, (float[4]){1, 0, 0, 1});
	window_animation_maximize(&renderer_loss, false); window_animation_geometry(&renderer_loss); dispatch_for(10);
	assert(renderer_loss.scene_tree->node.render_suppressed);
	wlr_renderer_destroy(server.renderer); // active pair AND both source textures disappear
	assert(!renderer_loss.scene_tree->node.render_suppressed);
	window_animation_finish(&renderer_loss);
	wlr_backend_destroy(replacement_backend);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_allocator_destroy(server.allocator);
	wl_display_destroy(server.wl_display);
	puts("window motion: clock/easing, coherent composition, old geometry, input, refresh, reversal, async commit/timeout, reduced motion, teardown/fallback passed");
	return 0;
}
