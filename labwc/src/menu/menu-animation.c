// SPDX-License-Identifier: GPL-2.0-only
/*
 * Menu and popup fades, like Windows 10 and KWin's kinetic "fading popups":
 * 200 ms with an ease-out cubic curve, for labwc's menus and for client
 * popups (context and menubar menus, combo boxes, tooltips). A popup fades
 * in from 20% opacity. Closing fades a snapshot out from 80%, so the popup
 * is released at once and the fade costs one offscreen render. Snapshots
 * sit above the root-level tree holding the popup, so a menu and its
 * submenus closing together fade separately. Fades advance once per output
 * repaint, right before the composite, like window animations.
 */
#include "menu/menu-animation.h"
#include <assert.h>
#include <stdlib.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_scene.h>
#include "common/list.h"
#include "common/mem.h"
#include "common/window-motion.h"
#include "labwc.h"
#include "output.h"
#include "window-animation.h"

#define MENU_FADE_MS 200.0
#define MENU_FADE_IN_FROM 0.2f
#define MENU_FADE_OUT_FROM 0.8f

struct menu_fade {
	struct wl_list link; /* fades */
	bool closing, started;
	struct timespec start;
	struct wlr_scene_tree *tree;     /* opening: the menu itself */
	struct wlr_scene_buffer *buffer; /* closing: its snapshot */
	struct wlr_output *output;       /* whose repaints drive the fade */
	struct wlr_renderer *renderer;   /* closing: owns the snapshot */
	struct wl_listener node_destroy, output_destroy, renderer_destroy;
};

static struct wl_list fades = WL_LIST_INIT(&fades);

static void
end(struct menu_fade *fade)
{
	wl_list_remove(&fade->link);
	wl_list_remove(&fade->output_destroy.link);
	if (fade->tree) {
		wl_list_remove(&fade->node_destroy.link);
		wlr_scene_tree_set_opacity(fade->tree, 1);
	}
	if (fade->buffer) {
		wl_list_remove(&fade->node_destroy.link);
		wlr_scene_node_destroy(&fade->buffer->node);
	}
	if (fade->renderer) {
		wl_list_remove(&fade->renderer_destroy.link);
	}
	free(fade);
}

static void
handle_node_destroy(struct wl_listener *listener, void *data)
{
	struct menu_fade *fade = wl_container_of(listener, fade, node_destroy);
	wl_list_remove(&fade->node_destroy.link);
	fade->tree = NULL;
	fade->buffer = NULL;
	end(fade);
}

static void
handle_output_destroy(struct wl_listener *listener, void *data)
{
	struct menu_fade *fade = wl_container_of(listener, fade, output_destroy);
	end(fade);
}

static void
handle_renderer_destroy(struct wl_listener *listener, void *data)
{
	struct menu_fade *fade = wl_container_of(listener, fade, renderer_destroy);
	end(fade);
}

/* The output a menu at layout (@x, @y) is shown on, NULL if none */
static struct wlr_output *
output_at(double x, double y)
{
	struct output *output = output_nearest_to(x, y);
	return output_is_usable(output) ? output->wlr_output : NULL;
}

static struct menu_fade *
fade_create(struct wlr_output *output, struct wlr_scene_node *node)
{
	struct menu_fade *fade = znew(*fade);
	fade->output = output;
	fade->output_destroy.notify = handle_output_destroy;
	wl_signal_add(&output->events.destroy, &fade->output_destroy);
	fade->node_destroy.notify = handle_node_destroy;
	wl_signal_add(&node->events.destroy, &fade->node_destroy);
	wl_list_insert(&fades, &fade->link);
	/* Starts on the next repaint, so the first frame shows the start */
	wlr_output_schedule_frame(output);
	return fade;
}

void
menu_animation_open(struct wlr_scene_tree *tree)
{
	struct menu_fade *fade, *tmp;
	wl_list_for_each_safe(fade, tmp, &fades, link) {
		if (fade->tree == tree) {
			end(fade);
		}
	}
	double x, y;
	if (!window_animation_enabled()
			|| !wlr_scene_node_coords_f(&tree->node, &x, &y)) {
		return;
	}
	struct wlr_output *output = output_at(x, y);
	if (!output) {
		return;
	}
	fade = fade_create(output, &tree->node);
	fade->tree = tree;
	wlr_scene_tree_set_opacity(tree, MENU_FADE_IN_FROM);
}

void
menu_animation_restart(struct wlr_scene_tree *tree)
{
	struct menu_fade *fade;
	wl_list_for_each(fade, &fades, link) {
		if (!fade->closing && fade->tree == tree) {
			fade->started = false;
			wlr_scene_tree_set_opacity(tree, MENU_FADE_IN_FROM);
			wlr_output_schedule_frame(fade->output);
			return;
		}
	}
}

static bool
is_inside(struct wlr_scene_node *node, struct wlr_scene_tree *tree)
{
	for (; node; node = node->parent ? &node->parent->node : NULL) {
		if (node == &tree->node) {
			return true;
		}
	}
	return false;
}

/* @tree's ancestor directly in the scene root */
static struct wlr_scene_node *
root_level(struct wlr_scene_tree *tree)
{
	struct wlr_scene_node *node = &tree->node;
	while (node->parent && node->parent != &server.scene->tree) {
		node = &node->parent->node;
	}
	return node;
}

/* Fade out what @tree shows, right before it is hidden */
static void
close_tree(struct wlr_scene_tree *tree, struct wlr_scene_node *first_shown)
{
	if (!window_animation_enabled()) {
		return;
	}
	/* What still fades in is captured whole */
	struct menu_fade *fade, *tmp;
	wl_list_for_each_safe(fade, tmp, &fades, link) {
		if (!fade->closing && is_inside(&fade->tree->node, tree)) {
			end(fade);
		}
	}
	double x, y;
	if (!first_shown || !wlr_scene_node_coords_f(first_shown, &x, &y)) {
		return;
	}
	struct wlr_output *output = output_at(x, y);
	if (!output || !output->renderer
			|| !wlr_scene_output_snapshot_supported(output)) {
		return;
	}
	struct wlr_scene_node *above = root_level(tree);
	if (!above->parent) {
		return;
	}
	struct wlr_scene_buffer *buffer = wlr_scene_tree_snapshot(tree,
		above->parent, output, output->scale);
	if (!buffer) {
		return;
	}
	wlr_scene_node_place_above(&buffer->node, above);
	wlr_scene_buffer_set_opacity(buffer, MENU_FADE_OUT_FROM);
	fade = fade_create(output, &buffer->node);
	fade->closing = true;
	fade->buffer = buffer;
	fade->renderer = output->renderer;
	fade->renderer_destroy.notify = handle_renderer_destroy;
	wl_signal_add(&fade->renderer->events.destroy, &fade->renderer_destroy);
}

void
menu_animation_close(void)
{
	struct wlr_scene_node *child, *shown = NULL;
	wl_list_for_each(child, &server.menu_tree->children, link) {
		if (child->enabled) {
			shown = child;
			break;
		}
	}
	close_tree(server.menu_tree, shown);
}

void
menu_animation_close_tree(struct wlr_scene_tree *tree)
{
	close_tree(tree, &tree->node);
}

/* A client popup's surface: its scene tree is surface->data */
struct popup_fade {
	struct wlr_surface *surface;
	struct wl_listener map, unmap, destroy;
};

static void
handle_popup_map(struct wl_listener *listener, void *data)
{
	struct popup_fade *popup = wl_container_of(listener, popup, map);
	if (popup->surface->data) {
		menu_animation_open(popup->surface->data);
	}
}

static void
handle_popup_unmap(struct wl_listener *listener, void *data)
{
	struct popup_fade *popup = wl_container_of(listener, popup, unmap);
	if (popup->surface->data) {
		menu_animation_close_tree(popup->surface->data);
	}
}

static void
handle_popup_destroy(struct wl_listener *listener, void *data)
{
	struct popup_fade *popup = wl_container_of(listener, popup, destroy);
	wl_list_remove(&popup->map.link);
	wl_list_remove(&popup->unmap.link);
	wl_list_remove(&popup->destroy.link);
	free(popup);
}

void
menu_animation_track_popup(struct wlr_surface *surface)
{
	struct popup_fade *popup = znew(*popup);
	popup->surface = surface;
	popup->map.notify = handle_popup_map;
	wl_signal_add(&surface->events.map, &popup->map);
	/* First, while the scene still shows the popup */
	popup->unmap.notify = handle_popup_unmap;
	wl_list_insert(&surface->events.unmap.listener_list, &popup->unmap.link);
	popup->destroy.notify = handle_popup_destroy;
	wl_signal_add(&surface->events.destroy, &popup->destroy);
}

/* Advance @fade to @now */
static void
step(struct menu_fade *fade, const struct timespec *now)
{
	if (!fade->output->enabled || (fade->tree && !fade->tree->node.enabled)) {
		end(fade);
		return;
	}
	if (!fade->started) {
		fade->start = *now;
		fade->started = true;
	}
	double progress = motion_elapsed_ms(&fade->start, now) / MENU_FADE_MS;
	if (progress >= 1) {
		end(fade);
		return;
	}
	/* Ease-out cubic */
	double rest = 1 - progress;
	float eased = 1 - rest * rest * rest;
	if (fade->closing) {
		wlr_scene_buffer_set_opacity(fade->buffer,
			MENU_FADE_OUT_FROM * (1 - eased));
	} else {
		wlr_scene_tree_set_opacity(fade->tree,
			MENU_FADE_IN_FROM + (1 - MENU_FADE_IN_FROM) * eased);
	}
}

void
menu_animations_before_composite(struct wlr_output *output)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	struct menu_fade *fade, *tmp;
	wl_list_for_each_safe(fade, tmp, &fades, link) {
		if (fade->output == output) {
			step(fade, &now);
		}
	}
}

void
menu_animations_after_composite(struct wlr_output *output, bool committed)
{
	if (committed) {
		return; /* the flip brings the next frame event */
	}
	struct menu_fade *fade;
	wl_list_for_each(fade, &fades, link) {
		if (fade->output == output) {
			/* Nothing changed visibly this time; keep the clock running */
			wlr_output_schedule_frame(output);
			return;
		}
	}
}
