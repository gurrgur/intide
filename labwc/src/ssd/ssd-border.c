// SPDX-License-Identifier: GPL-2.0-only

#include <assert.h>
#include <wlr/types/wlr_scene.h>
#include "common/macros.h"
#include "common/scene-helpers.h"
#include "config/rcxml.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"

static void
set_outline_pieces(struct wlr_scene_rect *left, struct wlr_scene_rect *right,
		struct wlr_scene_rect *top, struct wlr_scene_rect *bottom,
		struct wlr_scene_rect *corners[4], enum wlr_scene_outline_part part,
		const float thin_color[static 4])
{
	const struct {
		struct wlr_scene_rect *rect;
		enum wlr_scene_outline_side side;
	} pieces[] = {
		{ left, WLR_SCENE_OUTLINE_LEFT },
		{ right, WLR_SCENE_OUTLINE_RIGHT },
		{ top, WLR_SCENE_OUTLINE_TOP },
		{ bottom, WLR_SCENE_OUTLINE_BOTTOM },
		{ corners[0], WLR_SCENE_OUTLINE_CORNER },
		{ corners[1], WLR_SCENE_OUTLINE_CORNER },
		{ corners[2], WLR_SCENE_OUTLINE_CORNER },
		{ corners[3], WLR_SCENE_OUTLINE_CORNER },
	};
	for (size_t i = 0; i < ARRAY_SIZE(pieces); i++) {
		pieces[i].rect->outline_side = pieces[i].side;
		pieces[i].rect->outline_part = part;
		wlr_scene_rect_set_outline_thin_color(pieces[i].rect, thin_color);
	}
}

bool
ssd_border_has_highlight(const struct theme *theme, enum ssd_active_state active)
{
	return theme->window[active].border_inner_color[3] > 0
		|| theme->window[active].border_inner_thin_color[3] > 0;
}

/*
 * The highlight: 1 px rects just inside the window edge, drawn in part,
 * or as one device pixel in the thin colour below 2x
 */
static void
create_highlights(struct ssd *ssd)
{
	struct theme *theme = ssd->theme;
	if (!ssd_border_has_highlight(theme, SSD_ACTIVE)
			&& !ssd_border_has_highlight(theme, SSD_INACTIVE)) {
		return;
	}
	struct ssd_border_scene *border = &ssd->border;
	border->highlight_tree = lab_wlr_scene_tree_create(ssd->view->scene_tree);
	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_highlight_subtree *subtree = &border->highlights[active];
		subtree->tree = lab_wlr_scene_tree_create(border->highlight_tree);
		wlr_scene_node_set_enabled(&subtree->tree->node, active);
		float *color = theme->window[active].border_inner_color;
		struct wlr_scene_rect **rects[] = { &subtree->left, &subtree->right,
			&subtree->top, &subtree->bottom, &subtree->corners[0],
			&subtree->corners[1], &subtree->corners[2], &subtree->corners[3] };
		for (size_t i = 0; i < ARRAY_SIZE(rects); i++) {
			*rects[i] = lab_wlr_scene_rect_create(subtree->tree, 0, 0, color);
			(*rects[i])->node.input_disabled = true;
		}
		set_outline_pieces(subtree->left, subtree->right, subtree->top,
			subtree->bottom, subtree->corners, WLR_SCENE_OUTLINE_EDGE,
			theme->window[active].border_inner_thin_color);
	}
}

void
ssd_border_set_active(struct ssd *ssd, bool active)
{
	if (!ssd->border.highlight_tree) {
		return;
	}
	enum ssd_active_state state;
	FOR_EACH_ACTIVE_STATE(state) {
		wlr_scene_node_set_enabled(
			&ssd->border.highlights[state].tree->node, active == state);
	}
}

void
ssd_border_create(struct ssd *ssd)
{
	assert(ssd);
	assert(!ssd->border.tree);

	struct view *view = ssd->view;
	struct theme *theme = ssd->theme;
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

		subtree->bottom = lab_wlr_scene_rect_create(parent,
			full_width, theme->border_width, color);
		wlr_scene_node_set_position(&subtree->bottom->node,
			0, height);

		subtree->top = lab_wlr_scene_rect_create(parent,
			MAX(width - 2 * corner_width, 0), theme->border_width, color);
		wlr_scene_node_set_position(&subtree->top->node,
			theme->border_width + corner_width,
			-(ssd->titlebar.height + theme->border_width));

		for (int i = 0; i < 4; i++) {
			subtree->corners[i] = lab_wlr_scene_rect_create(parent, 0, 0, color);
			wlr_scene_node_set_enabled(&subtree->corners[i]->node, false);
		}
		/*
		 * With a highlight, a border 2+ device pixels thick keeps
		 * only its half next to the window, which the highlight on
		 * the window's edge pixels meets without a gap.
		 */
		bool highlight = theme->window[active].border_inner_color[3] > 0;
		set_outline_pieces(subtree->left, subtree->right, subtree->top,
			subtree->bottom, subtree->corners, highlight
				? WLR_SCENE_OUTLINE_NEAR : WLR_SCENE_OUTLINE_WHOLE,
			theme->window[active].border_thin_color);
	}
	create_highlights(ssd);

	/* Maximized and tiled windows have no border, as on Windows. */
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

/*
 * Let a decoration node follow the client's projected edges at fractional
 * scales: a native-size client buffer may round differently from logical
 * coordinates, which would leave a one-pixel gap or overlap. Outside the
 * client, decoration thickness is floored to whole device pixels.
 */
void
ssd_reference_client(struct ssd *ssd, struct wlr_scene_node *node)
{
	struct view *view = ssd->view;
	double x = 0, y = 0;
	for (struct wlr_scene_node *n = node; n && n != &view->scene_tree->node;
			n = n->parent ? &n->parent->node : NULL) {
		x += n->x;
		y += n->y;
	}
	view->scene_tree->node.frame_reference_root = true;
	node->frame_reference = view->scene_tree;
	node->frame_client = (struct wlr_fbox){ -x, -y, view->current.width,
		view_effective_height(view, /* use_pending */ false) };
	/* Caption and border thickness are floored separately to device pixels. */
	node->frame_caption = ssd->titlebar.height;
}

static void
border_update(struct ssd *ssd)
{
	struct view *view = ssd->view;
	ssd->state.was_tiled = view_is_tiled(view);
	ssd->state.was_fullscreen = view->fullscreen;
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

	struct theme *theme = ssd->theme;

	int width = view->current.width;
	int height = view_effective_height(view, /* use_pending */ false);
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

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_border_subtree *subtree = &ssd->border.subtrees[active];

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
}

/*
 * Edges reference the client from their final positions: update_corners()
 * moves them, and a stale offset misses the client buffer, so the edges fell
 * back to plain rounding (1 or 2 px at 1.5x, changing as the window moves).
 */
static void
reference_edges(struct ssd *ssd)
{
	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_border_subtree *subtree = &ssd->border.subtrees[active];
		ssd_reference_client(ssd, &subtree->left->node);
		ssd_reference_client(ssd, &subtree->right->node);
		ssd_reference_client(ssd, &subtree->bottom->node);
		ssd_reference_client(ssd, &subtree->top->node);
		for (int i = 0; i < 4; i++) {
			ssd_reference_client(ssd, &subtree->corners[i]->node);
		}
	}
}

/*
 * Rounded frames: shorten the straight edges by the corner radius and draw
 * each corner as a small rect the renderer clips to the frame's outline and
 * the inside of the frame. Only the corner squares use the rounded shader.
 */
static void
update_corners(struct ssd *ssd)
{
	struct view *view = ssd->view;
	int border = rc.theme->border_width;
	struct wlr_box frame = ssd_frame_box(ssd);
	int radius = MIN(view_frame_corner_radius(view),
		MIN(frame.width, frame.height) / 2);
	bool rounded = radius > 0 && ssd->border.tree->node.enabled;

	/* Border-tree coordinates: the tree sits at (-border, 0) */
	frame.x += border;
	struct wlr_fbox outer = { 0, 0, frame.width, frame.height };
	struct wlr_fbox inner = { border, border,
		frame.width - 2 * border, frame.height - 2 * border };
	int corner_x[4] = { frame.x, frame.x + frame.width - radius,
		frame.x, frame.x + frame.width - radius };
	int corner_y[4] = { frame.y, frame.y,
		frame.y + frame.height - radius, frame.y + frame.height - radius };

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_border_subtree *subtree = &ssd->border.subtrees[active];
		for (int i = 0; i < 4; i++) {
			wlr_scene_node_set_enabled(&subtree->corners[i]->node, rounded);
		}
		if (!rounded) {
			continue;
		}
		/* Shorten each edge where it meets a corner */
		struct wlr_scene_rect *sides[2] = { subtree->left, subtree->right };
		for (int i = 0; i < 2; i++) {
			struct wlr_scene_node *node = &sides[i]->node;
			int y1 = MAX(node->y, frame.y + radius);
			int y2 = MIN(node->y + sides[i]->height,
				frame.y + frame.height - radius);
			wlr_scene_node_set_position(node, node->x, y1);
			wlr_scene_rect_set_size(sides[i], border, MAX(y2 - y1, 0));
		}
		struct wlr_scene_rect *ends[2] = { subtree->top, subtree->bottom };
		for (int i = 0; i < 2; i++) {
			struct wlr_scene_node *node = &ends[i]->node;
			int x1 = MAX(node->x, frame.x + radius);
			int x2 = MIN(node->x + ends[i]->width,
				frame.x + frame.width - radius);
			wlr_scene_node_set_position(node, x1, node->y);
			wlr_scene_rect_set_size(ends[i], MAX(x2 - x1, 0), border);
		}
		for (int i = 0; i < 4; i++) {
			struct wlr_scene_rect *corner = subtree->corners[i];
			wlr_scene_node_set_position(&corner->node, corner_x[i], corner_y[i]);
			wlr_scene_rect_set_size(corner, radius, radius);
			int dx = frame.x - corner_x[i], dy = frame.y - corner_y[i];
			struct wlr_fbox clip = outer, hole = inner;
			clip.x += dx; clip.y += dy;
			hole.x += dx; hole.y += dy;
			wlr_scene_rect_set_rounded(corner, &clip, radius,
				&hole, MAX(radius - border, 0));
		}
	}
}

/* Follow the window shape: its edges, and its rounded corners */
static void
update_highlights(struct ssd *ssd)
{
	struct wlr_scene_tree *tree = ssd->border.highlight_tree;
	if (!tree) {
		return;
	}
	bool shown = ssd->border.tree->node.enabled;
	wlr_scene_node_set_enabled(&tree->node, shown);
	if (!shown) {
		return;
	}
	/* Above the window content, which may be created after the SSD */
	wlr_scene_node_raise_to_top(&tree->node);

	int border = rc.theme->border_width;
	struct wlr_box frame = ssd_frame_box(ssd);
	int radius = MIN(view_frame_corner_radius(ssd->view),
		MIN(frame.width, frame.height) / 2);
	int r = radius > 0 ? MAX(radius - border, 0) : 0;
	/* The window shape, in view coordinates */
	struct wlr_box win = { frame.x + border, frame.y + border,
		frame.width - 2 * border, frame.height - 2 * border };
	int corner_x[4] = { win.x, win.x + win.width - r, win.x, win.x + win.width - r };
	int corner_y[4] = { win.y, win.y, win.y + win.height - r, win.y + win.height - r };

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_highlight_subtree *subtree = &ssd->border.highlights[active];
		wlr_scene_node_set_position(&subtree->left->node, win.x, win.y + r);
		wlr_scene_rect_set_size(subtree->left, 1, MAX(win.height - 2 * r, 0));
		wlr_scene_node_set_position(&subtree->right->node,
			win.x + win.width - 1, win.y + r);
		wlr_scene_rect_set_size(subtree->right, 1, MAX(win.height - 2 * r, 0));
		wlr_scene_node_set_position(&subtree->top->node, win.x + r, win.y);
		wlr_scene_rect_set_size(subtree->top, MAX(win.width - 2 * r, 0), 1);
		wlr_scene_node_set_position(&subtree->bottom->node,
			win.x + r, win.y + win.height - 1);
		wlr_scene_rect_set_size(subtree->bottom, MAX(win.width - 2 * r, 0), 1);
		for (int i = 0; i < 4; i++) {
			struct wlr_scene_rect *corner = subtree->corners[i];
			wlr_scene_node_set_enabled(&corner->node, r > 0);
			if (r <= 0) {
				continue;
			}
			wlr_scene_node_set_position(&corner->node, corner_x[i], corner_y[i]);
			wlr_scene_rect_set_size(corner, r, r);
			struct wlr_fbox clip = { win.x - corner_x[i], win.y - corner_y[i],
				win.width, win.height };
			struct wlr_fbox hole = { clip.x + 1, clip.y + 1,
				clip.width - 2, clip.height - 2 };
			wlr_scene_rect_set_rounded(corner, &clip, r, &hole, MAX(r - 1, 0));
		}
		struct wlr_scene_rect *rects[] = { subtree->left, subtree->right,
			subtree->top, subtree->bottom, subtree->corners[0],
			subtree->corners[1], subtree->corners[2], subtree->corners[3] };
		for (size_t i = 0; i < ARRAY_SIZE(rects); i++) {
			ssd_reference_client(ssd, &rects[i]->node);
		}
	}
}

void
ssd_border_update(struct ssd *ssd)
{
	if (!ssd) {
		return;
	}
	assert(ssd->border.tree);
	border_update(ssd);
	update_corners(ssd);
	reference_edges(ssd);
	update_highlights(ssd);
	ssd_update_rounding(ssd);
}

void
ssd_border_destroy(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->border.tree);

	wlr_scene_node_destroy(&ssd->border.tree->node);
	if (ssd->border.highlight_tree) {
		wlr_scene_node_destroy(&ssd->border.highlight_tree->node);
	}
	ssd->border = (struct ssd_border_scene){0};
}
