// SPDX-License-Identifier: GPL-2.0-only

#include <assert.h>
#include <wlr/types/wlr_scene.h>
#include "config/rcxml.h"
#include "common/list.h"
#include "common/macros.h"
#include "common/mem.h"
#include "common/scene-helpers.h"
#include "node.h"
#include "scaled-buffer/scaled-icon-buffer.h"
#include "scaled-buffer/scaled-img-buffer.h"
#include "ssd.h"
#include "ssd-internal.h"

/* Internal API */

struct ssd_button *
attach_ssd_button(struct wl_list *button_parts, enum lab_node_type type,
		struct wlr_scene_tree *parent,
		struct lab_img *imgs[LAB_BS_ALL + 1],
		int x, int y, struct view *view)
{
	struct wlr_scene_tree *root = lab_wlr_scene_tree_create(parent);
	wlr_scene_node_set_position(&root->node, x, y);

	assert(node_type_contains(LAB_NODE_BUTTON, type));
	struct ssd_button *button = znew(*button);
	button->node = &root->node;
	button->type = type;
	node_descriptor_create(&root->node, type, view, button);
	wl_list_append(button_parts, &button->link);

	int button_width = rc.theme->window_button_width;
	int button_height = rc.theme->window_button_icon_size
		? ssd_titlebar_height(view) : rc.theme->window_button_height;
	/* Hitbox and full-caption hover background are independent of glyph size. */
	float invisible[4] = { 0, 0, 0, 0 };
	lab_wlr_scene_rect_create(root, button_width, button_height, invisible);
	if (rc.theme->window_button_icon_size) {
		button->hover_bg = lab_wlr_scene_rect_create(root,
			button_width, button_height, rc.theme->window_button_hover_bg_color);
		wlr_scene_node_set_enabled(&button->hover_bg->node, false);
	}

	/* Icons */
	/*
	 * Ensure a small amount of horizontal padding within the button
	 * area (2px on each side with the default 26px button width).
	 * A new theme setting could be added to configure this. Using
	 * an existing setting (padding.width or window.button.spacing)
	 * was considered, but these settings have distinct purposes
	 * already and are zero by default.
	 */
	int icon_padding = button_width / 10;

	if (type == LAB_NODE_BUTTON_WINDOW_ICON) {
		/* App icons stay 16px; the 10px metric applies to caption glyphs. */
		int app_size = rc.theme->window_button_icon_size ? MIN(16, button_height) : 0;
		struct scaled_icon_buffer *icon_buffer =
			scaled_icon_buffer_create(root, app_size ? app_size : button_width
				- 2 * icon_padding, app_size ? app_size : button_height);
		assert(icon_buffer);
		struct wlr_scene_node *icon_node = &icon_buffer->scene_buffer->node;
		scaled_icon_buffer_set_view(icon_buffer, view);
		wlr_scene_node_set_position(icon_node,
			app_size ? (button_width - app_size) / 2 : icon_padding,
			app_size ? (button_height - app_size) / 2 : 0);
		button->window_icon = icon_buffer;
	} else {
		for (uint8_t state_set = LAB_BS_DEFAULT;
				state_set <= LAB_BS_ALL; state_set++) {
			if (!imgs[state_set]) {
				continue;
			}
			int size = rc.theme->window_button_icon_size;
			struct scaled_img_buffer *img_buffer = scaled_img_buffer_create(
				root, imgs[state_set], size ? size : button_width,
				size ? size : button_height);
			assert(img_buffer);
			struct wlr_scene_node *icon_node = &img_buffer->scene_buffer->node;
			if (size) {
				wlr_scene_node_set_position(icon_node,
					(button_width - size) / 2, (button_height - size) / 2);
			}
			wlr_scene_node_set_enabled(icon_node, false);
			button->img_buffers[state_set] = img_buffer;
		}
		/* Initially show non-hover, non-toggled, unrounded variant */
		wlr_scene_node_set_enabled(
			&button->img_buffers[LAB_BS_DEFAULT]->scene_buffer->node, true);
	}

	return button;
}

/* called from node descriptor destroy */
void ssd_button_free(struct ssd_button *button)
{
	wl_list_remove(&button->link);
	free(button);
}
