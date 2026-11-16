// SPDX-License-Identifier: GPL-2.0-only

#include <assert.h>
#include <string.h>
#include <wlr/types/wlr_scene.h>
#include "buffer.h"
#include "common/scene-helpers.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"

/*
 * Implements point_accepts_input for a buffer which never accepts input
 * because drop-shadows should never catch clicks!
 */
static bool
never_accepts_input(struct wlr_scene_buffer *buffer, double *sx, double *sy)
{
	return false;
}

/*
 * Setup transform and scale for shadow corner buffers. Cropping is applied if
 * the window is short or narrow enough that corners would overlap, the amount
 * to crop is controlled by vertical_overlap and horizontal_overlap.
 */
static void
corner_scale_crop(struct wlr_scene_buffer *buffer, int horizontal_overlap,
		int vertical_overlap, int corner_size)
{
	int width = MAX(corner_size - horizontal_overlap, 0);
	int height = MAX(corner_size - vertical_overlap, 0);
	struct wlr_fbox src_box = {
		.x = horizontal_overlap,
		.y = vertical_overlap,
		.width = width,
		.height = height,
	};
	wlr_scene_buffer_set_source_box(buffer, &src_box);
	wlr_scene_buffer_set_dest_size(buffer, width, height);
}

/*
 * Set the position, scaling, and visibility for a single part of a window
 * drop-shadow.
 */
static void
set_shadow_parts_geometry(struct ssd_shadow_subtree *subtree,
		int width, int height, int titlebar_height, int corner_size,
		int inset, int visible_shadow_width, int bottom_inset)
{
	/*
	 * If the shadow inset is greater than half the overall window height
	 * or width (eg. because the window is shaded or because we have a
	 * small window with massive shadows) then the corners would overlap
	 * which looks horrible.  To avoid this, when the window is too narrow
	 * or short we hide the edges on that axis and clip off the portion of
	 * the corners which would overlap.  This does produce slight
	 * aberrations in the shadow shape where corners meet but it's not too
	 * noticeable.
	 */
	bool show_topbottom = width > inset * 2;
	bool show_sides = height > inset * 2;
	/* These values are the overlap on each corner (half total overlap) */
	int horizontal_overlap = MAX(0, inset - width / 2);
	int vertical_overlap = MAX(0, inset - height / 2);

	/*
	 * If window width or height is odd then making the corners equally
	 * sized when the edge is hidden would leave a single pixel gap
	 * between the corners. Showing a single pixel edge between clipped
	 * corners looks bad because the edge-piece doesn't match up with the
	 * corners after the corners are clipped. So fill the gap by making
	 * the top-left and bottom-right corners one pixel wider (if the width
	 * is odd) or taller (if the height is odd).
	 */
	int horizontal_overlap_downsized = horizontal_overlap;
	if (horizontal_overlap > 0) {
		horizontal_overlap_downsized -= width % 2;
	}
	int vertical_overlap_downsized = vertical_overlap;
	if (vertical_overlap > 0) {
		vertical_overlap_downsized -= height % 2;
	}

	int x;
	int y;

	int bx = MAX(0, bottom_inset - width / 2);
	int by = MAX(0, bottom_inset - height / 2);
	int bx_small = bx > 0 ? bx - width % 2 : bx;
	int by_small = by > 0 ? by - height % 2 : by;
	int bottom_size = visible_shadow_width + bottom_inset;
	x = width - bottom_inset + bx_small;
	y = -titlebar_height + height - bottom_inset + by_small;
	wlr_scene_node_set_position(&subtree->bottom_right->node, x, y);
	corner_scale_crop(subtree->bottom_right, bx_small, by_small, bottom_size);

	x = -visible_shadow_width;
	y = -titlebar_height + height - bottom_inset + by;
	wlr_scene_node_set_position(&subtree->bottom_left->node, x, y);
	corner_scale_crop(subtree->bottom_left, bx, by, bottom_size);

	x = -visible_shadow_width;
	y = -titlebar_height - visible_shadow_width;
	wlr_scene_node_set_position(&subtree->top_left->node, x, y);
	corner_scale_crop(subtree->top_left, horizontal_overlap_downsized,
		vertical_overlap_downsized, corner_size);

	x = width - inset + horizontal_overlap;
	y = -titlebar_height - visible_shadow_width;
	wlr_scene_node_set_position(&subtree->top_right->node, x, y);
	corner_scale_crop(subtree->top_right, horizontal_overlap,
		vertical_overlap, corner_size);

	x = width;
	y = -titlebar_height + inset;
	wlr_scene_node_set_position(&subtree->right->node, x, y);
	wlr_scene_buffer_set_dest_size(subtree->right,
		visible_shadow_width, MAX(height - inset - bottom_inset, 0));
	wlr_scene_node_set_enabled(&subtree->right->node, show_sides);

	x = bottom_inset;
	y = -titlebar_height + height;
	wlr_scene_node_set_position(&subtree->bottom->node, x, y);
	wlr_scene_buffer_set_dest_size(subtree->bottom,
		MAX(width - 2 * bottom_inset, 0), visible_shadow_width);
	wlr_scene_node_set_enabled(&subtree->bottom->node, width > 2 * bottom_inset);

	x = -visible_shadow_width;
	y = -titlebar_height + inset;
	wlr_scene_node_set_position(&subtree->left->node, x, y);
	wlr_scene_buffer_set_dest_size(subtree->left,
		visible_shadow_width, MAX(height - inset - bottom_inset, 0));
	wlr_scene_node_set_enabled(&subtree->left->node, show_sides);

	x = inset;
	y = -titlebar_height - visible_shadow_width;
	wlr_scene_node_set_position(&subtree->top->node, x, y);
	wlr_scene_buffer_set_dest_size(subtree->top,
		MAX(width - 2 * inset, 0), visible_shadow_width);
	wlr_scene_node_set_enabled(&subtree->top->node, show_topbottom);
}

/* Cache at most two logical 1x corner images per state and shape/material. */
#define SHADOW_MAX_SIDE 512
static struct lab_data_buffer *
rounded_shadow_buffer(const struct wlr_rounded_shape *shape,
		const struct wlr_rounded_shadow *material, int inset, bool top)
{
	int64_t extent = (int64_t)material->size + inset;
	if (material->size < 0 || material->inset < 0 ||
			extent < 1 || extent > SHADOW_MAX_SIDE) return NULL;
	int side = extent;
	struct lab_data_buffer *buf = buffer_create_cairo(side, side, 1);
	if (!buf) return NULL;
	double axis[SHADOW_MAX_SIDE];
	for (int i = 0; i < side; i++) {
		axis[i] = wlr_rounded_shadow_axis(material, inset - i - .5);
	}
	for (int y = 0; y < side; y++) {
		uint8_t *row = (uint8_t *)buf->data + y * buf->stride;
		for (int x = 0; x < side; x++) {
			double px = (double)shape->width - inset + x + .5;
			double py = top ? inset - y - .5 : (double)shape->height - inset + y + .5;
			uint8_t rgba[4] = {0};
			/* Short native clients let bottom inset reach the caption interior. */
			bool caption = !shape->four && py < 0 && px >= 0 && px < shape->width;
			if (!caption && !wlr_rounded_client(shape, px, py)) {
				wlr_rounded_shadow_color(material, axis[x] * axis[y], rgba);
			}
			row[4*x] = rgba[2]; row[4*x+1] = rgba[1];
			row[4*x+2] = rgba[0]; row[4*x+3] = rgba[3];
		}
	}
	return buf;
}

static bool
update_corner_buffers(struct ssd_shadow_subtree *subtree,
		const struct wlr_rounded_shape *shape, const struct wlr_rounded_shadow *material)
{
	int inset = MAX(material->inset, shape->radius);
	struct wlr_rounded_shape key = *shape;
	/* Beyond this bound neither opposite edge nor radius clamp reaches a corner. */
	int64_t limit = 2 * ((int64_t)inset + shape->radius);
	if (shape->border >= 0 && limit > 0) {
		key.width = MIN((int64_t)shape->width, limit);
		key.height = MIN((int64_t)shape->height, limit);
	}
	if (subtree->rounded_bottom && subtree->shape.width == key.width &&
			subtree->shape.height == key.height && subtree->shape.radius == shape->radius &&
			subtree->shape.border == shape->border && subtree->shape.four == shape->four &&
			memcmp(&subtree->material, material, sizeof(*material)) == 0) return true;
	struct lab_data_buffer *bottom = rounded_shadow_buffer(shape, material, inset, false);
	struct lab_data_buffer *top = shape->four ? rounded_shadow_buffer(shape, material, inset, true) : NULL;
	if (!bottom || (shape->four && !top)) {
		if (bottom) wlr_buffer_drop(&bottom->base);
		if (top) wlr_buffer_drop(&top->base);
		return false;
	}
	wlr_scene_buffer_set_buffer(subtree->bottom_left, &bottom->base);
	wlr_scene_buffer_set_buffer(subtree->bottom_right, &bottom->base);
	if (top) {
		wlr_scene_buffer_set_buffer(subtree->top_left, &top->base);
		wlr_scene_buffer_set_buffer(subtree->top_right, &top->base);
	}
	if (subtree->rounded_bottom) wlr_buffer_drop(&subtree->rounded_bottom->base);
	if (subtree->rounded_top) wlr_buffer_drop(&subtree->rounded_top->base);
	subtree->rounded_bottom = bottom;
	subtree->rounded_top = top;
	subtree->shape = key;
	subtree->material = *material;
	subtree->inset = inset;
	return true;
}

static void
set_static_shadow_buffer(struct wlr_scene_buffer *buffer, struct wlr_buffer *image)
{
	/* Theme images are immutable; rebinding would drop textures and damage pixels. */
	if (buffer->buffer != image) {
		wlr_scene_buffer_set_buffer(buffer, image);
	}
}

static bool
set_shadow_geometry(struct ssd *ssd)
{
	struct view *view = ssd->view;
	struct theme *theme = rc.theme;
	int titlebar_height = ssd->titlebar.height;
	int width = view->current.width;
	int height = view_effective_height(view, false) + titlebar_height;

	struct wlr_rounded_shape shape = ssd_rounded_shape(ssd);
	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_shadow_subtree *subtree = &ssd->shadow.subtrees[active];
		if (!subtree->tree) {
			/* Looks like this type of shadow is disabled */
			continue;
		}

		int visible_shadow_width = theme->window[active].shadow_size;
		/* inset as a proportion of shadow width */
		double inset_proportion = SSD_SHADOW_INSET;
		/* inset in actual pixels */
		int inset = inset_proportion * (double)visible_shadow_width;

		/*
		 * Total size of corner buffers including inset and visible
		 * portion.  Top and bottom are the same size (only the cutout
		 * is different).  The buffers are square so width == height.
		 */
		int corner_size =
			theme->window[active].shadow_corner_top->logical_height;

		int bottom_inset = inset;
		if (shape.radius > 0) {
			struct wlr_rounded_shadow material = {.size = visible_shadow_width, .inset = inset};
			memcpy(material.color, theme->window[active].shadow_color, sizeof(material.color));
			if (!update_corner_buffers(subtree, &shape, &material)) return false;
			bottom_inset = subtree->inset;
			if (!shape.four) {
				set_static_shadow_buffer(subtree->top_left, &theme->window[active].shadow_corner_top->base);
				set_static_shadow_buffer(subtree->top_right, &theme->window[active].shadow_corner_top->base);
			}
			if (shape.four) {
				inset = bottom_inset;
				corner_size = visible_shadow_width + inset;
			}
		} else {
			subtree->shape.radius = 0;
			set_static_shadow_buffer(subtree->bottom_left, &theme->window[active].shadow_corner_bottom->base);
			set_static_shadow_buffer(subtree->bottom_right, &theme->window[active].shadow_corner_bottom->base);
			set_static_shadow_buffer(subtree->top_left, &theme->window[active].shadow_corner_top->base);
			set_static_shadow_buffer(subtree->top_right, &theme->window[active].shadow_corner_top->base);
		}
		set_shadow_parts_geometry(subtree, width, height,
			titlebar_height, corner_size, inset,
			visible_shadow_width, bottom_inset);
	}
	return true;
}

static struct wlr_scene_buffer *
make_shadow(struct view *view,
	struct wlr_scene_tree *parent, struct wlr_buffer *buf,
	enum wl_output_transform tx)
{
	struct wlr_scene_buffer *scene_buf =
		lab_wlr_scene_buffer_create(parent, buf);
	wlr_scene_buffer_set_transform(scene_buf, tx);
	scene_buf->point_accepts_input = never_accepts_input;
	/*
	 * Pixman has odd behaviour with bilinear filtering on buffers only one
	 * pixel wide/tall. Use nearest-neighbour scaling to workaround.
	 */
	scene_buf->filter_mode = WLR_SCALE_FILTER_NEAREST;
	return scene_buf;
}

void
ssd_shadow_create(struct ssd *ssd)
{
	assert(ssd);
	assert(!ssd->shadow.tree);

	ssd->shadow.tree = lab_wlr_scene_tree_create(ssd->tree);

	struct theme *theme = rc.theme;
	struct view *view = ssd->view;

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_shadow_subtree *subtree = &ssd->shadow.subtrees[active];

		if (!rc.shadows_enabled) {
			/* Shadows are globally disabled */
			continue;
		}
		if (theme->window[active].shadow_size == 0) {
			/* Window shadows are disabled */
			continue;
		}

		subtree->tree = lab_wlr_scene_tree_create(ssd->shadow.tree);
		struct wlr_scene_tree *parent = subtree->tree;
		struct wlr_buffer *corner_top_buffer =
			&theme->window[active].shadow_corner_top->base;
		struct wlr_buffer *corner_bottom_buffer =
			&theme->window[active].shadow_corner_bottom->base;
		struct wlr_buffer *edge_buffer =
			&theme->window[active].shadow_edge->base;

		subtree->bottom_right = make_shadow(view, parent,
			corner_bottom_buffer, WL_OUTPUT_TRANSFORM_NORMAL);
		subtree->bottom_left = make_shadow(view, parent,
			corner_bottom_buffer, WL_OUTPUT_TRANSFORM_FLIPPED);
		subtree->top_left = make_shadow(view, parent,
			corner_top_buffer, WL_OUTPUT_TRANSFORM_180);
		subtree->top_right = make_shadow(view, parent,
			corner_top_buffer, WL_OUTPUT_TRANSFORM_FLIPPED_180);
		subtree->right = make_shadow(view, parent,
			edge_buffer, WL_OUTPUT_TRANSFORM_NORMAL);
		subtree->bottom = make_shadow(view, parent,
			edge_buffer, WL_OUTPUT_TRANSFORM_90);
		subtree->left = make_shadow(view, parent,
			edge_buffer, WL_OUTPUT_TRANSFORM_180);
		subtree->top = make_shadow(view, parent,
			edge_buffer, WL_OUTPUT_TRANSFORM_270);
	}

	ssd_shadow_update(ssd);
}

void
ssd_shadow_update(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->shadow.tree);

	struct view *view = ssd->view;
	struct theme *theme = rc.theme;
	bool maximized = view->maximized == VIEW_AXIS_BOTH;
	bool tiled_shadows = false;
	if (rc.shadows_on_tiled) {
		if (rc.gap >= theme->window[SSD_ACTIVE].shadow_size
				&& rc.gap >= theme->window[SSD_INACTIVE].shadow_size) {
			tiled_shadows = true;
		} else {
			wlr_log(WLR_INFO, "gap size < shadow_size, ignore rc.shadows_ontiled");
		}
	};
	bool show_shadows = rc.shadows_enabled && !maximized
		&& (!view_is_tiled(ssd->view) || tiled_shadows);
	if (show_shadows && !set_shadow_geometry(ssd)) show_shadows = false;
	wlr_scene_node_set_enabled(&ssd->shadow.tree->node, show_shadows);
	if (view->content_tree) {
		enum ssd_active_state state = ssd->border.subtrees[SSD_ACTIVE].tree &&
			ssd->border.subtrees[SSD_ACTIVE].tree->node.enabled ? SSD_ACTIVE : SSD_INACTIVE;
		struct ssd_shadow_subtree *subtree = &ssd->shadow.subtrees[state];
		struct wlr_rounded_shadow material = {
			.size = theme->window[state].shadow_size,
			.inset = theme->window[state].shadow_size * SSD_SHADOW_INSET,
		};
		memcpy(material.color, theme->window[state].shadow_color, sizeof(material.color));
		wlr_scene_tree_set_rounded_shadow(view->content_tree,
			show_shadows && material.size > 0 && subtree->tree && subtree->tree->node.enabled
				? ssd->shadow.tree : NULL, &material);
	}
}

void
ssd_shadow_destroy(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->shadow.tree);

	wlr_scene_node_destroy(&ssd->shadow.tree->node);
	for (int i = 0; i < 2; i++) {
		struct ssd_shadow_subtree *s = &ssd->shadow.subtrees[i];
		if (s->rounded_bottom) wlr_buffer_drop(&s->rounded_bottom->base);
		if (s->rounded_top) wlr_buffer_drop(&s->rounded_top->base);
	}
	ssd->shadow = (struct ssd_shadow_scene){0};
}
