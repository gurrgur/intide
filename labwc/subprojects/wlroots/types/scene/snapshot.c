/* SPDX-License-Identifier: MIT
 * Private animation snapshots. Same leaf sampling and AA producers as outputs. */
#include <limits.h>
#define SNAPSHOT_MAX_BYTES (128u * 1024u * 1024u)
#define SNAPSHOT_MAX_SIDE 4096
static size_t snapshot_bytes;
struct snapshot_allocation {
	struct wl_listener destroy;
	size_t bytes;
};
static void snapshot_buffer_destroy(struct wl_listener *listener, void *data) {
	struct snapshot_allocation *allocation = wl_container_of(listener, allocation, destroy);
	snapshot_bytes -= allocation->bytes;
	wl_list_remove(&allocation->destroy.link);
	free(allocation);
}

void wlr_scene_node_set_render_suppressed(struct wlr_scene_node *node, bool suppressed) {
	if (node->render_suppressed == suppressed) {
		return;
	}
	node->render_suppressed = suppressed;
	scene_node_update(node, NULL);
}

static bool snapshot_input(struct wlr_scene_buffer *buffer, double *x, double *y) {
	return false;
}

static struct wlr_buffer *snapshot_allocate(struct wlr_output *output, double width, double height) {
	if (width < 1 || height < 1 || width > SNAPSHOT_MAX_SIDE || height > SNAPSHOT_MAX_SIDE) return NULL;
	size_t bytes = (size_t)width * (size_t)height * 4;
	if (bytes > SNAPSHOT_MAX_BYTES - snapshot_bytes) return NULL;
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
	allocation->bytes = bytes;
	snapshot_bytes += bytes;
	allocation->destroy.notify = snapshot_buffer_destroy;
	wl_signal_add(&target->events.destroy, &allocation->destroy);
	return target;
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
	if (node->raster_hidden) return true;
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
	/* Use the existing SDR gate, over the WHOLE decorated group, not only AA. */
	struct scene_rounded group = {.node = &tree->node};
	if (!rounded_sdr(&group, list, len, &state, output)) {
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
	/* All AA producers submit first: no nested GL render passes. */
	rounded_prepare(list, len, &data, &state);
	for (int i = 0; i < len; i++) {
		struct scene_rounded *rounded = rounded_owner(list[i].node);
		if (rounded && rounded_content(rounded, list[i].node)) {
			struct rounded_cache *cache = rounded_cache_get(rounded, &capture);
			if (!cache || !cache->ready) {
				pixman_region32_fini(&data.damage);
				goto done;
			}
		}
	}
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
		list[i].sampled_corner = false;
		struct scene_rounded *rounded = rounded_owner(list[i].node);
		if (rounded && rounded_content(rounded, list[i].node)) {
			rounded_render(rounded, &data);
		}
		scene_entry_render(&list[i], &data);
	}
	pixman_region32_fini(&data.damage);
	if (!wlr_render_pass_submit(pass)) {
		goto done;
	}
	/* Producer release points are published only after successful submission. */
	for (int i = 0; i < len; i++) {
		if (list[i].sampled_corner) {
			struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(list[i].node);
			struct wlr_scene_output_sample_event event = {
				.output = buffer->primary_output ? buffer->primary_output : &capture,
				.release_timeline = capture.in_timeline, .release_point = capture.in_point,
			};
			wl_signal_emit_mutable(&buffer->events.output_sample, &event);
		}
	}
	/* Source-over cannot reduce alpha once opaque coverage fills the capture.
	 * Keep the logical proof inward, including clips, AA and native margins. */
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
	/* Removes temporary AA caches even on allocation/pass failure. */
	wl_signal_emit_mutable(&capture.events.destroy, NULL);
	wlr_drm_syncobj_timeline_unref(capture.in_timeline);
	wlr_output_state_finish(&state);
	wlr_buffer_drop(target);
	pixman_region32_fini(&bounds);
	wl_array_release(&entries);
	return ok;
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
	wlr_buffer_drop(target);
	return result;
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
	if (image->buffer) wlr_buffer_drop(image->buffer);
	*image = (struct wlr_scene_snapshot_image){0};
}

static bool snapshot_source_valid(struct wlr_scene_buffer *source,
		struct wlr_output *output, float scale) {
	return source && source->node.animation_snapshot && source->node.snapshot_scale == scale &&
		source->texture && source->texture->renderer == output->renderer &&
		source->transform == WL_OUTPUT_TRANSFORM_NORMAL && wlr_fbox_empty(&source->src_box) &&
		source->dst_width > 0 && source->dst_height > 0 && source->opacity == 1 &&
		(!source->primaries || source->primaries == WLR_COLOR_NAMED_PRIMARIES_SRGB) &&
		(!source->transfer_function || source->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB ||
		 source->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) &&
		source->color_encoding == WLR_COLOR_ENCODING_NONE && source->color_range == WLR_COLOR_RANGE_NONE;
}

struct wlr_scene_buffer *wlr_scene_buffer_snapshot_pair(struct wlr_scene_buffer *old,
		struct wlr_scene_buffer *new, struct wlr_scene_tree *parent,
		struct wlr_output *output, float scale, float t) {
	if (!output || !output->renderer || !output->allocator || !isfinite(scale) || scale <= 0 ||
			!isfinite(t) || t < 0 || t > 1 || !scene_output_sdr(&(struct wlr_output_state){0}, output) ||
			!snapshot_source_valid(old, output, scale) || !snapshot_source_valid(new, output, scale) ||
			old->node.parent != parent || new->node.parent != parent) return NULL;
	struct wlr_scene *scene = scene_node_get_root(&parent->node);
	struct wlr_scene_output *scene_output, *anchor = NULL;
	wl_list_for_each(scene_output, &scene->outputs, link) {
		if (scene_output->output == output) { anchor = scene_output; break; }
	}
	if (!anchor) return NULL;
	struct wlr_scene_buffer *sources[2] = {old, new};
	struct wlr_box boxes[2];
	double x[2], y[2];
	double left = INT_MAX, top = INT_MAX, right = INT_MIN, bottom = INT_MIN;
	for (int i = 0; i < 2; i++) {
		wlr_scene_node_coords_f(&sources[i]->node, &x[i], &y[i]);
		struct wlr_fbox box = scene_node_box(&sources[i]->node, x[i], y[i]);
		if (!isfinite(x[i]) || !isfinite(y[i]) || box.x < INT_MIN || box.y < INT_MIN ||
				box.x + box.width > INT_MAX || box.y + box.height > INT_MAX) return NULL;
		left = fmin(left, floor(box.x)); top = fmin(top, floor(box.y));
		right = fmax(right, ceil(box.x + box.width));
		bottom = fmax(bottom, ceil(box.y + box.height));
	}
	if (right > INT_MAX || bottom > INT_MAX || right - left > INT_MAX || bottom - top > INT_MAX) return NULL;
	struct wlr_box logical = {left, top, right - left, bottom - top};
	if (logical.width * (double)scale > SNAPSHOT_MAX_SIDE + 1 ||
			logical.height * (double)scale > SNAPSHOT_MAX_SIDE + 1) return NULL;
	/* Keep device-pixel phase relative to the actual output. This avoids an
	 * extra resample when the union origin is fractional in device pixels. */
	struct wlr_box target_box = logical;
	double rx = left - anchor->x, ry = top - anchor->y;
	if (rx < INT_MIN || rx > INT_MAX || ry < INT_MIN || ry > INT_MAX ||
			fabs(rx * scale) > INT_MAX - SNAPSHOT_MAX_SIDE || fabs(ry * scale) > INT_MAX - SNAPSHOT_MAX_SIDE) return NULL;
	target_box.x = rx; target_box.y = ry;
	scale_box(&target_box, scale);
	for (int i = 0; i < 2; i++) {
		rx = x[i] - anchor->x; ry = y[i] - anchor->y;
		if (rx < INT_MIN || rx > INT_MAX || ry < INT_MIN || ry > INT_MAX ||
				fabs(rx * scale) > INT_MAX - SNAPSHOT_MAX_SIDE || fabs(ry * scale) > INT_MAX - SNAPSHOT_MAX_SIDE) return NULL;
		boxes[i] = scene_project_box(&sources[i]->node, rx, ry, scale);
		boxes[i].x -= target_box.x; boxes[i].y -= target_box.y;
	}
	struct wlr_buffer *target = snapshot_allocate(output, target_box.width, target_box.height);
	if (!target) return NULL;
	struct wlr_scene_buffer *result = NULL;
	struct wlr_drm_syncobj_timeline *timeline = snapshot_timeline(output);
	if (output->renderer->features.timeline && !timeline) goto done_pair;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(output->renderer, target,
		&(struct wlr_buffer_pass_options){.signal_timeline = timeline, .signal_point = 1});
	if (!pass) goto done_pair;
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {.width = target->width, .height = target->height}, .color = {0},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	float weights[2] = {1 - t, t};
	for (int i = 0; i < 2; i++) {
		wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
			.texture = sources[i]->texture, .dst_box = boxes[i], .alpha = &weights[i],
			.filter_mode = WLR_SCALE_FILTER_NEAREST, .blend_mode = WLR_RENDER_BLEND_MODE_ADD,
			.transfer_function = sources[i]->transfer_function,
			.wait_timeline = sources[i]->wait_timeline, .wait_point = sources[i]->wait_point,
		});
	}
	/* Only compositor snapshots were sampled: no client output/release events. */
	if (wlr_render_pass_submit(pass)) result = snapshot_wrap(parent, output, scale,
		(struct wlr_fbox){anchor->x + target_box.x / (double)scale,
			anchor->y + target_box.y / (double)scale,
			target_box.width / (double)scale, target_box.height / (double)scale}, target, timeline, false);
 done_pair:
	wlr_drm_syncobj_timeline_unref(timeline);
	wlr_buffer_drop(target);
	return result;
}

bool wlr_scene_output_snapshot_supported(struct wlr_output *output) {
	return output && output->renderer && output->allocator &&
		scene_output_sdr(&(struct wlr_output_state){0}, output);
}
