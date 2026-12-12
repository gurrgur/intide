// SPDX-License-Identifier: GPL-2.0-only
/*
 * Window drop-shadows: one rect per active state whose color the renderer
 * fades out like the frame blurred by a Gaussian, with the frame itself cut
 * out so translucent windows do not show it. Only the visible ring around
 * the window is shaded.
 */
#include <assert.h>
#include <wlr/types/wlr_scene.h>
#include "common/scene-helpers.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"

static void
set_shadow_geometry(struct ssd *ssd)
{
	struct theme *theme = ssd->theme;
	struct wlr_box frame = ssd_frame_box(ssd);
	float radius = view_frame_corner_radius(ssd->view);

	enum ssd_active_state active;
	FOR_EACH_ACTIVE_STATE(active) {
		struct ssd_shadow_subtree *subtree = &ssd->shadow.subtrees[active];
		if (!subtree->rect) {
			/* Looks like this type of shadow is disabled */
			continue;
		}
		int size = theme->window[active].shadow_size;
		wlr_scene_node_set_position(&subtree->rect->node,
			frame.x - size, frame.y - size);
		/*
		 * Projected like the border (see ssd_reference_client): the
		 * cut-out follows the outline's device pixels, so no unshaded
		 * seam opens and closes beside it as the window moves.
		 */
		ssd_reference_client(ssd, &subtree->rect->node);
		wlr_scene_rect_set_size(subtree->rect,
			frame.width + 2 * size, frame.height + 2 * size);
		struct wlr_fbox shape = { size, size, frame.width, frame.height };
		/* Faded out to about 0.1% at the edge of the rect */
		wlr_scene_rect_set_shadow(subtree->rect, &shape, radius, size / 3.0f);
		/*
		 * A border with a highlight is drawn only next to the window
		 * at 2x and up; its outer pixels show the shadow, not a seam
		 * of unshaded background. Only the window shape is cut out,
		 * and below 2x the shadow reaches a 1 px border too.
		 */
		struct wlr_fbox hole = shape;
		float hole_radius = radius;
		int border = ssd->border.tree && ssd->border.tree->node.enabled
			? rc.theme->border_width : 0;
		if (border > 0 && ssd_border_has_highlight(theme, active)) {
			hole.x += border;
			hole.y += border;
			hole.width -= 2 * border;
			hole.height -= 2 * border;
			hole_radius = MAX(radius - border, 0);
		}
		wlr_scene_rect_set_rounded(subtree->rect, NULL, 0, &hole, hole_radius);
	}
}

void
ssd_shadow_create(struct ssd *ssd)
{
	assert(ssd);
	assert(!ssd->shadow.tree);

	ssd->shadow.tree = lab_wlr_scene_tree_create(ssd->tree);

	struct theme *theme = ssd->theme;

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
		subtree->rect = lab_wlr_scene_rect_create(subtree->tree, 0, 0,
			theme->window[active].shadow_color);
		/* Drop-shadows never catch clicks */
		subtree->rect->node.input_disabled = true;
	}

	ssd_shadow_update(ssd);
}

void
ssd_shadow_update(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->shadow.tree);

	struct view *view = ssd->view;
	struct theme *theme = ssd->theme;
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
	wlr_scene_node_set_enabled(&ssd->shadow.tree->node, show_shadows);
	if (show_shadows) {
		set_shadow_geometry(ssd);
	}
}

void
ssd_shadow_destroy(struct ssd *ssd)
{
	assert(ssd);
	assert(ssd->shadow.tree);

	wlr_scene_node_destroy(&ssd->shadow.tree->node);
	ssd->shadow = (struct ssd_shadow_scene){0};
}
