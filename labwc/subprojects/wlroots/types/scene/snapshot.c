/* SPDX-License-Identifier: MIT
 * Private overview snapshots. Same leaf sampling as outputs. */
#include <limits.h>
#include "util/time.h"
#include "render/drm_format_set.h"
#define SNAPSHOT_MAX_BYTES (128u * 1024u * 1024u)
#define SNAPSHOT_MAX_SIDE 4096
/*
 * Released snapshot buffers are kept for reuse at the same size. A fresh
 * buffer costs page allocation, zeroing and cache flushes in the kernel plus
 * the renderer's imports: several ms per window on the main loop, every time
 * the overview opens or a maximize crossfades. Idle buffers never limit live
 * snapshots: they are evicted before an allocation would pass the cap, and
 * after SNAPSHOT_IDLE_EXPIRE_MS unused.
 */
#define SNAPSHOT_IDLE_MAX_BYTES (64u * 1024u * 1024u)
#define SNAPSHOT_IDLE_EXPIRE_MS 30000
struct snapshot_allocation {
	struct wlr_buffer *buffer; /* the pool holds the creation reference */
	struct wlr_allocator *allocator;
	struct wlr_renderer *renderer;
	size_t bytes;
	bool idle; /* unlocked, waiting for reuse */
	bool orphan; /* allocator or renderer gone: never reused */
	int64_t idle_since_ms;
	struct wl_list link; /* snapshot_pool.allocations, most recently released first */
	struct wl_listener release, destroy, allocator_destroy, renderer_destroy;
};
static struct {
	struct wl_list allocations;
	size_t bytes, idle_bytes;
	struct wl_event_source *expire;
	bool expire_armed;
	struct wl_listener loop_destroy;
} snapshot_pool = {
	.allocations = {&snapshot_pool.allocations, &snapshot_pool.allocations},
};

static void snapshot_buffer_destroy(struct wl_listener *listener, void *data) {
	struct snapshot_allocation *allocation = wl_container_of(listener, allocation, destroy);
	snapshot_pool.bytes -= allocation->bytes;
	if (allocation->idle) snapshot_pool.idle_bytes -= allocation->bytes;
	if (!allocation->orphan) {
		wl_list_remove(&allocation->allocator_destroy.link);
		wl_list_remove(&allocation->renderer_destroy.link);
	}
	wl_list_remove(&allocation->release.link);
	wl_list_remove(&allocation->destroy.link);
	wl_list_remove(&allocation->link);
	free(allocation);
}

/* Drop idle buffers, oldest first, until at most @keep idle bytes remain.
 * Never from @current's release signal: dropping destroys at once. */
static void snapshot_trim(size_t keep, struct snapshot_allocation *current) {
	struct snapshot_allocation *allocation, *tmp;
	wl_list_for_each_reverse_safe(allocation, tmp, &snapshot_pool.allocations, link) {
		if (snapshot_pool.idle_bytes <= keep) break;
		if (allocation->idle && allocation != current) wlr_buffer_drop(allocation->buffer);
	}
}

static int snapshot_expire(void *data) {
	int64_t now = get_current_time_msec(), next = -1;
	struct snapshot_allocation *allocation, *tmp;
	wl_list_for_each_reverse_safe(allocation, tmp, &snapshot_pool.allocations, link) {
		if (!allocation->idle) continue;
		int64_t left = SNAPSHOT_IDLE_EXPIRE_MS - (now - allocation->idle_since_ms);
		if (left <= 0) {
			wlr_buffer_drop(allocation->buffer);
		} else if (next < 0 || left < next) {
			next = left;
		}
	}
	snapshot_pool.expire_armed = next >= 0;
	if (snapshot_pool.expire_armed) wl_event_source_timer_update(snapshot_pool.expire, next);
	return 0;
}

static void snapshot_loop_destroy(struct wl_listener *listener, void *data) {
	wl_list_remove(&snapshot_pool.loop_destroy.link);
	/* The loop frees removed sources after this signal, never live ones. */
	wl_event_source_remove(snapshot_pool.expire);
	snapshot_pool.expire = NULL;
	snapshot_pool.expire_armed = false;
}

static void snapshot_buffer_release(struct wl_listener *listener, void *data) {
	struct snapshot_allocation *allocation = wl_container_of(listener, allocation, release);
	/* Inside wlr_buffer_unlock(), which destroys a dropped buffer right after
	 * this signal: mark instead of calling wlr_buffer_drop(). */
	if (allocation->orphan || allocation->bytes > SNAPSHOT_IDLE_MAX_BYTES) {
		allocation->buffer->dropped = true;
		return;
	}
	allocation->idle = true;
	allocation->idle_since_ms = get_current_time_msec();
	snapshot_pool.idle_bytes += allocation->bytes;
	wl_list_remove(&allocation->link);
	wl_list_insert(&snapshot_pool.allocations, &allocation->link);
	snapshot_trim(SNAPSHOT_IDLE_MAX_BYTES, allocation);
	if (snapshot_pool.expire && !snapshot_pool.expire_armed) {
		snapshot_pool.expire_armed = true;
		wl_event_source_timer_update(snapshot_pool.expire, SNAPSHOT_IDLE_EXPIRE_MS);
	}
}

static void snapshot_owner_destroy(struct snapshot_allocation *allocation) {
	allocation->orphan = true;
	wl_list_remove(&allocation->allocator_destroy.link);
	wl_list_remove(&allocation->renderer_destroy.link);
	if (allocation->idle) wlr_buffer_drop(allocation->buffer);
}

static void snapshot_allocator_destroy(struct wl_listener *listener, void *data) {
	struct snapshot_allocation *allocation = wl_container_of(listener, allocation, allocator_destroy);
	snapshot_owner_destroy(allocation);
}

static void snapshot_renderer_destroy(struct wl_listener *listener, void *data) {
	struct snapshot_allocation *allocation = wl_container_of(listener, allocation, renderer_destroy);
	snapshot_owner_destroy(allocation);
}

static bool scene_output_sdr(const struct wlr_output_state *state, struct wlr_output *output) {
	uint32_t format = state->committed & WLR_OUTPUT_STATE_RENDER_FORMAT ?
		state->render_format : output->render_format;
	if (format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888 &&
			format != DRM_FORMAT_XBGR8888 && format != DRM_FORMAT_ABGR8888) {
		return false;
	}
	const struct wlr_output_image_description *desc = state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION ?
		state->image_description : output->image_description;
	if (desc && (desc->primaries != WLR_COLOR_NAMED_PRIMARIES_SRGB ||
			(desc->transfer_function != WLR_COLOR_TRANSFER_FUNCTION_SRGB &&
			desc->transfer_function != WLR_COLOR_TRANSFER_FUNCTION_GAMMA22))) {
		return false;
	}
	return true;
}

/* Snapshots are SDR images: every sampled buffer must be SDR too. */
static bool snapshot_sdr(struct render_list_entry *entries, int len,
		const struct wlr_output_state *state, struct wlr_output *output) {
	if (!scene_output_sdr(state, output)) return false;
	for (int i = 0; i < len; i++) {
		if (entries[i].node->type != WLR_SCENE_NODE_BUFFER) {
			continue;
		}
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(entries[i].node);
		if ((buffer->primaries && buffer->primaries != WLR_COLOR_NAMED_PRIMARIES_SRGB) ||
				(buffer->transfer_function && buffer->transfer_function != WLR_COLOR_TRANSFER_FUNCTION_SRGB &&
				buffer->transfer_function != WLR_COLOR_TRANSFER_FUNCTION_GAMMA22)) {
			return false;
		}
	}
	return true;
}

static bool snapshot_input(struct wlr_scene_buffer *buffer, double *x, double *y) {
	return false;
}

/* An idle buffer of exactly this size and origin, locked for the caller. */
static struct wlr_buffer *snapshot_reuse(struct wlr_output *output, int width, int height) {
	struct snapshot_allocation *allocation;
	wl_list_for_each(allocation, &snapshot_pool.allocations, link) {
		if (allocation->idle && allocation->allocator == output->allocator &&
				allocation->renderer == output->renderer &&
				allocation->buffer->width == width && allocation->buffer->height == height) {
			allocation->idle = false;
			snapshot_pool.idle_bytes -= allocation->bytes;
			return wlr_buffer_lock(allocation->buffer);
		}
	}
	return NULL;
}

/* A snapshot target: the caller owns one lock and releases it with
 * wlr_buffer_unlock(), never wlr_buffer_drop(). */
static struct wlr_buffer *snapshot_allocate(struct wlr_output *output, double width, double height) {
	if (width < 1 || height < 1 || width > SNAPSHOT_MAX_SIDE || height > SNAPSHOT_MAX_SIDE) return NULL;
	struct wlr_buffer *reused = snapshot_reuse(output, width, height);
	if (reused) return reused;
	size_t bytes = (size_t)width * (size_t)height * 4;
	size_t live = snapshot_pool.bytes - snapshot_pool.idle_bytes;
	if (bytes > SNAPSHOT_MAX_BYTES - live) return NULL;
	if (bytes > SNAPSHOT_MAX_BYTES - snapshot_pool.bytes) {
		snapshot_trim(SNAPSHOT_MAX_BYTES - live - bytes, NULL);
	}
	const struct wlr_drm_format_set *render = wlr_renderer_get_render_formats(output->renderer);
	const struct wlr_drm_format_set *sample = wlr_renderer_get_texture_formats(
		output->renderer, output->allocator->buffer_caps);
	const struct wlr_drm_format *rf = render ? wlr_drm_format_set_get(render, DRM_FORMAT_ARGB8888) : NULL;
	const struct wlr_drm_format *sf = sample ? wlr_drm_format_set_get(sample, DRM_FORMAT_ARGB8888) : NULL;
	struct wlr_drm_format format = {0};
	if (!rf || !sf || !wlr_drm_format_intersect(&format, rf, sf)) return NULL;
	struct wlr_buffer *target = wlr_allocator_create_buffer(output->allocator, width, height, &format);
	wlr_drm_format_finish(&format);
	if (!target) return NULL;
	struct snapshot_allocation *allocation = calloc(1, sizeof(*allocation));
	if (!allocation) {
		wlr_buffer_drop(target);
		return NULL;
	}
	if (!snapshot_pool.expire && output->event_loop) {
		snapshot_pool.expire = wl_event_loop_add_timer(output->event_loop, snapshot_expire, NULL);
		if (snapshot_pool.expire) {
			snapshot_pool.loop_destroy.notify = snapshot_loop_destroy;
			wl_event_loop_add_destroy_listener(output->event_loop, &snapshot_pool.loop_destroy);
		}
	}
	allocation->buffer = target;
	allocation->allocator = output->allocator;
	allocation->renderer = output->renderer;
	allocation->bytes = bytes;
	snapshot_pool.bytes += bytes;
	wl_list_insert(&snapshot_pool.allocations, &allocation->link);
	allocation->destroy.notify = snapshot_buffer_destroy;
	wl_signal_add(&target->events.destroy, &allocation->destroy);
	allocation->release.notify = snapshot_buffer_release;
	wl_signal_add(&target->events.release, &allocation->release);
	allocation->allocator_destroy.notify = snapshot_allocator_destroy;
	wl_signal_add(&output->allocator->events.destroy, &allocation->allocator_destroy);
	allocation->renderer_destroy.notify = snapshot_renderer_destroy;
	wl_signal_add(&output->renderer->events.destroy, &allocation->renderer_destroy);
	return wlr_buffer_lock(target);
}

static struct wlr_drm_syncobj_timeline *snapshot_timeline(struct wlr_output *output) {
	return output->renderer->features.timeline ? wlr_drm_syncobj_timeline_create(
		wlr_renderer_get_drm_fd(output->renderer)) : NULL;
}

static struct wlr_scene_buffer *snapshot_wrap(struct wlr_scene_tree *parent,
		struct wlr_output *output, float scale, struct wlr_fbox box,
		struct wlr_buffer *target, struct wlr_drm_syncobj_timeline *timeline, bool opaque) {
	struct wlr_scene_buffer *result = wlr_scene_buffer_create(parent, NULL);
	if (!result) return NULL;
	result->point_accepts_input = snapshot_input;
	result->node.animation_snapshot = true;
	result->node.snapshot_scale = scale;
	result->native_size = true;
	wlr_scene_buffer_set_buffer_with_options(result, target,
		&(struct wlr_scene_buffer_set_buffer_options){.wait_timeline = timeline, .wait_point = 1});
	/* Private immutable pixels: set_buffer resets this on any replacement. */
	result->buffer_is_opaque = opaque;
	scene_node_update(&result->node, NULL);
	/* Import before suppressing normal rendering: an empty ghost is not a fallback. */
	if (!scene_buffer_get_texture(result, output->renderer)) {
		wlr_scene_node_destroy(&result->node);
		return NULL;
	}
	wlr_scene_buffer_set_dest_size(result, box.width, box.height);
	wlr_scene_buffer_set_filter_mode(result, WLR_SCALE_FILTER_NEAREST);
	double px, py;
	wlr_scene_node_coords_f(&parent->node, &px, &py);
	wlr_scene_node_set_position(&result->node, box.x - px, box.y - py);
	return result;
}

static bool snapshot_collect(struct wlr_scene_node *node, double x, double y,
		struct wl_array *entries, pixman_region32_t *bounds) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		/* Output lists run top-to-bottom; rendering runs backwards. */
		wl_list_for_each_reverse(child, &tree->children, link) {
			if (!child->enabled) continue;
			double cx = x + child->x, cy = y + child->y;
			if (!isfinite(cx) || !isfinite(cy) ||
					cx < INT_MIN || cx > INT_MAX || cy < INT_MIN || cy > INT_MAX ||
					!snapshot_collect(child, cx, cy, entries, bounds)) {
				return false;
			}
		}
		return true;
	}
	if (scene_node_invisible(node)) {
		return true;
	}
	if (entries->size / sizeof(struct render_list_entry) >= 4096) return false;
	struct render_list_entry *entry = wl_array_add(entries, sizeof(*entry));
	if (!entry) {
		return false;
	}
	*entry = (struct render_list_entry){ .node = node, .x = x, .y = y };
	struct wlr_fbox logical = scene_node_cover(node, x, y);
	if (!isfinite(logical.width) || !isfinite(logical.height) ||
			logical.x < INT_MIN || logical.y < INT_MIN ||
			logical.x + logical.width > INT_MAX || logical.y + logical.height > INT_MAX) return false;
	struct wlr_box box = geometry_bounds(logical, false);
	pixman_region32_union_rect(bounds, bounds, box.x, box.y, box.width, box.height);
	return true;
}

/* Render @tree into a new snapshot buffer. On success the caller owns one lock
 * on *out_target and one reference on *out_timeline (may be NULL). */
static bool snapshot_render(struct wlr_scene_tree *tree, struct wlr_output *output,
		float scale, struct wlr_fbox *out_box, struct wlr_buffer **out_target,
		struct wlr_drm_syncobj_timeline **out_timeline, bool *out_opaque) {
	if (!output || !output->renderer || !output->allocator ||
			!isfinite(scale) || scale <= 0) {
		return false;
	}
	bool ok = false;
	struct wl_array entries;
	wl_array_init(&entries);
	pixman_region32_t bounds;
	pixman_region32_init(&bounds);
	struct wlr_buffer *target = NULL;
	struct wlr_scene_output capture = {
		.output = output, .scene = scene_node_get_root(&tree->node), .in_point = 1,
	};
	wl_signal_init(&capture.events.destroy);
	struct render_data data = {.output = &capture, .scale = scale, .snapshot = true};
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	double x, y;
	wlr_scene_node_coords_f(&tree->node, &x, &y);
	if (!snapshot_collect(&tree->node, x, y, &entries, &bounds) ||
			!pixman_region32_not_empty(&bounds)) {
		goto done;
	}
	struct render_list_entry *list = entries.data;
	int len = entries.size / sizeof(*list);
	if (!snapshot_sdr(list, len, &state, output)) {
		goto done;
	}
	for (int i = 0; i < len; i++) {
		if (list[i].node->type == WLR_SCENE_NODE_BUFFER) {
			struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(list[i].node);
			if (!buffer->is_single_pixel_buffer && !scene_buffer_get_texture(buffer, output->renderer)) {
				goto done;
			}
		}
	}
	pixman_box32_t *extents = pixman_region32_extents(&bounds);
	int64_t logical_width = (int64_t)extents->x2 - extents->x1;
	int64_t logical_height = (int64_t)extents->y2 - extents->y1;
	if (logical_width > INT_MAX || logical_height > INT_MAX) goto done;
	/* Capture on the output's pixel phase; retain its fractional logical origin. */
	struct wlr_scene_output *anchor;
	wl_list_for_each(anchor, &capture.scene->outputs, link) {
		if (anchor->output == output) {
			data.logical.x = anchor->x; data.logical.y = anchor->y;
			break;
		}
	}
	data.logical.width = logical_width; data.logical.height = logical_height;
	data.tile_x = round((extents->x1 - data.logical.x) * scale);
	data.tile_y = round((extents->y1 - data.logical.y) * scale);
	double width = round((extents->x2 - data.logical.x) * scale) - data.tile_x;
	double height = round((extents->y2 - data.logical.y) * scale) - data.tile_y;
	struct wlr_fbox capture_box = {data.logical.x + data.tile_x / (double)scale,
		data.logical.y + data.tile_y / (double)scale, width / scale, height / scale};
	target = snapshot_allocate(output, width, height);
	if (!target) goto done;
	capture.in_timeline = snapshot_timeline(output);
	if (output->renderer->features.timeline && !capture.in_timeline) goto done;
	data.trans_width = width;
	data.trans_height = height;
	pixman_region32_init_rect(&data.damage, 0, 0, width, height);
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(output->renderer, target,
		&(struct wlr_buffer_pass_options){
			.signal_timeline = capture.in_timeline, .signal_point = capture.in_point,
		});
	if (!pass) {
		pixman_region32_fini(&data.damage);
		goto done;
	}
	data.render_pass = pass;
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {.width = width, .height = height}, .color = {0},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	for (int i = len - 1; i >= 0; i--) {
		list[i].sampled = false;
		scene_entry_render(&list[i], &data);
	}
	pixman_region32_fini(&data.damage);
	if (!wlr_render_pass_submit(pass)) {
		goto done;
	}
	/* Producer release points are published only after successful submission. */
	for (int i = 0; i < len; i++) {
		if (list[i].sampled) {
			struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(list[i].node);
			struct wlr_scene_output_sample_event event = {
				.output = buffer->primary_output ? buffer->primary_output : &capture,
				.release_timeline = capture.in_timeline, .release_point = capture.in_point,
			};
			wl_signal_emit_mutable(&buffer->events.output_sample, &event);
		}
	}
	/* Source-over cannot reduce alpha once opaque coverage fills the capture.
	 * Keep the logical proof inward, including clips and native margins. */
	pixman_region32_t opaque, leaf;
	pixman_region32_init(&opaque);
	pixman_region32_init(&leaf);
	for (int i = 0; i < len; i++) {
		pixman_region32_clear(&leaf);
		scene_node_opaque_region(list[i].node, list[i].x, list[i].y, &leaf);
		pixman_region32_union(&opaque, &opaque, &leaf);
	}
	struct wlr_box full = geometry_bounds(capture_box, false);
	pixman_box32_t full_box = {full.x, full.y, full.x + full.width, full.y + full.height};
	*out_opaque = pixman_region32_contains_rectangle(&opaque, &full_box) == PIXMAN_REGION_IN;
	pixman_region32_fini(&leaf);
	pixman_region32_fini(&opaque);
	*out_box = capture_box;
	*out_target = target;
	*out_timeline = capture.in_timeline;
	target = NULL;
	capture.in_timeline = NULL;
	ok = true;
 done:
	wl_signal_emit_mutable(&capture.events.destroy, NULL);
	wlr_drm_syncobj_timeline_unref(capture.in_timeline);
	wlr_output_state_finish(&state);
	wlr_buffer_unlock(target);
	pixman_region32_fini(&bounds);
	wl_array_release(&entries);
	return ok;
}

bool wlr_scene_tree_snapshot_image(struct wlr_scene_tree *tree, struct wlr_output *output,
		float scale, struct wlr_scene_snapshot_image *image) {
	*image = (struct wlr_scene_snapshot_image){0};
	if (!snapshot_render(tree, output, scale, &image->box, &image->buffer, &image->timeline, &image->opaque)) {
		return false;
	}
	image->scale = scale;
	image->renderer = output->renderer;
	return true;
}

struct wlr_scene_buffer *wlr_scene_snapshot_image_present(
		const struct wlr_scene_snapshot_image *image, struct wlr_scene_tree *parent,
		struct wlr_output *output) {
	if (!image || !image->buffer || !parent || !output ||
			output->renderer != image->renderer) {
		return NULL;
	}
	return snapshot_wrap(parent, output, image->scale, image->box, image->buffer,
		image->timeline, image->opaque);
}

void wlr_scene_snapshot_image_finish(struct wlr_scene_snapshot_image *image) {
	if (!image) return;
	wlr_drm_syncobj_timeline_unref(image->timeline);
	wlr_buffer_unlock(image->buffer);
	*image = (struct wlr_scene_snapshot_image){0};
}

struct wlr_scene_buffer *wlr_scene_tree_snapshot(struct wlr_scene_tree *tree,
		struct wlr_scene_tree *parent, struct wlr_output *output, float scale) {
	struct wlr_fbox box;
	struct wlr_buffer *target;
	struct wlr_drm_syncobj_timeline *timeline;
	bool opaque;
	if (!snapshot_render(tree, output, scale, &box, &target, &timeline, &opaque)) return NULL;
	struct wlr_scene_buffer *result = snapshot_wrap(parent, output, scale, box, target, timeline, opaque);
	wlr_drm_syncobj_timeline_unref(timeline);
	wlr_buffer_unlock(target);
	return result;
}

struct wlr_scene_buffer *wlr_scene_buffer_snapshot_clone(struct wlr_scene_buffer *source,
		struct wlr_scene_tree *parent, struct wlr_output *output) {
	if (!source || !source->node.animation_snapshot || !source->buffer || !parent || !output) {
		return NULL;
	}
	double x, y;
	wlr_scene_node_coords_f(&source->node, &x, &y);
	struct wlr_fbox box = {x, y, source->dst_width, source->dst_height};
	return snapshot_wrap(parent, output, source->node.snapshot_scale, box, source->buffer,
		source->wait_timeline, source->buffer_is_opaque);
}

bool wlr_scene_output_snapshot_supported(struct wlr_output *output) {
	return output && output->renderer && output->allocator &&
		scene_output_sdr(&(struct wlr_output_state){0}, output);
}
