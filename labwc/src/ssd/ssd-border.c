// SPDX-License-Identifier: GPL-2.0-only

#include <assert.h>
#include <wlr/types/wlr_scene.h>
#include "common/macros.h"
#include "common/rounded-bottom.h"
#include "common/scene-helpers.h"
#include "config/rcxml.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"

void
ssd_border_create(struct ssd *ssd)
{
	assert(ssd);
	assert(!ssd->border.tree);

	struct view *view = ssd->view;
	struct theme *theme = rc.theme;
	int width = view->current.width;
	int height = view_effective_height(view, /* use_pending */ false);
	int full_width = width + 2 * theme->border_width;
	int corner_width = ssd_get_corner_width();

	ssd->border.tree = lab_wlr_scene_tree_create(ssd->tree);
	wlr_scene_node_set_position(&ssd->border.tree->node, -theme->border_width, 0);

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_border_subtree *subtree = &ssd->border.subtrees[active];
		subtree->tree = lab_wlr_scene_tree_create(ssd->border.tree);
		struct wlr_scene_tree *parent = subtree->tree;
		wlr_scene_node_set_enabled(&parent->node, active);
		float *color = theme->window[active].border_color;

		subtree->left = lab_wlr_scene_rect_create(parent,
			theme->border_width, height, color);
		wlr_scene_node_set_position(&subtree->left->node, 0, 0);

		subtree->right = lab_wlr_scene_rect_create(parent,
			theme->border_width, height, color);
		wlr_scene_node_set_position(&subtree->right->node,
			theme->border_width + width, 0);

		subtree->bottom_curve = lab_wlr_scene_tree_create(parent);
		subtree->bottom_curve_fill = lab_wlr_scene_rect_create(
			subtree->bottom_curve, 0, 0, color);
		wlr_scene_node_set_enabled(&subtree->bottom_curve->node, false);

		subtree->bottom = lab_wlr_scene_rect_create(parent,
			full_width, theme->border_width, color);
		wlr_scene_node_set_position(&subtree->bottom->node,
			0, height);

		subtree->top = lab_wlr_scene_rect_create(parent,
			MAX(width - 2 * corner_width, 0), theme->border_width, color);
		wlr_scene_node_set_position(&subtree->top->node,
			theme->border_width + corner_width,
			-(ssd->titlebar.height + theme->border_width));

		/* Keep logical edge nodes for resize hit targets, not raster strokes. */
		subtree->top->node.raster_hidden = true;
		subtree->bottom->node.raster_hidden = true;
		subtree->left->node.raster_hidden = true;
		subtree->right->node.raster_hidden = true;
		subtree->bottom_curve->node.raster_hidden = true;
		subtree->stroke = lab_wlr_scene_rect_create(parent, width, height, color);
		subtree->stroke->node.input_disabled = true;
	}

	if (view->maximized == VIEW_AXIS_BOTH || view_is_tiled(view)) {
		wlr_scene_node_set_enabled(&ssd->border.tree->node, false);
	}

	if (view->current.width > 0 && view->current.height > 0) {
		/*
		 * The SSD is recreated by a Reconfigure request
		 * thus we may need to handle squared corners.
		 */
		ssd_border_update(ssd);
	}
}

struct wlr_rounded_shape
ssd_rounded_shape(struct ssd *ssd)
{
	struct view *view = ssd->view;
	struct theme *theme = rc.theme;
	int height = view_effective_height(view, /* use_pending */ false);
	int caption = view_titlebar_visible(view) ? ssd->titlebar.height : 0;
	bool outline = view->outline_frame;
	bool rounded = (view_titlebar_visible(view) || outline) && !view->fullscreen
		&& !view->shaded && view->maximized != VIEW_AXIS_BOTH
		&& !ssd_should_be_squared(ssd) && rc.corner_radius > 0
		&& view->current.width > 0 && height > 0;
	int radius = rounded ? MIN(rc.corner_radius,
		MIN((view->current.width + 2 * theme->border_width) / 2,
			height + theme->border_width)) : 0;
	radius = MIN(radius, (height + caption + 2 * theme->border_width) / 2);
	return (struct wlr_rounded_shape){view->current.width, height, radius,
		theme->border_width, outline};
}

void
ssd_border_update(struct ssd *ssd)
{
	if (!ssd) {
		return;
	}
	assert(ssd->border.tree);
	struct view *view = ssd->view;
	ssd->state.was_tiled = view_is_tiled(view);
	ssd->state.was_fullscreen = view->fullscreen;
	ssd->state.was_outline = view->outline_frame;
	struct theme *theme = rc.theme;
	struct wlr_rounded_shape shape = ssd_rounded_shape(ssd);
	int height = shape.height, radius = shape.radius;
	int caption = view_titlebar_visible(view) ? ssd->titlebar.height : 0;
	bool outline = shape.four, rounded = radius > 0;
	pixman_region32_t inner;
	pixman_region32_init(&inner);
	if (outline) {
		rounded_frame_region(&inner, 0, 0, view->current.width, height,
			MAX(radius - theme->border_width, 0));
	} else {
		rounded_frame_region(&inner, 0, -caption, view->current.width, height + caption,
			MAX(radius - theme->border_width, 0));
		pixman_region32_intersect_rect(&inner, &inner, 0, 0, view->current.width, height);
	}
	if (view->content_tree) {
		wlr_scene_tree_set_clip_region(view->content_tree, rounded ? &inner : NULL);
		enum ssd_active_state state = ssd->border.subtrees[SSD_ACTIVE].tree->node.enabled
			? SSD_ACTIVE : SSD_INACTIVE;
		if (rounded && !outline && caption > 0) {
			wlr_scene_tree_set_rounded_frame(ssd->titlebar.subtrees[state].tree,
				ssd->border.tree, view->content_tree, view->current.width, height,
				caption, radius, theme->border_width, theme->window[state].border_color);
		} else {
			wlr_scene_tree_set_rounded(view->content_tree, rounded ? ssd->border.tree : NULL,
				view->current.width, height, radius, theme->border_width, outline,
				theme->window[state].border_color);
		}
	}
	if (ssd->shadow.tree) {
		ssd_shadow_update(ssd);
	}
	/* Full-size hover rectangles must respect the native top corners too. */
	rounded_frame_region(&inner, -theme->border_width,
		-ssd->titlebar.height - theme->border_width,
		view->current.width + 2 * theme->border_width,
		height + ssd->titlebar.height + 2 * theme->border_width, radius);
	wlr_scene_tree_set_clip_region(ssd->titlebar.tree, NULL);
	pixman_region32_translate(&inner, 0, ssd->titlebar.height);
	for (int state = SSD_INACTIVE; state <= SSD_ACTIVE; state++) {
		wlr_scene_tree_set_clip_region(ssd->titlebar.subtrees[state].tree,
			rounded && theme->window_button_icon_size ? &inner : NULL);
	}
	pixman_region32_fini(&inner);
	view->scene_tree->node.frame_reference_root = true;
	for (int active = SSD_INACTIVE; active <= SSD_ACTIVE; active++) {
		struct wlr_scene_node *bar = &ssd->titlebar.subtrees[active].bar->node;
		bar->frame_reference = view->scene_tree;
		bar->frame_client = (struct wlr_fbox){0, ssd->titlebar.height, view->current.width, height};
	}

	if ((view->maximized == VIEW_AXIS_BOTH || view_is_tiled(view))
			&& ssd->border.tree->node.enabled) {
		/* Disable borders on maximize */
		wlr_scene_node_set_enabled(&ssd->border.tree->node, false);
		ssd->margin = ssd_thickness(ssd->view);
	}

	if (view->maximized == VIEW_AXIS_BOTH || view_is_tiled(view)) {
		return;
	} else if (!ssd->border.tree->node.enabled) {
		/* And re-enabled them when unmaximized */
		wlr_scene_node_set_enabled(&ssd->border.tree->node, true);
		ssd->margin = ssd_thickness(ssd->view);
	}

	int width = view->current.width;
	int full_width = width + 2 * theme->border_width;
	int corner_width = ssd_get_corner_width();

	/*
	 * From here on we have to cover the following border scenarios:
	 * Non-tiled (partial border, rounded corners):
	 *    _____________
	 *   o           oox
	 *  |---------------|
	 *  |_______________|
	 *
	 * Tiled (full border, squared corners):
	 *   _______________
	 *  |o           oox|
	 *  |---------------|
	 *  |_______________|
	 *
	 * Tiled or non-tiled with zero title height (full boarder, no title):
	 *   _______________
	 *  |_______________|
	 */

	int side_height = ssd->state.was_squared
		? height + ssd->titlebar.height
		: height;
	int side_y = ssd->state.was_squared
		? -ssd->titlebar.height
		: 0;
	int top_width = ssd->titlebar.height <= 0 || ssd->state.was_squared
		? full_width
		: MAX(width - 2 * corner_width, 0);
	int top_x = ssd->titlebar.height <= 0 || ssd->state.was_squared
		? 0
		: theme->border_width + corner_width;

	int curve_height = MAX(radius, theme->border_width);
	int curve_y = height + theme->border_width - curve_height;
	if (rounded) {
		side_height = MIN(side_height, curve_y);
	}
	pixman_region32_t ring, hole;
	pixman_region32_init(&ring);
	pixman_region32_init(&hole);
	rounded_bottom_region(&ring, 0, 0, full_width,
		height + theme->border_width, radius);
	rounded_bottom_region(&hole, theme->border_width, 0, width, height,
		MAX(radius - theme->border_width, 0));
	if (outline && rounded) {
		curve_y = -theme->border_width;
		curve_height = height + 2 * theme->border_width;
		rounded_frame_region(&ring, 0, curve_y, full_width, curve_height, radius);
		rounded_frame_region(&hole, theme->border_width, 0, width, height,
			MAX(radius - theme->border_width, 0));
	}
	pixman_region32_subtract(&ring, &ring, &hole);

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_border_subtree *subtree = &ssd->border.subtrees[active];
		subtree->stroke->node.frame_reference = view->scene_tree;
		subtree->stroke->node.frame_client = (struct wlr_fbox){0, caption, width, height};
		wlr_scene_rect_set_size(subtree->stroke, width, height + caption);
		wlr_scene_node_set_position(&subtree->stroke->node, theme->border_width, -caption);
		wlr_scene_node_set_frame(&subtree->stroke->node,
			radius, theme->border_width, true, false);
		wlr_scene_node_set_enabled(&subtree->bottom_curve->node, rounded);
		wlr_scene_node_set_enabled(&subtree->bottom->node, !rounded);
		wlr_scene_node_set_enabled(&subtree->left->node, !(outline && rounded));
		wlr_scene_node_set_enabled(&subtree->right->node, !(outline && rounded));
		wlr_scene_node_set_enabled(&subtree->top->node, !(outline && rounded));
		wlr_scene_rect_set_size(subtree->bottom_curve_fill,
			full_width, curve_height);
		wlr_scene_node_set_position(&subtree->bottom_curve_fill->node, 0, curve_y);
		wlr_scene_tree_set_clip_region(subtree->bottom_curve, rounded ? &ring : NULL);

		wlr_scene_rect_set_size(subtree->left,
			theme->border_width, side_height);
		wlr_scene_node_set_position(&subtree->left->node,
			0, side_y);

		wlr_scene_rect_set_size(subtree->right,
			theme->border_width, side_height);
		wlr_scene_node_set_position(&subtree->right->node,
			theme->border_width + width, side_y);

		wlr_scene_rect_set_size(subtree->bottom,
			full_width, theme->border_width);
		wlr_scene_node_set_position(&subtree->bottom->node,
			0, height);

		wlr_scene_rect_set_size(subtree->top,
			top_width, theme->border_width);
		wlr_scene_node_set_position(&subtree->top->node,
			top_x, -(ssd->titlebar.height + theme->border_width));
	}
	pixman_region32_fini(&ring);
	pixman_region32_fini(&hole);
}

void
ssd_border_destroy(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->border.tree);

	wlr_scene_node_destroy(&ssd->border.tree->node);
	ssd->border = (struct ssd_border_scene){0};
}
