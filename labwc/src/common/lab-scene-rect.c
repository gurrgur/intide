// SPDX-License-Identifier: GPL-2.0-only
#include "common/lab-scene-rect.h"
#include <assert.h>
#include <wlr/types/wlr_scene.h>
#include "common/macros.h"
#include "common/mem.h"
#include "common/scene-helpers.h"

struct border_scene {
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *top, *bottom, *left, *right;
	/* Rounded: one rect clipped to the outline with the inside cut out */
	struct wlr_scene_rect *ring;
};

static void
handle_node_destroy(struct wl_listener *listener, void *data)
{
	struct lab_scene_rect *rect = wl_container_of(listener, rect, node_destroy);
	wl_list_remove(&rect->node_destroy.link);
	free(rect->borders);
	free(rect);
}

struct lab_scene_rect *
lab_scene_rect_create(struct wlr_scene_tree *parent,
		struct lab_scene_rect_options *opts)
{
	struct lab_scene_rect *rect = znew(*rect);
	rect->border_width = opts->border_width;
	rect->nr_borders = opts->nr_borders;
	rect->corner_radius = opts->corner_radius;
	rect->borders = znew_n(rect->borders[0], opts->nr_borders);
	rect->tree = lab_wlr_scene_tree_create(parent);

	if (opts->bg_color) {
		rect->fill = lab_wlr_scene_rect_create(rect->tree, 0, 0, opts->bg_color);
	}

	for (int i = 0; i < rect->nr_borders; i++) {
		struct border_scene *border = &rect->borders[i];
		float *color = opts->border_colors[i];
		border->tree = lab_wlr_scene_tree_create(rect->tree);
		border->top = lab_wlr_scene_rect_create(border->tree, 0, 0, color);
		border->right = lab_wlr_scene_rect_create(border->tree, 0, 0, color);
		border->bottom = lab_wlr_scene_rect_create(border->tree, 0, 0, color);
		border->left = lab_wlr_scene_rect_create(border->tree, 0, 0, color);
		if (rect->corner_radius > 0) {
			border->ring = lab_wlr_scene_rect_create(border->tree, 0, 0, color);
		}
	}

	rect->node_destroy.notify = handle_node_destroy;
	wl_signal_add(&rect->tree->node.events.destroy, &rect->node_destroy);

	lab_scene_rect_set_size(rect, opts->width, opts->height);

	return rect;
}

static void
resize_border(struct border_scene *border, int border_width, int width, int height,
		int radius)
{
	/*
	 * The border is drawn like below:
	 *
	 * <--width-->
	 * +---------+   ^
	 * +-+-----+-+   |
	 * | |     | | height
	 * | |     | |   |
	 * +-+-----+-+   |
	 * +---------+   v
	 */

	if ((width < border_width * 2) || (height < border_width * 2)) {
		wlr_scene_node_set_enabled(&border->tree->node, false);
		return;
	}
	wlr_scene_node_set_enabled(&border->tree->node, true);

	if (border->ring) {
		/* Only the ring is shaded: the renderer skips the hole's core */
		struct wlr_fbox outer = { 0, 0, width, height };
		struct wlr_fbox inner = { border_width, border_width,
			width - 2 * border_width, height - 2 * border_width };
		wlr_scene_rect_set_size(border->ring, width, height);
		wlr_scene_rect_set_rounded(border->ring, &outer, radius,
			&inner, MAX(radius - border_width, 0));
		struct wlr_scene_rect *edges[4] = { border->top, border->bottom,
			border->left, border->right };
		for (int i = 0; i < 4; i++) {
			wlr_scene_node_set_enabled(&edges[i]->node, radius <= 0);
		}
		wlr_scene_node_set_enabled(&border->ring->node, radius > 0);
		if (radius > 0) {
			return;
		}
	}

	wlr_scene_node_set_position(&border->top->node, 0, 0);
	wlr_scene_node_set_position(&border->bottom->node, 0, height - border_width);
	wlr_scene_node_set_position(&border->left->node, 0, border_width);
	wlr_scene_node_set_position(&border->right->node, width - border_width, border_width);

	wlr_scene_rect_set_size(border->top, width, border_width);
	wlr_scene_rect_set_size(border->bottom, width, border_width);
	wlr_scene_rect_set_size(border->left, border_width, height - border_width * 2);
	wlr_scene_rect_set_size(border->right, border_width, height - border_width * 2);
}

void
lab_scene_rect_set_size(struct lab_scene_rect *rect, int width, int height)
{
	assert(rect);
	int border_width = rect->border_width;

	for (int i = 0; i < rect->nr_borders; i++) {
		struct border_scene *border = &rect->borders[i];
		/* Nested borders follow the outline inwards */
		resize_border(border, border_width,
			width - 2 * border_width * i,
			height - 2 * border_width * i,
			MAX(rect->corner_radius - border_width * i, 0));
		wlr_scene_node_set_position(&border->tree->node,
			i * border_width, i * border_width);
	}

	if (rect->fill) {
		wlr_scene_rect_set_size(rect->fill, width, height);
		if (rect->corner_radius > 0) {
			wlr_scene_rect_set_rounded(rect->fill,
				&(struct wlr_fbox){ 0, 0, width, height },
				rect->corner_radius, NULL, 0);
		}
	}
}
