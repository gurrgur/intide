// SPDX-License-Identifier: GPL-2.0-only
/*
 * Window open/close/minimize/maximize animations.
 *
 * Opening (and the new half of a maximize) fades and slides the live window
 * itself through its scene tree's opacity and position, so a client drawing
 * its first frames costs nothing extra. Closing, minimizing and the old half
 * of a maximize show an immutable snapshot taken once, while the live tree is
 * render-suppressed (it still gets input, output and frame events).
 * Animations advance once per output repaint, right before the composite,
 * so every presented frame shows a fresh sample and no ticks are wasted
 * between vblanks. A maximize crossfade shows the old snapshot twice: at full
 * strength where the new window covers it and fading elsewhere, under the new
 * snapshot fading in. That is OLD*(1-t) + NEW*t where they overlap, without
 * rendering anything offscreen per frame.
 *
 * Un-snapping (dragging a maximized or tiled window off) leaves a snapshot
 * of the snapped window above the live one and fades it out once the client
 * has drawn its restored size: over the opaque live window that is the same
 * crossfade, while the window keeps following the cursor.
 */
#include <stdlib.h>
#include <gio/gio.h>
#include <pixman.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/render/wlr_renderer.h>
#include "common/list.h"
#include "common/window-motion.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "ssd.h"
#include "view.h"
#include "window-animation.h"
#include "workspaces.h"

#define UNSNAP_FADE_MS 200.0

/* No view/surface pointers: detached tails survive unmap and destruction. */
static unsigned active_count;
static struct wl_list animations = WL_LIST_INIT(&animations); /* window_animation.link */
struct window_animation {
	unsigned refs;
	struct wl_list link; /* animations, while active */
	struct window_animation *old;
	struct wl_event_source *timer; /* only while waiting for a handoff */
	struct wlr_scene_buffer *buffer;
	/* Crossfade: the old snapshot inside and outside the new frame */
	struct wlr_scene_tree *fade_inside, *fade_outside;
	struct wlr_scene_buffer *fade_inside_buffer, *fade_outside_buffer;
	struct wlr_scene_tree *live;
	struct wlr_output *output;
	struct wlr_renderer *renderer;
	struct wl_listener live_destroy, buffer_destroy, output_destroy, renderer_destroy;
	struct timespec start;
	struct wlr_box geometry;
	struct wlr_box frame; /* window frame, layout coordinates */
	int frame_radius;
	float scale;
	double x, y;
	bool opening, upward, unmaximize, unsnap, waiting, active, started;
	bool paired; /* old half of a crossfade, driven by the new half */
	/* Opening: where labwc put the live tree, and where we moved it */
	bool moved_live;
	double base_x, base_y, applied_x, applied_y;
};

static GSettings *
interface_settings(void)
{
	/* Reuse Intide/GTK's existing desktop accessibility preference. No schema
	 * dependency: standalone labwc installations may omit GNOME schemas. */
	static bool looked_up;
	static GSettings *settings;
	if (!looked_up) {
		looked_up = true;
		GSettingsSchemaSource *source = g_settings_schema_source_get_default();
		GSettingsSchema *schema = source ? g_settings_schema_source_lookup(source,
			"org.gnome.desktop.interface", true) : NULL;
		if (schema && g_settings_schema_has_key(schema, "enable-animations")) {
			settings = g_settings_new_full(schema, NULL, NULL);
		}
		if (schema) {
			g_settings_schema_unref(schema);
		}
	}
	return settings;
}

bool window_animation_enabled(void) {
	if (!rc.window_animations) return false;
	GSettings *settings = interface_settings();
	if (!settings) return true;
	/* Labwc has no GLib main loop; drain only pending preference notifications. */
	for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
		g_main_context_iteration(NULL, false);
	}
	return g_settings_get_boolean(settings, "enable-animations");
}

static void unref(struct window_animation *animation) {
	if (!--animation->refs) free(animation);
}
/* Opening: show the live tree faded by @opacity, @offset px down */
static void place_live(struct window_animation *animation, float opacity, int offset) {
	struct wlr_scene_node *node = &animation->live->node;
	if (!animation->moved_live || node->x != animation->applied_x
			|| node->y != animation->applied_y) {
		/* First frame, or labwc moved the window meanwhile */
		animation->base_x = node->x;
		animation->base_y = node->y;
		animation->moved_live = true;
	}
	animation->applied_x = animation->base_x;
	animation->applied_y = animation->base_y + offset;
	wlr_scene_node_set_position(node, animation->applied_x, animation->applied_y);
	wlr_scene_tree_set_opacity(animation->live, opacity);
}
static void detach_live(struct window_animation *animation) {
	if (animation->live) {
		struct wlr_scene_tree *tree = animation->live;
		animation->live = NULL;
		wl_list_remove(&animation->live_destroy.link);
		wlr_scene_node_set_render_suppressed(&tree->node, false);
		wlr_scene_tree_set_opacity(tree, 1);
		if (animation->moved_live && tree->node.x == animation->applied_x
				&& tree->node.y == animation->applied_y) {
			wlr_scene_node_set_position(&tree->node, animation->base_x, animation->base_y);
		}
		animation->moved_live = false;
	}
}
static void drop_buffer(struct window_animation *animation) {
	if (animation->buffer) {
		struct wlr_scene_node *node = &animation->buffer->node;
		animation->buffer = NULL;
		wl_list_remove(&animation->buffer_destroy.link);
		wlr_scene_node_destroy(node);
	}
}
static void drop_fade(struct window_animation *animation) {
	if (animation->fade_inside) {
		wlr_scene_node_destroy(&animation->fade_inside->node);
		wlr_scene_node_destroy(&animation->fade_outside->node);
		animation->fade_inside = animation->fade_outside = NULL;
		animation->fade_inside_buffer = animation->fade_outside_buffer = NULL;
	}
}
static void end(struct window_animation *animation) {
	if (!animation->active) return;
	animation->active = false;
	active_count--;
	wl_list_remove(&animation->link);
	if (animation->timer) wl_event_source_remove(animation->timer);
	animation->timer = NULL;
	detach_live(animation);
	drop_fade(animation);
	drop_buffer(animation);
	if (animation->output) {
		wl_list_remove(&animation->output_destroy.link);
		animation->output = NULL;
	}
	if (animation->renderer) {
		wl_list_remove(&animation->renderer_destroy.link);
		animation->renderer = NULL;
	}
	if (animation->old) {
		end(animation->old);
		unref(animation->old);
		animation->old = NULL;
	}
	unref(animation); // timer ownership
}
static void live_destroy(struct wl_listener *listener, void *data) {
	struct window_animation *animation = wl_container_of(listener, animation, live_destroy);
	animation->live = NULL;
	wl_list_remove(&animation->live_destroy.link);
	end(animation);
}
static void buffer_destroy(struct wl_listener *listener, void *data) {
	struct window_animation *animation = wl_container_of(listener, animation, buffer_destroy);
	animation->buffer = NULL;
	wl_list_remove(&animation->buffer_destroy.link);
	end(animation);
}
static void output_destroy(struct wl_listener *listener, void *data) {
	struct window_animation *animation = wl_container_of(listener, animation, output_destroy);
	animation->output = NULL;
	wl_list_remove(&animation->output_destroy.link);
	end(animation);
}

static void renderer_destroy(struct wl_listener *listener, void *data) {
	struct window_animation *animation = wl_container_of(listener, animation, renderer_destroy);
	animation->renderer = NULL;
	wl_list_remove(&animation->renderer_destroy.link);
	end(animation);
}

static bool refresh(struct window_animation *animation) {
	struct wlr_scene_tree *tree = animation->live;
	struct wlr_scene_buffer *buffer = wlr_scene_tree_snapshot(tree,
		tree->node.parent, animation->output, animation->scale);
	if (!buffer) return false;
	/* Directly above live content */
	wlr_scene_node_place_above(&buffer->node, &tree->node);
	drop_buffer(animation);
	animation->buffer = buffer;
	animation->x = buffer->node.x;
	animation->y = buffer->node.y;
	animation->buffer_destroy.notify = buffer_destroy;
	wl_signal_add(&buffer->node.events.destroy, &animation->buffer_destroy);
	wlr_scene_node_set_render_suppressed(&tree->node, true);
	return true;
}
/* @box minus its corners rounded by @radius, translated by @dx/@dy */
static void frame_region(pixman_region32_t *region, const struct wlr_box *box,
		int radius, double dx, double dy) {
	int x = lround(box->x + dx), y = lround(box->y + dy);
	pixman_region32_init_rect(region, x, y, box->width, box->height);
	if (radius <= 0 || 2 * radius > box->width || 2 * radius > box->height) return;
	pixman_region32_t corners;
	pixman_region32_init_rects(&corners, (pixman_box32_t[4]){
		{x, y, x + radius, y + radius},
		{x + box->width - radius, y, x + box->width, y + radius},
		{x, y + box->height - radius, x + radius, y + box->height},
		{x + box->width - radius, y + box->height - radius, x + box->width, y + box->height},
	}, 4);
	pixman_region32_subtract(region, region, &corners);
	pixman_region32_fini(&corners);
}

static bool crossfade(struct window_animation *animation, double elapsed) {
	struct window_animation *old = animation->old;
	if (!old->active || !old->buffer) return false;
	struct wlr_scene_tree *parent = animation->live->node.parent;
	if (!animation->fade_inside) {
		/* Stacking: old outside < old inside < new (the live window) */
		animation->fade_outside = wlr_scene_tree_create(parent);
		animation->fade_inside = wlr_scene_tree_create(parent);
		if (!animation->fade_outside || !animation->fade_inside) goto fail;
		wlr_scene_node_place_below(&animation->fade_inside->node, &animation->live->node);
		wlr_scene_node_place_below(&animation->fade_outside->node,
			&animation->fade_inside->node);
		animation->fade_outside_buffer = wlr_scene_buffer_snapshot_clone(old->buffer,
			animation->fade_outside, animation->output);
		animation->fade_inside_buffer = wlr_scene_buffer_snapshot_clone(old->buffer,
			animation->fade_inside, animation->output);
		wlr_scene_node_set_enabled(&old->buffer->node, false);
		if (!animation->fade_outside_buffer || !animation->fade_inside_buffer) goto fail;
	}
	int distance = animation->upward
		? animation->frame.y - old->frame.y
		: old->frame.y - animation->frame.y;
	if (distance < 0) distance = 0;
	float t, ignored;
	int new_y, old_y;
	motion_sample_clamped(elapsed, true, animation->upward, distance, &t, &new_y);
	motion_sample_clamped(elapsed, false, !animation->upward, distance, &ignored, &old_y);
	place_live(animation, t, new_y);
	double px, py;
	wlr_scene_node_coords_f(&parent->node, &px, &py);
	struct wlr_scene_buffer *copies[2] = {animation->fade_inside_buffer,
		animation->fade_outside_buffer};
	for (int i = 0; i < 2; i++) {
		double x, y;
		wlr_scene_node_coords_f(&old->buffer->node, &x, &y);
		wlr_scene_node_set_position(&copies[i]->node, x - px, y - py + old_y);
	}
	wlr_scene_buffer_set_opacity(animation->fade_outside_buffer, 1 - t);
	/* Clips are tree-local; both trees sit at the parent's origin. */
	pixman_region32_t inside, outside;
	frame_region(&inside, &animation->frame, animation->frame_radius, -px, -py + new_y);
	pixman_region32_init_rect(&outside, INT32_MIN / 2, INT32_MIN / 2, UINT32_MAX / 2, UINT32_MAX / 2);
	pixman_region32_subtract(&outside, &outside, &inside);
	wlr_scene_tree_set_clip_region(animation->fade_inside, &inside);
	wlr_scene_tree_set_clip_region(animation->fade_outside, &outside);
	pixman_region32_fini(&inside);
	pixman_region32_fini(&outside);
	return true;
fail:
	drop_fade(animation);
	return false;
}

static void start(struct window_animation *animation, const struct timespec *now) {
	animation->start = *now;
	animation->started = true;
	if (animation->old && animation->old->active) {
		animation->old->start = *now;
		animation->old->waiting = false;
		animation->old->paired = true;
		/* NEW owns the retained OLD source through the full 250ms crossfade. */
		if (animation->old->timer) {
			wl_event_source_remove(animation->old->timer);
			animation->old->timer = NULL;
		}
	}
}

/* Advance one animation to @now; false when it has ended. */
static bool step(struct window_animation *animation, const struct timespec *now) {
	if (!animation->output->enabled || animation->output->scale != animation->scale) {
		end(animation);
		return false;
	}
	if (!animation->started) {
		/* An opening starts at the first repaint after the map. */
		if (!animation->live) {
			end(animation);
			return false;
		}
		start(animation, now);
	}
	double elapsed = motion_elapsed_ms(&animation->start, now);
	if (animation->unsnap) {
		double progress = elapsed / UNSNAP_FADE_MS;
		if (progress >= 1) {
			end(animation);
			return false;
		}
		/* Ease-out cubic */
		double rest = 1 - progress;
		wlr_scene_buffer_set_opacity(animation->buffer, rest * rest * rest);
		return true;
	}
	if (elapsed >= (animation->opening ? 250 : 120)) {
		end(animation);
		return false;
	}
	if (animation->opening && !animation->live) {
		end(animation);
		return false;
	}
	if (animation->old) {
		if (!crossfade(animation, elapsed)) {
			end(animation);
			return false;
		}
	} else {
		float opacity;
		int offset;
		motion_sample(elapsed, animation->opening, animation->upward, &opacity, &offset);
		if (animation->opening) {
			place_live(animation, opacity, offset);
		} else {
			wlr_scene_buffer_set_opacity(animation->buffer, opacity);
			wlr_scene_node_set_position(&animation->buffer->node,
				animation->x, animation->y + offset);
		}
	}
	return true;
}

void window_animations_before_composite(struct wlr_output *output) {
	if (wl_list_empty(&animations)) return;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	/* A step may end others (the old half of a crossfade): collect first. */
	struct window_animation *due[64];
	size_t count = 0;
	struct window_animation *animation;
	wl_list_for_each(animation, &animations, link) {
		if (animation->output == output && !animation->waiting && !animation->paired
				&& count < sizeof(due) / sizeof(due[0])) {
			animation->refs++;
			due[count++] = animation;
		}
	}
	for (size_t i = 0; i < count; i++) {
		if (due[i]->active) step(due[i], &now);
		unref(due[i]);
	}
}

void window_animations_after_composite(struct wlr_output *output, bool committed) {
	if (committed) return; /* the flip brings the next frame event */
	struct window_animation *animation;
	wl_list_for_each(animation, &animations, link) {
		if (animation->output == output && !animation->waiting && !animation->paired) {
			/* Nothing changed visibly this time; keep the clock running. */
			wlr_output_schedule_frame(output);
			return;
		}
	}
}

static int waiting_timeout(void *data) {
	/* The client never committed the maximized geometry */
	end(data);
	return 0;
}

/* Un-snap: fade out now, the client drew its restored size (or never will) */
static void unsnap_start(struct window_animation *animation) {
	if (animation->timer) {
		wl_event_source_remove(animation->timer);
		animation->timer = NULL;
	}
	animation->waiting = false;
	clock_gettime(CLOCK_MONOTONIC, &animation->start);
	wlr_output_schedule_frame(animation->output);
}
static int unsnap_timeout(void *data) {
	unsnap_start(data);
	return 0;
}

static void clear(struct view *view, bool preserve_tail) {
	struct window_animation *animation = view->animation;
	view->animation = NULL;
	if (!animation) return;
	detach_live(animation);
	animation->waiting = false;
	if (!preserve_tail || animation->opening) end(animation);
	unref(animation); // view ownership
}
static void set_frame(struct window_animation *animation, struct view *view) {
	struct border margin = ssd_get_margin(view->ssd);
	double x = 0, y = 0;
	wlr_scene_node_coords_f(&view->scene_tree->node, &x, &y);
	animation->frame = (struct wlr_box){
		.x = lround(x) - margin.left,
		.y = lround(y) - margin.top,
		.width = view->current.width + margin.left + margin.right,
		.height = view->current.height + margin.top + margin.bottom,
	};
	animation->frame_radius = view_frame_corner_radius(view);
}
static struct window_animation *create(struct view *view, bool opening, bool upward) {
	clear(view, false);
	double x, y;
	if (active_count >= 64 || !window_animation_enabled() || !view->mapped || view->minimized ||
			!output_is_usable(view->output) || view->fullscreen ||
			!wlr_scene_node_coords_f(&view->scene_tree->node, &x, &y)) return NULL;
	struct window_animation *animation = calloc(1, sizeof(*animation));
	if (!animation) return NULL;
	animation->refs = 2; // active list + live view's handle (not a pointer back to view)
	animation->active = true;
	active_count++;
	animation->opening = opening;
	animation->upward = upward;
	animation->geometry = view->current;
	set_frame(animation, view);
	animation->scale = view->output->wlr_output->scale;
	animation->output = view->output->wlr_output;
	animation->renderer = animation->output->renderer;
	animation->renderer_destroy.notify = renderer_destroy;
	wl_signal_add(&animation->renderer->events.destroy, &animation->renderer_destroy);
	animation->output_destroy.notify = output_destroy;
	wl_signal_add(&animation->output->events.destroy, &animation->output_destroy);
	animation->live = view->scene_tree;
	animation->live_destroy.notify = live_destroy;
	wl_signal_add(&animation->live->node.events.destroy, &animation->live_destroy);
	wl_list_insert(&animations, &animation->link);
	view->animation = animation;
	/* Hidden until the first repaint places it */
	if (opening) wlr_scene_tree_set_opacity(animation->live, 0);
	/* Starts on the next repaint, after map's surface-tree listeners. */
	wlr_output_schedule_frame(animation->output);
	return animation;
}
static void before_unmap(struct wl_listener *listener, void *data) {
	struct view *view = wl_container_of(listener, view, animation_unmap);
	/* Capture before subsurface-tree listeners hide their last committed buffers. */
	window_animation_close(view, true);
	wl_list_remove(&view->animation_unmap.link);
	view->animation_unmap_connected = false;
}
void window_animation_open(struct view *view) {
	if (view->surface && !view->animation_unmap_connected) {
		view->animation_unmap.notify = before_unmap;
		wl_list_insert(&view->surface->events.unmap.listener_list, &view->animation_unmap.link);
		view->animation_unmap_connected = true;
	}
	if (view->animation && view->animation->active && view->animation->waiting) return;
	create(view, true, false);
}
void window_animation_close(struct view *view, bool unmap) {
	if (view->minimized) {
		clear(view, true);
		return;
	}
	struct window_animation *animation = create(view, false, false);
	if (!animation) return;
	if (!refresh(animation)) {
		clear(view, false);
		return;
	}
	/* Focus may immediately raise another ordinary view. Keep this tail above
	 * that layer only, never above the next view layer or popup/panel/lock trees. */
	struct wlr_scene_tree *exits = view->workspace ? view->workspace->exit_trees[view->layer] : NULL;
	if (exits) {
		double x, y, px, py;
		wlr_scene_node_coords_f(&animation->buffer->node, &x, &y);
		wlr_scene_node_coords_f(&exits->node, &px, &py);
		wlr_scene_node_reparent(&animation->buffer->node, exits);
		wlr_scene_node_set_position(&animation->buffer->node, x - px, y - py);
		animation->x = x - px; animation->y = y - py;
	}
	clock_gettime(CLOCK_MONOTONIC, &animation->start);
	animation->started = true;
	/* Minimize/unmap visibility handles normal rendering immediately. */
	detach_live(animation);
	if (unmap) {
		view->animation = NULL;
		unref(animation);
	}
}
void window_animation_maximize(struct view *view, bool unmaximize) {
	struct window_animation *animation = create(view, false, true);
	if (!animation) return;
	animation->unmaximize = unmaximize;
	if (!refresh(animation)) {
		clear(view, false);
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &animation->start);
	animation->started = animation->waiting = true;
	/* Give up if the client never commits the new geometry */
	animation->timer = wl_event_loop_add_timer(server.wl_event_loop,
		waiting_timeout, animation);
	if (!animation->timer || wl_event_source_timer_update(animation->timer, 500) < 0) {
		clear(view, false);
	}
}
void window_animation_unsnap(struct view *view) {
	struct window_animation *animation = create(view, false, false);
	if (!animation) return;
	animation->unsnap = true;
	if (!refresh(animation)) {
		clear(view, false);
		return;
	}
	/* Above the view layer, like closing windows: the live window renders
	 * normally under the snapshot and gets the input. */
	struct wlr_scene_tree *exits = view->workspace ? view->workspace->exit_trees[view->layer] : NULL;
	if (exits) {
		double x, y, px, py;
		wlr_scene_node_coords_f(&animation->buffer->node, &x, &y);
		wlr_scene_node_coords_f(&exits->node, &px, &py);
		wlr_scene_node_reparent(&animation->buffer->node, exits);
		wlr_scene_node_set_position(&animation->buffer->node, x - px, y - py);
	}
	detach_live(animation);
	animation->started = animation->waiting = true;
	animation->timer = wl_event_loop_add_timer(server.wl_event_loop,
		unsnap_timeout, animation);
	if (!animation->timer || wl_event_source_timer_update(animation->timer, 500) < 0) {
		clear(view, false);
	}
}
void window_animation_geometry(struct view *view) {
	struct window_animation *animation = view->animation;
	if (!animation || !animation->active) return;
	if (animation->unsnap) {
		if (animation->waiting && !view->pending_configure_serial
				&& view->current.width == view->pending.width
				&& view->current.height == view->pending.height) {
			unsnap_start(animation);
		}
		return;
	}
	if (animation->waiting) {
		if (view->pending_configure_serial || !wlr_box_equal(&view->current, &view->pending)) return;
		/* Retain the old tail through handoff, but cancel it too if producing
		 * the new live visual fails or the transition is reversed. */
		animation->refs++;
		clear(view, true);
		animation->waiting = true; // keep OLD held until NEW target is ready
		window_animation_open(view);
		if (view->animation) {
			view->animation->old = animation;
			view->animation->upward = animation->unmaximize;
		} else {
			end(animation);
			unref(animation);
		}
	} else if (animation->opening && !animation->started) {
		/* XDG map precedes the first committed dimensions in handle_commit. */
		animation->geometry = view->current;
		set_frame(animation, view);
	} else if (animation->opening && (!wlr_box_equal(&animation->geometry, &view->current) ||
			view->fullscreen || !view->output || animation->output != view->output->wlr_output)) {
		clear(view, false); // interactive geometry changes render normally
	}
}
void window_animation_finish(struct view *view) {
	if (view->animation_unmap_connected) {
		wl_list_remove(&view->animation_unmap.link);
		view->animation_unmap_connected = false;
	}
	clear(view, false);
}
