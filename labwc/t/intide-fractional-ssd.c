/* Actual labwc caller/SSD objects, not a reimplementation of frame policy. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include "input/cursor.h"
#include <wlr/backend/headless.h>
#include <wlr/render/pixman.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include "render/wlr_renderer.h"
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_scene.h>
#include "common/window-motion.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "ssd.h"
#include "scaled-buffer/scaled-icon-buffer.h"
#include "ssd-internal.h"
#include "scaled-buffer/scaled-font-buffer.h"
#include "theme.h"
#include "view.h"

/* Check disabled states too: every descendant must use the outer titlebar. */
static void titlebar_anchor(struct wlr_scene_node *node, struct wlr_scene_node *anchor) {
	struct wlr_scene_node *nearest = node;
	while (nearest && !nearest->projection_anchor)
		nearest = nearest->parent ? &nearest->parent->node : NULL;
	assert(nearest == anchor);
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_node *child;
		wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link)
			titlebar_anchor(child, anchor);
	}
}

static uint32_t *capture_titlebar(struct wlr_scene_output *so) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(so, &state, NULL) && state.buffer);
	struct wlr_output *output = so->output;
	uint32_t *pixels = calloc((size_t)output->width * output->height, 4);
	struct wlr_texture *texture = wlr_texture_from_buffer(server.renderer, state.buffer);
	assert(pixels && texture && wlr_texture_read_pixels(texture,
		&(struct wlr_texture_read_pixels_options){.data = pixels,
			.format = DRM_FORMAT_ARGB8888, .stride = output->width * 4}));
	wlr_texture_destroy(texture);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	return pixels;
}

static void rendered_titlebar(struct view *view, struct wlr_scene_output *so) {
	struct wlr_output *output = so->output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, output->width, output->height, 60000);
	wlr_output_state_set_scale(&state, 1.5);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	wlr_scene_output_set_position(so, -30, -20);
	int width = round(view->current.width * 1.5), height = round(ssd_titlebar_height(view) * 1.5);
	uint32_t *decoration = calloc((size_t)width * height, 4);
	assert(decoration);
	const double positions[][2] = {{-10, 40}, {-9, 40}, {-10, 41}, {-9, 41}, {-8.625, 42.375}, {-7.125, 43.875}};
	for (int active = 0; active < 2; active++) {
		ssd_set_active(view->ssd, active);
		struct ssd_titlebar_subtree *titlebar = &view->ssd->titlebar.subtrees[active];
		struct ssd_button *button = wl_container_of(titlebar->buttons_right.prev, button, link);
		ssd_update_hovered_button(button->node);
		assert(button->hover_bg->node.enabled);
		for (size_t phase = 0; phase < sizeof(positions) / sizeof(positions[0]); phase++) {
			wlr_scene_node_set_position(&view->scene_tree->node, positions[phase][0], positions[phase][1]);
			uint32_t *partial = capture_titlebar(so);
			assert(titlebar->title->scene_buffer->buffer_width > 0);
			int x = round((positions[phase][0] - so->x) * 1.5);
			int y = round((positions[phase][1] - so->y) * 1.5) - height;
			for (int dy = 0; dy < height; dy++) for (int dx = 0; dx < width; dx++) {
				uint32_t color = partial[(y + dy) * output->width + x + dx];
				if (!phase) decoration[dy * width + dx] = color;
				else if (decoration[dy * width + dx] != color) {
					fprintf(stderr, "real SSD crop scale=1.5 active=%d phase=%zu pixel=%d,%d expected=%08x actual=%08x\n",
						active, phase, dx, dy, decoration[dy * width + dx], color);
					abort();
				}
			}
			wlr_damage_ring_add_whole(&so->damage_ring);
			uint32_t *full = capture_titlebar(so);
			assert(!memcmp(partial, full, (size_t)output->width * output->height * 4));
			free(partial); free(full);
		}
	}
	ssd_update_hovered_button(NULL);
	free(decoration);
	wlr_scene_output_set_position(so, 0, 0);
	wlr_output_state_init(&state);
	wlr_output_state_set_scale(&state, 1);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);

	/*
	 * Blended titlebar: title text buffer must stay transparent so fading
	 * the live view tree does not double-blend a painted titlebar background
	 * over subtree->bar, while preserving fixed_height alignment.
	 */
	char *saved_title = view->title;
	view->title = (char *)"   ";
	ssd_update_title(view->ssd);
	wlr_scene_node_set_position(&view->scene_tree->node, 20, 60);
	for (int active = 0; active < 2; active++) {
		ssd_set_active(view->ssd, active);
		struct ssd_titlebar_subtree *tb = &view->ssd->titlebar.subtrees[active];
		assert(!tb->title->bg_pattern);
		assert(tb->title->height == ssd_titlebar_height(view));
		wlr_scene_tree_set_opacity(view->scene_tree, 1.0f);
		wlr_damage_ring_add_whole(&so->damage_ring);
		uint32_t *opaque = capture_titlebar(so);
		wlr_scene_tree_set_opacity(view->scene_tree, 0.5f);
		wlr_damage_ring_add_whole(&so->damage_ring);
		uint32_t *blended = capture_titlebar(so);
		assert(tb->title->scene_buffer->buffer_width > 0);
		double tx = 0, ty = 0;
		assert(wlr_scene_node_coords_f(&tb->title->scene_buffer->node, &tx, &ty));
		int inside_x = (int)lround(tx) + 1;
		int inside_y = (int)lround(ty) + 1;
		int outside_x = (int)lround(tx) + tb->title->width + 4;
		uint32_t inside_px = blended[inside_y * output->width + inside_x];
		uint32_t outside_px = blended[inside_y * output->width + outside_x];
		uint32_t opaque_px = opaque[inside_y * output->width + outside_x];
		assert(inside_px == outside_px);
		assert(inside_px != 0 && inside_px != opaque_px);
		free(opaque);
		free(blended);
	}
	wlr_scene_tree_set_opacity(view->scene_tree, 1.0f);
	view->title = saved_title;
	ssd_update_title(view->ssd);

	puts("real SSD rendered title/text/button/hover: scale=1.5 negative/fractional moves, partial==full OK");
}

static void test_motion_clamped(void) {
	float opacity, ref_opacity;
	int offset, ref_offset;
	/* Zero distance: no translation; opacity curve unchanged. */
	for (double ms = 0; ms <= 250; ms += 50) {
		motion_sample(ms, true, false, &ref_opacity, &ref_offset);
		motion_sample_clamped(ms, true, false, 0, &opacity, &offset);
		assert(offset == 0 && opacity == ref_opacity);
		motion_sample_clamped(ms, true, true, 0, &opacity, &offset);
		assert(offset == 0 && opacity == ref_opacity);
		motion_sample_clamped(ms, false, true, 0, &opacity, &offset);
		assert(offset == 0);
		motion_sample_clamped(ms, false, false, 0, &opacity, &offset);
		assert(offset == 0);
	}
	/* Distance 5 (< both 20 and 6): clamped to 5 in both directions. */
	motion_sample_clamped(0, true, false, 5, &opacity, &offset);
	assert(offset == 5);
	motion_sample_clamped(0, true, true, 5, &opacity, &offset);
	assert(offset == -5);
	motion_sample_clamped(120, false, true, 5, &opacity, &offset);
	assert(offset == -5);
	motion_sample_clamped(120, false, false, 5, &opacity, &offset);
	assert(offset == 5);
	/* Distance 12 (< 20, >= 6): new clamped to 12, old stays at 6. */
	motion_sample_clamped(0, true, false, 12, &opacity, &offset);
	assert(offset == 12);
	motion_sample_clamped(0, true, true, 12, &opacity, &offset);
	assert(offset == -12);
	motion_sample_clamped(120, false, true, 12, &opacity, &offset);
	assert(offset == -6);
	motion_sample_clamped(120, false, false, 12, &opacity, &offset);
	assert(offset == 6);
	/* Large or unclamped (-1): full 20 / 6 travel. */
	motion_sample_clamped(0, true, false, 50, &opacity, &offset);
	assert(offset == 20);
	motion_sample_clamped(0, true, true, -1, &opacity, &offset);
	assert(offset == -20);
	motion_sample_clamped(120, false, true, -1, &opacity, &offset);
	assert(offset == -6);
}

/*
 * Borders and rounded corners around a real client buffer: at 1.5 every edge
 * is floor(1.5) = 1 px and the whole frame looks the same at every phase.
 * Corner pieces move the edges after they are created; stale client
 * references let edges fall back to plain rounding (1 or 2 px).
 */
static void rendered_frame(struct view *view, struct wlr_scene_output *so,
		struct wlr_allocator *allocator) {
	struct wlr_output *output = so->output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_scale(&state, 1.5);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	wlr_scene_output_set_position(so, -30, -20);
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(server.renderer), DRM_FORMAT_ARGB8888);
	int cw = round(view->current.width * 1.5), ch = round(view->current.height * 1.5);
	struct wlr_buffer *pixels = format ? wlr_allocator_create_buffer(allocator, cw, ch, format) : NULL;
	void *data; uint32_t fmt; size_t stride;
	assert(pixels && wlr_buffer_begin_data_ptr_access(pixels,
		WLR_BUFFER_DATA_PTR_ACCESS_WRITE, &data, &fmt, &stride));
	for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++)
		((uint32_t *)((char *)data + y * stride))[x] = 0xff000000;
	wlr_buffer_end_data_ptr_access(pixels);
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(view->content_tree, pixels);
	assert(client);
	wlr_scene_buffer_set_dest_size(client, view->current.width, view->current.height);
	ssd_border_update(view->ssd);
	int border = rc.theme->border_width, title = ssd_titlebar_height(view);
	assert(border == 1);
	int pad = 3, top = round(title * 1.5) + pad;
	int width = cw + 2 * pad, height = top + ch + pad;
	uint32_t *frame = calloc((size_t)width * height, 4);
	assert(frame);
	const double positions[][2] = {{-10, 40}, {-9, 40}, {-10, 41}, {-9, 41}, {-8.625, 42.375}, {-7.125, 43.875}};
	for (size_t phase = 0; phase < sizeof(positions) / sizeof(positions[0]); phase++) {
		wlr_scene_node_set_position(&view->scene_tree->node, positions[phase][0], positions[phase][1]);
		wlr_damage_ring_add_whole(&so->damage_ring);
		uint32_t *full = capture_titlebar(so);
		int x0 = round((positions[phase][0] - so->x) * 1.5) - pad;
		int y0 = round((positions[phase][1] - so->y) * 1.5) - top;
		/* One device pixel of border beside the client, on every side;
		 * client and background are both opaque black. */
		uint32_t bg = full[0];
		int mid_y = y0 + top + ch / 2, mid_x = x0 + pad + cw / 2;
		assert(full[mid_y * output->width + x0 + pad] == bg);
		assert(full[mid_y * output->width + x0 + pad - 1] != bg);
		assert(full[mid_y * output->width + x0 + pad - 2] == bg);
		assert(full[mid_y * output->width + x0 + pad + cw - 1] == bg);
		assert(full[mid_y * output->width + x0 + pad + cw] != bg);
		assert(full[mid_y * output->width + x0 + pad + cw + 1] == bg);
		assert(full[(y0 + top + ch - 1) * output->width + mid_x] == bg);
		assert(full[(y0 + top + ch) * output->width + mid_x] != bg);
		assert(full[(y0 + top + ch + 1) * output->width + mid_x] == bg);
		for (int dy = 0; dy < height; dy++) for (int dx = 0; dx < width; dx++) {
			uint32_t color = full[(y0 + dy) * output->width + x0 + dx];
			if (!phase) frame[dy * width + dx] = color;
			else if (frame[dy * width + dx] != color) {
				fprintf(stderr, "real SSD frame scale=1.5 phase=%zu pixel=%d,%d expected=%08x actual=%08x\n",
					phase, dx, dy, frame[dy * width + dx], color);
				abort();
			}
		}
		free(full);
	}
	free(frame);
	wlr_scene_node_destroy(&client->node);
	wlr_buffer_drop(pixels);
	wlr_scene_output_set_position(so, 0, 0);
	wlr_output_state_init(&state);
	wlr_output_state_set_scale(&state, 1);
	assert(wlr_output_commit_state(output, &state));
	wlr_output_state_finish(&state);
	puts("real SSD rendered frame: 1px borders and rounded corners at every scale=1.5 phase OK");
}

static void configure(struct view *view, struct wlr_box geometry) {
	view->current = view->pending = geometry;
	view_moved(view);
}

static void popup_constraints(struct output *extra) {
	int sockets[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
	struct wl_client *client = wl_client_create(server.wl_display, sockets[0]);
	assert(client);
	struct wlr_xdg_client xdg_client = {.client = client};
	struct wlr_xdg_surface base = {.client = &xdg_client, .initialized = true};
	struct wlr_xdg_surface toplevel = {0};
	struct xdg_toplevel_view view = {.base = {.type = LAB_XDG_SHELL_VIEW,
		.current = {100, 120, 400, 240}, .scene_offset_x = .75, .scene_offset_y = .625},
		.xdg_surface = &toplevel};
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&server.scene->tree);
	wlr_scene_node_set_position(&tree->node, 100.75, 120.625);
	struct wlr_surface parent = {.data = tree};
	struct wlr_xdg_popup popup = {.base = &base, .parent = &parent};
	popup.scheduled.rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X
		| XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
	/* All four edges: fractions must not place even part of a popup outside. */
	for (int edge = 0; edge < 4; edge++) {
		popup.scheduled.geometry = (struct wlr_box){200, 200, 100, 80};
		if (edge == 0) popup.scheduled.geometry.x = 1080;
		if (edge == 1) popup.scheduled.geometry.y = 520;
		if (edge == 2) popup.scheduled.geometry.x = -101;
		if (edge == 3) popup.scheduled.geometry.y = -121;
		xdg_popup_unconstrain(&view.base, &popup);
		struct wlr_box g = popup.scheduled.geometry;
		assert(100.75 + g.x >= 0 && 120.625 + g.y >= 0);
		assert(100.75 + g.x + g.width <= 1280);
		assert(120.625 + g.y + g.height <= 720);
	}
	/* Fractional negative parent origin must select the output left of zero. */
	wlr_output_layout_add(server.output_layout, extra->wlr_output, -1280, 0);
	wlr_scene_output_set_position(extra->scene_output, -1280, 0);
	view.base.current.x = -1;
	wlr_scene_node_set_position(&tree->node, -.25, 120.625);
	popup.scheduled.geometry = (struct wlr_box){0, 200, 100, 80};
	xdg_popup_unconstrain(&view.base, &popup);
	assert(popup.scheduled.geometry.x + 100 - .25 <= 0);
	assert(output_nearest_to(-.25, 120.625) == extra);
	wl_event_source_remove(base.configure_idle);
	wlr_scene_node_destroy(&tree->node);
	wl_client_destroy(client); close(sockets[1]);
}

int __wrap_main(void);
int __wrap_main(void) {
	server.wl_display = wl_display_create();
	server.wl_event_loop = wl_display_get_event_loop(server.wl_display);
	server.renderer = wlr_pixman_renderer_create();
	assert(server.renderer);
	server.scene = wlr_scene_create();
	server.output_layout = wlr_output_layout_create(server.wl_display);
	wl_list_init(&server.outputs); wl_list_init(&server.views);
	rcxml_read("/dev/null");
	rc.corner_radius = 12;
	rc.resize_minimum_area = 8;
	rc.focus_follow_mouse = false;
	server.seat.cursor = wlr_cursor_create();
	server.seat.wlr_seat = wlr_seat_create(server.wl_display, "fixture");
	assert(server.seat.cursor && server.seat.wlr_seat);
	struct wlr_cursor *cursor = server.seat.cursor;
	cursor->x = cursor->y = -1000;
	struct theme theme = {0};
	theme_init(&theme, "__intide_fixture_defaults__");
	rc.theme = &theme;
	/* Odd button extents expose half-pixel phases at 1.5. */
	theme.window_button_width = 29;
	theme.window_button_icon_size = 10;
	rc.title_buttons_left[0] = LAB_NODE_BUTTON_WINDOW_ICON;
	rc.nr_title_buttons_left = 1;
	struct wlr_backend *backend = wlr_headless_backend_create(server.wl_event_loop);
	struct wlr_output *wo = wlr_headless_add_output(backend, 1280, 720);
	assert(wo);
	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, server.renderer);
	assert(allocator && wlr_output_init_render(wo, allocator, server.renderer));
	wo->enabled = true;
	wlr_output_layout_add(server.output_layout, wo, 0, 0);
	struct output output = {.wlr_output = wo, .usable_area = {0, 0, 1280, 720}, .id_bit = 1};
	output.scene_output = wlr_scene_output_create(server.scene, wo);
	wl_list_insert(&server.outputs, &output.link);
	struct view_impl impl = {.configure = configure};
	struct view view = {.impl = &impl, .ssd_mode = LAB_SSD_MODE_FULL,
		.current = {100, 100, 400, 240}, .output = &output, .outputs = 1, .title = "Fixture"};
	view.pending = view.current;
	wl_signal_init(&view.events.new_title); wl_signal_init(&view.events.new_app_id);
	wl_signal_init(&view.events.set_icon); wl_signal_init(&view.events.destroy);
	wl_signal_init(&view.events.new_outputs);
	wl_signal_init(&view.events.maximized);
	view.scene_tree = wlr_scene_tree_create(&server.scene->tree);
	view.content_tree = wlr_scene_tree_create(view.scene_tree);
	view.ssd = ssd_create(&view, true);
	rendered_titlebar(&view, output.scene_output);
	rendered_frame(&view, output.scene_output, allocator);
	/* Max state isolates placement from output discovery, not from view_moved. */
	view.maximized = VIEW_AXIS_BOTH;
	view_move(&view, -10.375, 40.625);
	assert(view.current.x == -11 && view.current.y == 40);
	assert(view.scene_tree->node.x == -10.375 && view.scene_tree->node.y == 40.625);
	assert(view.scene_offset_x == .625 && view.scene_offset_y == .625);
	cursor->x = -10.5; cursor->y = 160.625;
	assert(ssd_get_resizing_type(view.ssd, cursor) == LAB_NODE_BORDER_LEFT);
	cursor->x = cursor->y = -1000;
	view_move(&view, -10.125, 40.875);
	assert(view.scene_tree->node.x == -10.125 && view.scene_tree->node.y == 40.875);
	view_move_resize(&view, (struct wlr_box){100, 100, 400, 240});
	assert(view.scene_tree->node.x == 100 && view.scene_tree->node.y == 100);
	assert(view.scene_offset_x == 0 && view.scene_offset_y == 0);
	view_move(&view, 100.375, 120.625);
	view.maximized = VIEW_AXIS_NONE;
	view_store_natural_geometry(&view);
	assert(view.natural_offset_x == .375 && view.natural_offset_y == .625);
	view.maximized = VIEW_AXIS_HORIZONTAL;
	view_move(&view, 200.125, 220.875);
	view_store_natural_geometry(&view);
	assert(view.natural_geometry.x == 100 && view.natural_offset_x == .375);
	assert(view.natural_geometry.y == 220 && view.natural_offset_y == .875);
	view.maximized = VIEW_AXIS_NONE;
	view_apply_natural_geometry(&view);
	assert(view.scene_tree->node.x == 100.375 && view.scene_tree->node.y == 220.875);
	view_move_resize_fractional(&view, (struct wlr_box){110, 220, 390, 240}, .375, .875);
	assert(view.scene_tree->node.x + view.current.width == 500.375);
	assert(view.scene_tree->node.y == 220.875);
	view_move_resize_fractional(&view, (struct wlr_box){110, 220, 410, 260}, .375, .875);
	assert(view.scene_tree->node.x == 110.375 && view.scene_tree->node.y == 220.875);
	cursor->x = view.scene_tree->node.x + 100.25;
	cursor->y = view.scene_tree->node.y + 50.75;
	server.grab_box = view.current;
	server.grab_x = cursor->x; server.grab_y = cursor->y;
	server.grab_offset_x = view.scene_offset_x; server.grab_offset_y = view.scene_offset_y;
	server.input_mode = LAB_INPUT_STATE_MOVE;
	struct wlr_box restored = {0, 0, 205, 130};
	double ox, oy;
	interactive_anchor_to_cursor(&restored, &ox, &oy);
	assert(fabs(restored.x + ox + 50.125 - cursor->x) < 1e-9);
	assert(fabs(restored.y + oy + 25.375 - cursor->y) < 1e-9);
	server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
	cursor->x = cursor->y = -1000;
	view_move_resize(&view, (struct wlr_box){100, 100, 400, 240});
	/* Exercise transitions, not merely natural-geometry field storage. */
	for (enum view_axis axis = VIEW_AXIS_HORIZONTAL; axis <= VIEW_AXIS_BOTH; axis++) {
		view_move(&view, 100.375, 120.625);
		view_maximize(&view, axis);
		if (axis == VIEW_AXIS_HORIZONTAL) assert(view.scene_tree->node.y == 120.625);
		if (axis == VIEW_AXIS_VERTICAL) assert(view.scene_tree->node.x == 100.375);
		view_maximize(&view, VIEW_AXIS_NONE);
		assert(view.scene_tree->node.x == 100.375 && view.scene_tree->node.y == 120.625);
	}
	/* Real cursor dispatch must not leak subpixel motion through unsnap resistance. */
	rc.unsnap_threshold = rc.unmaximize_threshold = 10;
	rc.screen_edge_strength = rc.window_edge_strength = 0;
	for (int state = 0; state < 5; state++) {
		view_move(&view, 100.375, 120.625);
		if (state < 3) view_maximize(&view, state + 1);
		else if (state == 3) view_snap_to_edge(&view, LAB_EDGE_LEFT, false, false);
		double x = view.scene_tree->node.x, y = view.scene_tree->node.y;
		server.grabbed_view = &view;
		server.grab_box = view.current;
		server.grab_offset_x = view.scene_offset_x;
		server.grab_offset_y = view.scene_offset_y;
		server.grab_x = server.grab_y = 500;
		server.input_mode = LAB_INPUT_STATE_MOVE;
		double deltas[] = {.25, .5, .875, 1, 2, 7.0625, -.25, -.5, -2, -7.0625};
		for (size_t i = 0; i < sizeof(deltas) / sizeof(deltas[0]); i++) {
			cursor->x = cursor->y = 500 + deltas[i];
			double sx, sy;
			assert(!cursor_process_motion(0, &sx, &sy));
			assert(view.scene_tree->node.x == x + (state == 1 || state == 4 ? deltas[i] : 0));
			assert(view.scene_tree->node.y == y + (state == 0 || state == 4 ? deltas[i] : 0));
		}
		if (state < 4) {
			cursor->x = state == 1 ? 500 : 510;
			cursor->y = state == 1 ? 510 : 500;
			double sx, sy;
			assert(!cursor_process_motion(0, &sx, &sy));
			assert(view_is_floating(&view));
		}
		server.grabbed_view = NULL;
		server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
		view_set_untiled(&view);
		cursor->x = cursor->y = -1000;
		view_maximize(&view, VIEW_AXIS_NONE);
	}
	/* Unrelated output connection, evacuation, then named-output reconnect. */
	view_move(&view, 100.375, 120.625);
	struct wlr_output *extra_wo = wlr_headless_add_output(backend, 1280, 720);
	assert(extra_wo); extra_wo->enabled = true;
	struct output extra = {.wlr_output = extra_wo, .usable_area = {0, 0, 1280, 720}, .id_bit = 2};
	extra.scene_output = wlr_scene_output_create(server.scene, extra_wo);
	output.layer_tree[2] = wlr_scene_tree_create(&server.scene->tree);
	extra.layer_tree[2] = wlr_scene_tree_create(&server.scene->tree);
	wl_list_insert(&server.outputs, &extra.link);
	wlr_output_layout_add(server.output_layout, extra_wo, 1280, 0);
	wlr_scene_output_set_position(extra.scene_output, 1280, 0);
	view_adjust_for_layout_change(&view);
	assert(view.scene_tree->node.x == 100.375 && view.scene_tree->node.y == 120.625);
	wo->enabled = false;
	wlr_output_layout_remove(server.output_layout, wo);
	view_adjust_for_layout_change(&view);
	assert(view.output == &extra);
	assert(view.last_placement.offset_x == .375 && view.last_placement.offset_y == .625);
	wo->enabled = true;
	wlr_output_layout_add(server.output_layout, wo, -1280, 0);
	wlr_scene_output_set_position(output.scene_output, -1280, 0);
	view_adjust_for_layout_change(&view);
	assert(view.output == &output);
	assert(view.scene_tree->node.x == -1179.625 && view.scene_tree->node.y == 120.625);
	wlr_output_layout_add(server.output_layout, wo, 0, 0);
	wlr_scene_output_set_position(output.scene_output, 0, 0);
	view_adjust_for_layout_change(&view);
	assert(view.scene_tree->node.x == 100.375 && view.scene_tree->node.y == 120.625);
	popup_constraints(&extra);
	wl_list_remove(&extra.link);
	wlr_output_layout_remove(server.output_layout, extra_wo);
	wlr_scene_output_destroy(extra.scene_output);
	view_move_resize(&view, (struct wlr_box){100, 100, 400, 240});
	/* Square Intide frames: plain rects and buffers, no masks or coverage shapes. */
	for (int border = 0; border <= 2; border++) {
		ssd_destroy(view.ssd);
		view.ssd_mode = LAB_SSD_MODE_FULL;
		theme.border_width = border;
		view.ssd = ssd_create(&view, true);
		struct ssd *ssd = view.ssd;
		assert(ssd->titlebar.tree->node.projection_anchor);
		assert(ssd->titlebar.tree->node.x == 0 && ssd->titlebar.tree->node.y == 0);
		assert(ssd->tree->node.x == 0 && ssd->tree->node.y == 0);
		assert(!view.scene_tree->node.projection_anchor);
		titlebar_anchor(&ssd->titlebar.tree->node, &ssd->titlebar.tree->node);
		struct border margin = ssd_thickness(&view);
		assert(margin.left == border && margin.right == border && margin.bottom == border);
		assert(margin.top == border + ssd_titlebar_height(&view));
		assert(ssd_should_be_squared(ssd));
		for (int active = 0; active < 2; active++) {
			ssd_set_active(ssd, active);
			struct ssd_border_subtree *b = &ssd->border.subtrees[active];
			struct ssd_titlebar_subtree *t = &ssd->titlebar.subtrees[active];
			assert(t->title && t->tree->node.y == -ssd_titlebar_height(&view));
			struct ssd_button *button;
			wl_list_for_each(button, &t->buttons_left, link) {
				/* App icon: part of the titlebar, Win11 16px with 8px margins */
				assert(button->window_icon && !button->hover_bg);
				assert(!button->node->data);
				assert(ssd_button_width(button->type) == 32);
				struct wlr_scene_node *icon = &button->window_icon->scene_buffer->node;
				assert(icon->x == 8 && icon->y == (ssd_titlebar_height(&view) - 16) / 2);
				ssd_update_hovered_button(button->node);
				assert(!server.hovered_button);
			}
			assert(!wl_list_empty(&t->buttons_right));
			wl_list_for_each(button, &t->buttons_right, link) {
				assert(button->img_buffers[LAB_BS_DEFAULT] && button->hover_bg);
			}
			assert(b->tree->node.enabled);
			/* Rounded: edges stop short of corner pieces clipped by the renderer. */
			int r = rc.corner_radius;
			struct wlr_box frame = ssd_frame_box(ssd);
			assert(frame.width == view.current.width + 2 * border);
			assert(frame.height == view.current.height + ssd_titlebar_height(&view) + 2 * border);
			assert(b->left->width == border && b->right->width == border);
			assert(b->top->width == frame.width - 2 * r);
			assert(b->left->height == frame.height - 2 * r);
			for (int i = 0; i < 4; i++) {
				struct wlr_scene_rect *corner = b->corners[i];
				assert(corner->node.enabled && corner->width == r && corner->height == r);
				assert(corner->rounded_clip.enabled && corner->rounded_clip.radius == r);
				assert(corner->rounded_hole.enabled
					&& corner->rounded_hole.radius == r - border);
			}
			/* Caption and client are clipped to the inner edge of the border. */
			struct wlr_scene_rounded_rect *clip = &ssd->titlebar.tree->rounded_clip;
			assert(clip->enabled && clip->radius == r - border);
			assert(clip->box.width == view.current.width);
			assert(!t->corner_left->node.enabled && !t->corner_right->node.enabled);
			assert(t->bar->node.x == 0 && t->bar->dst_width == view.current.width);
		}
		view.tiled = LAB_EDGE_LEFT;
		ssd_update_margin(ssd); ssd_update_geometry(ssd);
		assert(!ssd->border.tree->node.enabled);
		view.tiled = LAB_EDGE_NONE;
		view.maximized = VIEW_AXIS_BOTH;
		ssd_update_margin(ssd); ssd_update_geometry(ssd);
		assert(!ssd->border.tree->node.enabled);
		/* Maximized frames are square: no corner pieces or clips. */
		assert(!ssd->border.subtrees[SSD_ACTIVE].corners[0]->node.enabled);
		assert(!ssd->titlebar.tree->rounded_clip.enabled);
		view.maximized = VIEW_AXIS_NONE;
		ssd_update_margin(ssd); ssd_update_geometry(ssd);
		assert(ssd->border.tree->node.enabled);
	}
	/* Shaded: the zero-height client rect lies on the titlebar bar's edge. */
	view_set_shade(&view, true);
	view.current.width++;
	ssd_update_geometry(view.ssd);
	assert(view.ssd->titlebar.subtrees[SSD_ACTIVE].bar->node.frame_reference
		== &view.scene_tree->node);
	uint32_t *shaded = capture_titlebar(output.scene_output);
	assert(shaded);
	free(shaded);
	view.current.width--;
	view_set_shade(&view, false);
	ssd_destroy(view.ssd);
	free(view.last_placement.output_name);
	wlr_scene_node_destroy(&view.scene_tree->node);
	wl_list_remove(&output.link);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_backend_destroy(backend);
	wlr_output_layout_destroy(server.output_layout);
	theme_finish(&theme); rcxml_finish();
	wlr_cursor_destroy(cursor);
	wlr_seat_destroy(server.seat.wlr_seat);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(server.renderer); wl_display_destroy(server.wl_display);
	test_motion_clamped();
	puts("fractional labwc caller/SSD: movement, maximize, unsnap, layout reconnect, popup constraints, real focus, frame policy OK");
	return 0;
}
