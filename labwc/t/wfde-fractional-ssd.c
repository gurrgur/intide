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
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_scene.h>
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "ssd.h"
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
	puts("real SSD rendered title/text/button/hover: scale=1.5 negative/fractional moves, partial==full OK");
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
	theme_init(&theme, "__wfde_fixture_defaults__");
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
	for (int outline = 0; outline < 2; outline++) for (int radius = 0; radius <= 12; radius += 12) {
		for (int border = 0; border <= 2; border++) {
			ssd_destroy(view.ssd);
			view.ssd_mode = outline ? LAB_SSD_MODE_BORDER : LAB_SSD_MODE_FULL;
			view.outline_frame = outline;
			rc.corner_radius = radius; theme.border_width = border;
			view.ssd = ssd_create(&view, true);
			struct ssd *ssd = view.ssd;
			assert(ssd->titlebar.tree->node.projection_anchor);
			assert(ssd->titlebar.tree->node.x == 0 && ssd->titlebar.tree->node.y == 0);
			assert(ssd->tree->node.x == 0 && ssd->tree->node.y == 0);
			assert(!view.scene_tree->node.projection_anchor);
			titlebar_anchor(&ssd->titlebar.tree->node, &ssd->titlebar.tree->node);
			struct border margin = ssd_thickness(&view);
			assert(margin.left == border && margin.right == border && margin.bottom == border);
			assert(margin.top == border + (outline ? 0 : ssd_titlebar_height(&view)));
			for (int active = 0; active < 2; active++) {
				ssd_set_active(ssd, active);
				struct ssd_border_subtree *b = &ssd->border.subtrees[active];
				struct ssd_titlebar_subtree *t = &ssd->titlebar.subtrees[active];
				assert(t->title && t->tree->node.y == -ssd_titlebar_height(&view));
				struct ssd_button *button;
				wl_list_for_each(button, &t->buttons_left, link) {
					assert(button->window_icon && button->hover_bg);
				}
				assert(!wl_list_empty(&t->buttons_right));
				wl_list_for_each(button, &t->buttons_right, link) {
					assert(button->img_buffers[LAB_BS_DEFAULT] && button->hover_bg);
				}
				assert(b->tree->node.enabled && b->stroke->node.frame_shape && b->stroke->node.frame_ring);
				assert(b->stroke->node.input_disabled && b->stroke->node.frame_border == border);
				assert(b->stroke->node.frame_radius == radius);
				assert(b->top->node.raster_hidden && b->bottom_curve->node.raster_hidden);
				assert(b->left->width == border && b->right->width == border);
				assert(t->bar->node.frame_shape && !t->bar->node.frame_ring && t->bar->node.frame_top);
				assert(t->corner_left->node.raster_hidden && t->corner_right->node.raster_hidden);
				assert(b->stroke->width == view.current.width);
				for (int channel = 0; channel < 4; channel++)
					assert(b->stroke->color[channel] == theme.window[active].border_color[channel]);
				if (radius && !outline) {
					assert(t->tree->node.rounded_owner);
					assert(t->tree->node.rounded_owner == view.content_tree->node.rounded_owner);
				} else if (!radius) {
					assert(!view.content_tree->node.rounded_owner);
				}
			}
			ssd_enable_keybind_inhibit_indicator(ssd, true);
			assert(ssd->border.subtrees[SSD_ACTIVE].stroke->frame_top_override);
			ssd_enable_keybind_inhibit_indicator(ssd, false);
			assert(!ssd->border.subtrees[SSD_ACTIVE].stroke->frame_top_override);
			view.tiled = LAB_EDGE_LEFT;
			ssd_update_margin(ssd); ssd_update_geometry(ssd);
			assert(!ssd->border.tree->node.enabled);
			view.current.width = 500; view.current.height = 260;
			ssd_update_geometry(ssd);
			assert(ssd->titlebar.subtrees[SSD_ACTIVE].bar->node.frame_client.width == 500);
			assert(ssd->titlebar.subtrees[SSD_ACTIVE].bar->node.frame_client.height == 260);
			view.tiled = LAB_EDGE_NONE;
			view.maximized = VIEW_AXIS_BOTH;
			ssd_update_margin(ssd); ssd_update_geometry(ssd);
			assert(!ssd->border.tree->node.enabled);
			view.maximized = VIEW_AXIS_NONE;
			ssd_update_margin(ssd); ssd_update_geometry(ssd);
			assert(ssd->border.tree->node.enabled);
			view.current.width = 400; view.current.height = 240;
			ssd_update_geometry(ssd);
		}
	}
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
	puts("fractional labwc caller/SSD: movement, maximize, unsnap, layout reconnect, popup constraints, real focus, frame policy OK");
	return 0;
}
