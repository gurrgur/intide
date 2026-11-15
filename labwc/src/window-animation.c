// SPDX-License-Identifier: GPL-2.0-only
#include <stdlib.h>
#include <gio/gio.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/render/wlr_renderer.h>
#include "common/window-motion.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "view.h"
#include "window-animation.h"
#include "workspaces.h"

/* No view/surface pointers: detached tails survive unmap and destruction. */
static unsigned active_count;
struct window_animation {
	unsigned refs;
	struct window_animation *old;
	struct wl_event_source *timer;
	struct wlr_scene_buffer *buffer, *pair;
	struct wlr_scene_tree *live;
	struct wlr_output *output;
	struct wlr_renderer *renderer;
	struct wl_listener live_destroy, buffer_destroy, pair_destroy, output_destroy, renderer_destroy;
	struct timespec start;
	struct wlr_box geometry;
	uint64_t revision;
	float scale;
	double x, y, origin_x, origin_y;
	bool opening, upward, unmaximize, waiting, active, started;
};

bool window_animation_enabled(void) {
	if (!rc.window_animations) return false;
	/* Reuse WFDE/GTK's existing desktop accessibility preference. No schema
	 * dependency: standalone labwc installations may omit GNOME schemas. */
	GSettingsSchemaSource *source = g_settings_schema_source_get_default();
	GSettingsSchema *schema = source ? g_settings_schema_source_lookup(source,
		"org.gnome.desktop.interface", true) : NULL;
	if (!schema) return true;
	if (!g_settings_schema_has_key(schema, "enable-animations")) {
		g_settings_schema_unref(schema);
		return true;
	}
	/* Labwc has no GLib main loop; drain only pending preference notifications. */
	for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
		g_main_context_iteration(NULL, false);
	}
	GSettings *settings = g_settings_new_full(schema, NULL, NULL);
	bool value = g_settings_get_boolean(settings, "enable-animations");
	g_object_unref(settings);
	g_settings_schema_unref(schema);
	return value;
}

static void unref(struct window_animation *animation) {
	if (!--animation->refs) free(animation);
}
static void detach_live(struct window_animation *animation) {
	if (animation->live) {
		struct wlr_scene_node *node = &animation->live->node;
		animation->live = NULL;
		wl_list_remove(&animation->live_destroy.link);
		wlr_scene_node_set_render_suppressed(node, false);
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
static void drop_pair(struct window_animation *animation) {
	if (animation->pair) {
		struct wlr_scene_node *node = &animation->pair->node;
		animation->pair = NULL;
		wl_list_remove(&animation->pair_destroy.link);
		wlr_scene_node_destroy(node);
	}
}
static void end(struct window_animation *animation) {
	if (!animation->active) return;
	animation->active = false;
	active_count--;
	if (animation->timer) wl_event_source_remove(animation->timer);
	animation->timer = NULL;
	detach_live(animation);
	drop_pair(animation);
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
static void pair_destroy(struct wl_listener *listener, void *data) {
	struct window_animation *animation = wl_container_of(listener, animation, pair_destroy);
	animation->pair = NULL;
	wl_list_remove(&animation->pair_destroy.link);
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
	/* Insert directly above live content, below an already-retained old tail. */
	wlr_scene_node_place_above(&buffer->node, &tree->node);
	drop_buffer(animation);
	animation->buffer = buffer;
	if (animation->old) wlr_scene_node_set_enabled(&buffer->node, false);
	animation->x = buffer->node.x;
	animation->y = buffer->node.y;
	animation->buffer_destroy.notify = buffer_destroy;
	wl_signal_add(&buffer->node.events.destroy, &animation->buffer_destroy);
	wlr_scene_node_set_render_suppressed(&tree->node, true);
	animation->revision = tree->node.visual_revision;
	return true;
}
static bool render_pair(struct window_animation *animation, double elapsed) {
	struct window_animation *old = animation->old;
	if (!old->active || !old->buffer) return false;
	float t, ignored;
	int new_y, old_y;
	motion_sample(elapsed, true, animation->upward, &t, &new_y);
	motion_sample(elapsed, false, true, &ignored, &old_y);
	wlr_scene_node_set_position(&animation->buffer->node, animation->x, animation->y + new_y);
	wlr_scene_node_set_position(&old->buffer->node, old->x, old->y + old_y);
	struct wlr_scene_buffer *pair = wlr_scene_buffer_snapshot_pair(old->buffer,
		animation->buffer, animation->live->node.parent, animation->output, animation->scale, t);
	if (!pair) return false;
	wlr_scene_node_place_above(&pair->node, &animation->live->node);
	/* Keep the current visual until its immutable replacement is ready. */
	drop_pair(animation);
	animation->pair = pair;
	animation->pair_destroy.notify = pair_destroy;
	wl_signal_add(&pair->node.events.destroy, &animation->pair_destroy);
	wlr_scene_node_set_enabled(&old->buffer->node, false);
	return true;
}
static int tick(void *data) {
	struct window_animation *animation = data;
	if (!window_animation_enabled() || !animation->output->enabled || animation->output->scale != animation->scale) {
		end(animation);
		return 0;
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (!animation->started) {
		/* Map's surface-tree listeners have run before this event-loop boundary. */
		if (!animation->live || !refresh(animation)) {
			end(animation);
			return 0;
		}
		if (animation->old && !render_pair(animation, 0)) {
			end(animation);
			return 0;
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
		animation->start = now;
		animation->started = true;
		if (animation->old && animation->old->active) {
			animation->old->start = now;
			animation->old->waiting = false;
			/* NEW owns the retained OLD source through the full250ms pair. */
			wl_event_source_remove(animation->old->timer);
			animation->old->timer = NULL;
		}
	}
	double elapsed = motion_elapsed_ms(&animation->start, &now);
	if (animation->waiting) {
		/* Hold OLD geometry unchanged until NEW geometry commits. Starting its
		 * fade here would leave a blank window for slow asynchronous clients. */
		if (elapsed >= 500 || wl_event_source_timer_update(animation->timer, 8) < 0) {
			end(animation);
		}
		return 0;
	}
	if (elapsed >= (animation->opening ? 250 : 120)) {
		end(animation);
		return 0;
	} else {
		if (animation->opening && animation->live &&
				animation->revision != animation->live->node.visual_revision &&
				!refresh(animation)) {
			end(animation);
			return 0;
		}
		if (animation->old) {
			if (elapsed > 0 && !render_pair(animation, elapsed)) {
				end(animation);
				return 0;
			}
		} else {
			float opacity;
			int offset;
			motion_sample(elapsed, animation->opening, animation->upward, &opacity, &offset);
			wlr_scene_buffer_set_opacity(animation->buffer, opacity);
			wlr_scene_node_set_position(&animation->buffer->node, animation->x, animation->y + offset);
		}
	}
	if (wl_event_source_timer_update(animation->timer, 8) < 0) end(animation);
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
static struct window_animation *create(struct view *view, bool opening, bool upward) {
	clear(view, false);
	double x, y;
	if (active_count >= 64 || !window_animation_enabled() || !view->mapped || view->minimized ||
			!output_is_usable(view->output) || view->fullscreen ||
			!wlr_scene_node_coords_f(&view->scene_tree->node, &x, &y)) return NULL;
	struct window_animation *animation = calloc(1, sizeof(*animation));
	if (!animation) return NULL;
	animation->refs = 2; // timer + live view's handle (not a pointer back to view)
	animation->active = true;
	active_count++;
	animation->opening = opening;
	animation->upward = upward;
	animation->geometry = view->current;
	animation->origin_x = x; animation->origin_y = y;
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
	animation->timer = wl_event_loop_add_timer(server.wl_event_loop, tick, animation);
	if (!animation->timer) {
		/* end expects an installed timer. */
		animation->active = false;
		active_count--;
		detach_live(animation);
		wl_list_remove(&animation->output_destroy.link);
		wl_list_remove(&animation->renderer_destroy.link);
		free(animation);
		return NULL;
	}
	view->animation = animation;
	if (opening) wlr_scene_node_set_render_suppressed(&animation->live->node, true);
	if (wl_event_source_timer_update(animation->timer, 1) < 0) {
		clear(view, false);
		return NULL;
	}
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
}
void window_animation_geometry(struct view *view) {
	struct window_animation *animation = view->animation;
	if (!animation || !animation->active) return;
	double x, y;
	wlr_scene_node_coords_f(&view->scene_tree->node, &x, &y);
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
		animation->origin_x = x; animation->origin_y = y;
	} else if (animation->opening && (!wlr_box_equal(&animation->geometry, &view->current) ||
			x != animation->origin_x || y != animation->origin_y ||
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
