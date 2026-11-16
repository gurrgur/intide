/* SPDX-License-Identifier: MIT
 * Included here to reuse the scene's sampling, transform and release contracts. */
#include "render/drm_format_set.h"
#include "render/dmabuf.h"
#include <linux/dma-buf.h>
#include <unistd.h>
#include <wlr/render/gles2.h>
#include <wlr/render/vulkan.h>
static void corner_finish(struct corner_tile *tile) {
	wlr_texture_destroy(tile->shadow_texture);
	wlr_texture_destroy(tile->raw_texture);
	wlr_texture_destroy(tile->texture);
	wlr_buffer_drop(tile->raw);
	wlr_buffer_drop(tile->result);
	for (int i = 0; i < AA_BINS; i++) {
		pixman_region32_fini(&tile->client[i]);
		pixman_region32_fini(&tile->border[i]);
	}
}

static void rounded_cache_destroy(struct rounded_cache *cache) {
	for (int i = 0; i < 4; i++) {
		corner_finish(&cache->tiles[i]);
	}
	wlr_drm_syncobj_timeline_unref(cache->timeline);
	wl_list_remove(&cache->destroy.link);
	wl_list_remove(&cache->link);
	wl_list_remove(&cache->output_link);
	free(cache);
}

static void rounded_output_destroy(struct wl_listener *listener, void *data) {
	struct rounded_cache *cache = wl_container_of(listener, cache, destroy);
	rounded_cache_destroy(cache);
}

static void rounded_destroy(struct scene_rounded *rounded) {
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	rounded_damage_region(rounded->node, &damage);
	struct wlr_scene *scene = scene_node_get_root(rounded->node);
	scene_update_region(scene, &damage);
	scene_damage_outputs(scene, &damage);
	pixman_region32_fini(&damage);
	struct rounded_cache *cache, *tmp;
	wl_list_for_each_safe(cache, tmp, &rounded->caches, link) {
		rounded_cache_destroy(cache);
	}
	rounded->node->rounded_owner = NULL;
	if (rounded->frame) {
		rounded->frame->rounded_owner = NULL;
	}
	if (rounded->extra) {
		rounded->extra->rounded_owner = NULL;
	}
	if (rounded->shadow) rounded->shadow->rounded_owner = NULL;
	free(rounded);
}

void wlr_scene_tree_set_rounded_shadow(struct wlr_scene_tree *tree,
		struct wlr_scene_tree *shadow, const struct wlr_rounded_shadow *material) {
	struct scene_rounded *rounded = tree->node.rounded_owner;
	if (!rounded || (rounded->node != &tree->node && rounded->extra != &tree->node)) return;
	struct wlr_scene_node *node = shadow ? &shadow->node : NULL;
	if (rounded->shadow == node && memcmp(&rounded->material, material, sizeof(*material)) == 0) return;
	scene_node_update(rounded->node, NULL);
	struct rounded_cache *cache, *tmp;
	wl_list_for_each_safe(cache, tmp, &rounded->caches, link) rounded_cache_destroy(cache);
	if (rounded->shadow) rounded->shadow->rounded_owner = NULL;
	rounded->shadow = node;
	rounded->material = *material;
	if (node) {
		assert(!node->rounded_owner || node->rounded_owner == rounded);
		node->rounded_owner = rounded;
		scene_node_update(node, NULL);
	}
	scene_node_update(rounded->node, NULL);
}

static void rounded_set(struct wlr_scene_tree *tree, struct wlr_scene_tree *frame,
		struct wlr_scene_tree *extra, int width, int height, int radius,
		int border, bool four, int caption, const float color[static 4]) {
	struct scene_rounded *rounded = tree->node.rounded_owner;
	assert(!rounded || rounded->node == &tree->node || rounded->extra == &tree->node);
	if (extra && extra->node.rounded_owner && extra->node.rounded_owner != rounded) {
		rounded_destroy(extra->node.rounded_owner);
	}
	if (rounded && frame && rounded->frame == &frame->node &&
			width == rounded->width && height == rounded->height &&
			radius == rounded->radius && border == rounded->border &&
			four == rounded->four && rounded->node == &tree->node &&
			rounded->extra == (extra ? &extra->node : NULL) && rounded->caption == caption) {
		if (memcmp(color, rounded->color, sizeof(rounded->color)) != 0) {
			memcpy(rounded->color, color, sizeof(rounded->color));
			struct rounded_cache *cache, *tmp;
			wl_list_for_each_safe(cache, tmp, &rounded->caches, link) rounded_cache_destroy(cache);
			scene_node_update(&tree->node, NULL);
			scene_node_update(&frame->node, NULL);
		}
		return;
	}
	if (rounded && frame && rounded->frame == &frame->node && rounded->node == &tree->node &&
			rounded->extra == (extra ? &extra->node : NULL) && four == rounded->four &&
			rounded->caption == caption && width > 0 && height > 0 && radius > 0) {
		/* Settled callers repeat the same shape every frame. */
		if (width == rounded->width && height == rounded->height &&
				radius == rounded->radius && border == rounded->border &&
				memcmp(color, rounded->color, sizeof(rounded->color)) == 0) {
			return;
		}
		/* Interactive resizes change the shape every frame. Keep the group and its
		 * per-output corner buffers; rounded_prepare() reshapes them in place
		 * instead of reallocating render targets and timelines per frame. */
		pixman_region32_t damage;
		pixman_region32_init(&damage);
		rounded_damage_region(rounded->node, &damage);
		struct wlr_scene *scene = scene_node_get_root(rounded->node);
		scene_update_region(scene, &damage);
		scene_damage_outputs(scene, &damage);
		pixman_region32_fini(&damage);
		bool recolor = memcmp(color, rounded->color, sizeof(rounded->color)) != 0;
		bool reshape = radius != rounded->radius || border != rounded->border;
		rounded->width = width;
		rounded->height = height;
		rounded->radius = radius;
		rounded->border = border;
		memcpy(rounded->color, color, sizeof(rounded->color));
		struct rounded_cache *cache, *tmp;
		wl_list_for_each_safe(cache, tmp, &rounded->caches, link) {
			if (recolor) {
				rounded_cache_destroy(cache);
			} else {
				cache->reshape |= reshape;
				for (int j = 0; j < 4; j++) cache->tiles[j].content = 0;
			}
		}
		scene_node_update(&tree->node, NULL);
		scene_node_update(&frame->node, NULL);
		if (extra) scene_node_update(&extra->node, NULL);
		return;
	}
	bool changed = rounded != NULL;
	if (rounded) {
		rounded_destroy(rounded);
		rounded = NULL;
	}
	if (frame && width > 0 && height > 0 && radius > 0) {
		rounded = calloc(1, sizeof(*rounded));
		if (rounded) {
			rounded->node = &tree->node;
			rounded->frame = &frame->node;
			rounded->extra = extra ? &extra->node : NULL;
			rounded->caption = caption;
			rounded->width = width;
			rounded->height = height;
			rounded->radius = radius;
			rounded->border = border;
			rounded->four = four;
			memcpy(rounded->color, color, sizeof(rounded->color));
			wl_list_init(&rounded->caches);
			tree->node.rounded_owner = frame->node.rounded_owner = rounded;
			if (extra) extra->node.rounded_owner = rounded;
			changed = true;
		}
	}
	/* Allocation failure retains the original hard input/render mask. */
	if (!changed) {
		return;
	}
	scene_node_update(&tree->node, NULL);
	if (frame) {
		scene_node_update(&frame->node, NULL);
	}
	if (extra) scene_node_update(&extra->node, NULL);
}

void wlr_scene_tree_set_rounded(struct wlr_scene_tree *tree,
		struct wlr_scene_tree *frame, int width, int height, int radius,
		int border, bool four, const float color[static 4]) {
	rounded_set(tree, frame, NULL, width, height, radius, border, four, 0, color);
}

void wlr_scene_tree_set_rounded_frame(struct wlr_scene_tree *caption,
		struct wlr_scene_tree *frame, struct wlr_scene_tree *client, int width,
		int height, int caption_height, int radius, int border, const float color[static 4]) {
	rounded_set(caption, frame, client, width, height + caption_height,
		radius, border, true, caption_height, color);
}

static struct wlr_box rounded_box(struct scene_rounded *rounded, int corner) {
	double x, y;
	wlr_scene_node_coords_f(rounded->node, &x, &y);
	int b = rounded->border, r = rounded->radius;
	if (corner < 2 && !rounded->caption && rounded->shadow) r = fmax(r, rounded->material.inset + b);
	double left = corner & 1 ? rounded->width + b - r : -b;
	double right = left + r, bottom = -b + r;
	if (corner < 2 && !rounded->caption && rounded->shadow) {
		if (corner & 1) left = fmax(left, rounded->width / 2.0);
		else right = fmin(right, rounded->width / 2.0);
		bottom = fmin(bottom, rounded->height + b - rounded->radius);
	}
	return geometry_bounds((struct wlr_fbox) {
		.x = x + left, .y = y + (corner & 2 ? rounded->height + b - r : -b),
		.width = right - left, .height = corner & 2 ? r : bottom + b,
	}, false);
}

/* A frame mask can change while its sibling content moves. Cached positions
 * retain the last pixels actually drawn, including fringe outside binary masks. */
static void rounded_damage_region(struct wlr_scene_node *node, pixman_region32_t *damage) {
	struct scene_rounded *rounded = rounded_owner(node);
	if (!rounded) {
		if (node->type == WLR_SCENE_NODE_TREE) {
			struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
			struct wlr_scene_node *child;
			wl_list_for_each(child, &tree->children, link) {
				rounded_damage_region(child, damage);
			}
		}
		return;
	}
	double x, y;
	wlr_scene_node_coords_f(rounded->node, &x, &y);
	struct wlr_box boxes[4];
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		boxes[i] = rounded_box(rounded, i);
		struct wlr_box box = boxes[i];
		pixman_region32_union_rect(damage, damage, box.x, box.y, box.width, box.height);
	}
	struct rounded_cache *cache;
	wl_list_for_each(cache, &rounded->caches, link) {
		for (int i = rounded->four ? 0 : 2; i < 4; i++) {
			struct wlr_box box = boxes[i];
			pixman_region32_union_rect(damage, damage,
				box.x + cache->x + cache->output->x - x,
				box.y + cache->y + cache->output->y - y, box.width, box.height);
		}
		if (wlr_scene_get_scene_output(scene_node_get_root(rounded->node),
				cache->output->output) != cache->output) {
			continue;
		}
		struct render_data data = {.output = cache->output,
			.scale = cache->output->output->scale, .transform = cache->output->output->transform,
			.logical = {.x = cache->output->x, .y = cache->output->y}};
		wlr_output_transformed_resolution(cache->output->output, &data.trans_width, &data.trans_height);
		struct wlr_box inner = rounded_geometry(rounded, &data);
		pixman_region32_t physical;
		pixman_region32_init(&physical);
		for (int i = rounded->four ? 0 : 2; i < 4; i++) {
			struct wlr_box old = cache->tiles[i].box;
			struct wlr_box next = rounded_tile_box(rounded, i, &data, inner);
			pixman_region32_union_rect(&physical, &physical, old.x, old.y, old.width, old.height);
			pixman_region32_union_rect(&physical, &physical, next.x, next.y, next.width, next.height);
		}
		/* Corner closure distributes over this union; cached boxes stay unchanged. */
		scene_output_damage(cache->output, &physical);
		pixman_region32_fini(&physical);
	}
}

static void rounded_opaque(struct wlr_scene_node *node, pixman_region32_t *opaque) {
	struct scene_rounded *rounded = rounded_owner(node);
	if (!rounded) {
		return;
	}
	pixman_region32_t corners;
	pixman_region32_init(&corners);
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		struct wlr_box box = rounded_box(rounded, i);
		pixman_region32_union_rect(&corners, &corners, box.x, box.y, box.width, box.height);
	}
	pixman_region32_subtract(opaque, opaque, &corners);
	pixman_region32_fini(&corners);
}

static struct rounded_cache *rounded_cache_get(struct scene_rounded *rounded,
		struct wlr_scene_output *output) {
	struct rounded_cache *cache;
	wl_list_for_each(cache, &rounded->caches, link) {
		if (cache->output == output) {
			return cache;
		}
	}
	return NULL;
}

static void rounded_render_clip(struct wlr_scene_node *node,
		const struct render_data *data, pixman_region32_t *region) {
	struct scene_rounded *rounded = rounded_owner(node);
	if (!rounded) {
		return;
	}
	struct rounded_cache *cache = rounded_cache_get(rounded, data->output);
	if (cache && cache->ready) {
		pixman_region32_t corners;
		pixman_region32_init(&corners);
		for (int i = rounded->four ? 0 : 2; i < 4; i++) {
			struct wlr_box box = cache->tiles[i].box;
			pixman_region32_union_rect(&corners, &corners, box.x, box.y, box.width, box.height);
		}
		pixman_region32_subtract(region, region, &corners);
		pixman_region32_fini(&corners);
	} else {
		/* Project the original mask exactly; conservative damage bounds are not clips. */
		double x, y;
		wlr_scene_node_coords_f(node, &x, &y);
		scene_render_clip(node, x, y, data, region, true);
	}
}

static bool rounded_inside(double x, double y, double width, double height,
		double radius, bool four) {
	if (x < 0 || y < 0 || x >= width || y >= height) {
		return false;
	}
	double r = fmin(radius, fmin(width / 2, four ? height / 2 : height));
	if (r <= 0) {
		return true;
	}
	double dx = x < r ? r - x : (x > width - r ? x - width + r : 0);
	double dy = y > height - r ? y - height + r : (four && y < r ? r - y : 0);
	return dx * dx + dy * dy <= r * r;
}

static struct wlr_box rounded_geometry(struct scene_rounded *rounded, const struct render_data *data) {
	double x, y;
	wlr_scene_node_coords_f(rounded->node, &x, &y);
	struct wlr_box box = {round((x - data->logical.x) * data->scale),
		round((y - data->logical.y) * data->scale),
		round(rounded->width * data->scale), round(rounded->height * data->scale)};
	if (rounded->extra) {
		wlr_scene_node_coords_f(rounded->extra, &x, &y);
		struct wlr_box client;
		if (scene_project_reference(rounded->extra,
				(struct wlr_fbox){x, y, rounded->width, rounded->height - rounded->caption},
				data->logical.x, data->logical.y, data->scale, &client)) {
			int caption = round(rounded->caption * data->scale);
			box = client; box.y -= caption; box.height += caption;
		}
	} else {
		scene_project_reference(rounded->node,
			(struct wlr_fbox){x, y, rounded->width, rounded->height},
			data->logical.x, data->logical.y, data->scale, &box);
	}
	return box;
}

static struct wlr_box rounded_tile_box(struct scene_rounded *rounded, int corner,
		const struct render_data *data, struct wlr_box inner) {
	int border = floor(rounded->border * data->scale);
	double radius = fmax(rounded->radius - rounded->border, 0) * data->scale;
	radius = fmin(radius, fmin(inner.width / 2.0, rounded->four ? inner.height / 2.0 : inner.height));
	radius += border;
	double extent = radius;
	bool extended = corner < 2 && !rounded->caption && rounded->shadow;
	if (extended) extent = fmax(extent, rounded->material.inset * data->scale + border);
	double left = corner & 1 ? inner.width + border - extent : -border;
	double right = left + extent, bottom = -border + extent;
	if (extended) {
		/* Outward rounding must not give adjacent tiles the same device pixel. */
		if (corner & 1) left = fmax(left, floor(inner.width / 2.0));
		else right = fmin(right, floor(inner.width / 2.0));
		bottom = fmin(bottom, floor(inner.height + border - radius));
	}
	double x = inner.x + left;
	double y = inner.y + (corner & 2 ? inner.height + border - extent : -border);
	struct wlr_box box = geometry_bounds((struct wlr_fbox){x, y, right - left,
		corner & 2 ? extent : bottom + border}, false);
	wlr_box_transform(&box, &box, wlr_output_transform_invert(data->transform),
		data->trans_width, data->trans_height);
	box.x -= data->tile_x; box.y -= data->tile_y;
	return box;
}

/* Beyond this bound, neither radius clamps nor opposite edges affect a tile. */
static bool rounded_saturated(struct scene_rounded *rounded,
		const struct wlr_box *inner, float scale) {
	if (rounded->radius < 0 || rounded->border < 0 ||
			(rounded->shadow && rounded->material.inset < 0)) {
		return false;
	}
	double border = floor(rounded->border * scale);
	double extent = fmax(rounded->radius - rounded->border, 0) * scale + border;
	if (rounded->shadow && !rounded->caption && rounded->four) {
		extent = fmax(extent, rounded->material.inset * scale + border);
	}
	double threshold = 2 * (ceil(fmax(extent, 0)) + 1) + 2;
	return inner->width >= threshold && inner->height >= threshold;
}

static bool rounded_bins(struct corner_tile *tile, struct scene_rounded *rounded,
		const struct render_data *data, struct wlr_box inner) {
	double ix = inner.x, iy = inner.y;
	double width = inner.width, height = inner.height;
	double radius = fmax(rounded->radius - rounded->border, 0) * data->scale;
	int border = floor(rounded->border * data->scale);
	uint8_t *pixels = rounded->shadow ? calloc(tile->box.width * tile->box.height, 4) : NULL;
	if (rounded->shadow && !pixels) return false;
	/* Every supersample needs two Gaussian factors, but each factor only depends on
	 * an integer kernel offset below size + inset: tabulate exactly those values. */
	const struct wlr_rounded_shadow *material = &rounded->material;
	int kernel = material->size + material->inset;
	double *axis = pixels && kernel > 0 ? calloc(kernel, sizeof(*axis)) : NULL;
	if (pixels && kernel > 0 && !axis) {
		free(pixels);
		return false;
	}
	for (int v = 0; axis && v < kernel; v++) axis[v] = wlr_rounded_shadow_kernel(v, kernel);
	for (int y = 0; y < tile->box.height; y++) {
		for (int x = 0; x < tile->box.width; x++) {
			int client = 0, outer = 0;
			double shadow[4] = {0};
			for (int sy = 0; sy < AA_SAMPLES; sy++) {
				for (int sx = 0; sx < AA_SAMPLES; sx++) {
					struct wlr_fbox point = {
						.x = data->tile_x + tile->box.x + x + (sx + .5) / AA_SAMPLES,
						.y = data->tile_y + tile->box.y + y + (sy + .5) / AA_SAMPLES,
					};
					int bw = data->transform & WL_OUTPUT_TRANSFORM_90 ? data->trans_height : data->trans_width;
					int bh = data->transform & WL_OUTPUT_TRANSFORM_90 ? data->trans_width : data->trans_height;
					wlr_fbox_transform(&point, &point, data->transform, bw, bh);
					double px = point.x - ix, py = point.y - iy;
					bool in_outer = rounded_inside(px + border, py + border,
						width + 2 * border, height + 2 * border,
						radius + border, rounded->four);
					bool in_client = in_outer && rounded_inside(px, py, width, height, radius, rounded->four);
					outer += in_outer;
					client += in_client;
					if (pixels && !in_client) {
						uint8_t rgba[4];
						double vx = fmax(floor(material->inset - fmin(px, width - px) / data->scale), 0);
						double vy = fmax(floor(material->inset -
							(rounded->four ? fmin(py, height - py) : height - py) / data->scale), 0);
						wlr_rounded_shadow_color(material, vx < kernel && vy < kernel ?
							axis[(int)vx] * axis[(int)vy] : 0, rgba);
						double weight = in_outer ? 1 - rounded->color[3] : 1;
						for (int c = 0; c < 4; c++) shadow[c] += rgba[c] * weight / (AA_BINS - 1);
					}
				}
			}
			if (pixels) {
				uint8_t *p = pixels + 4 * (y * tile->box.width + x);
				p[0] = lround(shadow[2]); p[1] = lround(shadow[1]);
				p[2] = lround(shadow[0]); p[3] = lround(shadow[3]);
			}
			if (client) {
				pixman_region32_union_rect(&tile->client[client], &tile->client[client], x, y, 1, 1);
			}
			if (outer > client) {
				int ring = outer - client;
				pixman_region32_union_rect(&tile->border[ring], &tile->border[ring], x, y, 1, 1);
			}
		}
	}
	free(axis);
	wlr_texture_destroy(tile->shadow_texture);
	tile->shadow_texture = pixels ? wlr_texture_from_pixels(data->output->output->renderer,
		DRM_FORMAT_ARGB8888, tile->box.width * 4, tile->box.width, tile->box.height, pixels) : NULL;
	free(pixels);
	return !rounded->shadow || tile->shadow_texture;
}

static bool corner_allocate(struct corner_tile *tile, struct wlr_output *output, int side) {
	const struct wlr_drm_format_set *render = wlr_renderer_get_render_formats(output->renderer);
	const struct wlr_drm_format_set *sample = wlr_renderer_get_texture_formats(
		output->renderer, output->allocator->buffer_caps);
	if (!render || !sample) {
		return false;
	}
	const struct wlr_drm_format *rf = wlr_drm_format_set_get(render, DRM_FORMAT_ARGB8888);
	const struct wlr_drm_format *sf = wlr_drm_format_set_get(sample, DRM_FORMAT_ARGB8888);
	if (!rf || !sf) {
		return false;
	}
	struct wlr_drm_format format = {0};
	if (!wlr_drm_format_intersect(&format, rf, sf)) {
		return false;
	}
	tile->raw = wlr_allocator_create_buffer(output->allocator, side, side, &format);
	tile->result = wlr_allocator_create_buffer(output->allocator, side, side, &format);
	wlr_drm_format_finish(&format);
	if (!tile->raw || !tile->result) {
		return false;
	}
	tile->raw_texture = wlr_texture_from_buffer(output->renderer, tile->raw);
	tile->texture = wlr_texture_from_buffer(output->renderer, tile->result);
	return tile->raw_texture && tile->texture;
}

static bool scene_output_sdr(const struct wlr_output_state *state, struct wlr_output *output) {
	/* shortcut: Vulkan target readback control fails on this builder; enable
	 * only after its group/color/synchronization pixel tests pass. */
	if (wlr_renderer_is_vk(output->renderer)) {
		return false;
	}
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

static bool rounded_sdr(struct scene_rounded *rounded, struct render_list_entry *entries,
		int len, const struct wlr_output_state *state, struct wlr_output *output) {
	if (!scene_output_sdr(state, output)) return false;
	for (int i = 0; i < len; i++) {
		if (!rounded_content(rounded, entries[i].node) || entries[i].node->type != WLR_SCENE_NODE_BUFFER) {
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

static struct rounded_cache *rounded_cache_create(struct scene_rounded *rounded,
		const struct render_data *data, struct wlr_box inner) {
	if (ceil(rounded->radius * data->scale) + 1 > AA_MAX_TILE) {
		return NULL;
	}
	struct rounded_cache *cache = calloc(1, sizeof(*cache));
	if (!cache) {
		return NULL;
	}
	cache->rounded = rounded;
	cache->output = data->output;
	cache->scale = data->scale;
	cache->transform = data->transform;
	cache->width = data->trans_width;
	cache->height = data->trans_height;
	cache->inner = inner;
	wlr_scene_node_coords_f(rounded->node, &cache->x, &cache->y);
	cache->x -= data->logical.x;
	cache->y -= data->logical.y;
	wl_list_insert(&rounded->caches, &cache->link);
	if (!data->output->rounded_caches.next) wl_list_init(&data->output->rounded_caches);
	wl_list_insert(&data->output->rounded_caches, &cache->output_link);
	cache->destroy.notify = rounded_output_destroy;
	wl_signal_add(&data->output->events.destroy, &cache->destroy);
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < AA_BINS; j++) {
			pixman_region32_init(&cache->tiles[i].client[j]);
			pixman_region32_init(&cache->tiles[i].border[j]);
		}
	}
	if (data->output->in_timeline) {
		cache->timeline = wlr_drm_syncobj_timeline_create(
			wlr_renderer_get_drm_fd(data->output->output->renderer));
		if (!cache->timeline) {
			rounded_cache_destroy(cache);
			return NULL;
		}
	}
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		struct corner_tile *tile = &cache->tiles[i];
		tile->box = rounded_tile_box(rounded, i, data, inner);
		if (tile->box.width <= 0 || tile->box.height <= 0 ||
				tile->box.width > AA_MAX_TILE || tile->box.height > AA_MAX_TILE ||
				!corner_allocate(tile, data->output->output, fmax(tile->box.width, tile->box.height))) {
			rounded_cache_destroy(cache);
			return NULL;
		}
		data->output->rounded_stats.allocations += 2;
		if (!rounded_bins(tile, rounded, data, inner)) {
			rounded_cache_destroy(cache);
			return NULL;
		}
	}
	return cache;
}

static void rounded_clear(struct wlr_render_pass *pass, struct corner_tile *tile) {
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
		.box = { .width = tile->raw->width, .height = tile->raw->height },
		.color = {0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
}

/* Explicit output passes omit implicit read fences. Bridge completion back
 * into the cached DMA-BUF reservation before reusing it as a render target. */
static bool rounded_reuse(struct wlr_buffer *buffer,
		struct wlr_drm_syncobj_timeline *timeline, uint64_t point) {
	if (!timeline || !point) {
		return true;
	}
	struct wlr_dmabuf_attributes dmabuf;
	if (!wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
		return false;
	}
	int fd = wlr_drm_syncobj_timeline_export_sync_file(timeline, point);
	if (fd < 0) {
		return false;
	}
	bool ok = true;
	for (int i = 0; i < dmabuf.n_planes; i++) {
		ok &= dmabuf_import_sync_file(dmabuf.fd[i], DMA_BUF_SYNC_READ, fd);
	}
	close(fd);
	return ok;
}

static bool corner_damaged(struct corner_tile *tile, const struct render_data *data) {
	pixman_box32_t box = { tile->box.x, tile->box.y,
		tile->box.x + tile->box.width, tile->box.y + tile->box.height };
	return pixman_region32_contains_rectangle(&data->damage, &box) != PIXMAN_REGION_OUT;
}

/* Raw tiles hold only the group's own content, cleared to transparency, and every
 * content box is projected relative to the snapped group origin. While no content
 * revision changes and the content boxes keep their offset to that origin, a
 * produced result only translates with the group, so it can be drawn again
 * without offscreen passes. This is what keeps interactive moves cheap. */
static uint64_t rounded_signature_mix(uint64_t hash, uint64_t value) {
	hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
	return hash;
}

static uint64_t rounded_content_signature(struct scene_rounded *rounded,
		struct render_list_entry *entries, int len, const struct render_data *data,
		struct wlr_box inner) {
	/* Own translation leaves local content intact; descendant moves still count. */
	uint64_t hash = rounded_signature_mix(1,
		rounded->node->visual_revision - rounded->node->local_position_revision);
	if (rounded->extra) hash = rounded_signature_mix(hash,
		rounded->extra->visual_revision - rounded->extra->local_position_revision);
	pixman_region32_t corners;
	pixman_region32_init(&corners);
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		struct wlr_box tile = rounded_tile_box(rounded, i, data, inner);
		pixman_region32_union_rect(&corners, &corners, tile.x, tile.y, tile.width, tile.height);
	}
	for (int i = 0; i < len; i++) {
		struct wlr_scene_node *node = entries[i].node;
		if (!rounded_content(rounded, node)) continue;
		struct wlr_box box = scene_project_box(node, entries[i].x - data->logical.x,
			entries[i].y - data->logical.y, data->scale);
		hash = rounded_signature_mix(hash, (uintptr_t)node);
		hash = rounded_signature_mix(hash, (uint32_t)(box.x - inner.x) | (uint64_t)(uint32_t)(box.y - inner.y) << 32);
		hash = rounded_signature_mix(hash, (uint32_t)box.width | (uint64_t)(uint32_t)box.height << 32);
		/* Stationary ancestor clips or occluders can change raw pixels on a move. */
		if (node->frame_shape && node->frame_ring) {
			int b = floor(node->frame_border * data->scale);
			box.x -= b; box.y -= b;
			box.width += 2 * b; box.height += 2 * b;
		}
		struct wlr_box origin = inner;
		wlr_box_transform(&origin, &origin, wlr_output_transform_invert(data->transform),
			data->trans_width, data->trans_height);
		wlr_box_transform(&box, &box, wlr_output_transform_invert(data->transform),
			data->trans_width, data->trans_height);
		pixman_region32_t clip;
		pixman_region32_init(&clip);
		scene_entry_clip(&entries[i], data, &clip);
		pixman_region32_intersect(&clip, &clip, &corners);
		pixman_region32_intersect_rect(&clip, &clip,
			box.x - data->tile_x, box.y - data->tile_y, box.width, box.height);
		pixman_region32_translate(&clip, data->tile_x - origin.x, data->tile_y - origin.y);
		int count;
		pixman_box32_t *rects = pixman_region32_rectangles(&clip, &count);
		hash = rounded_signature_mix(hash, count);
		for (int j = 0; j < count; j++) {
			hash = rounded_signature_mix(hash, (uint32_t)rects[j].x1 | (uint64_t)(uint32_t)rects[j].y1 << 32);
			hash = rounded_signature_mix(hash, (uint32_t)rects[j].x2 | (uint64_t)(uint32_t)rects[j].y2 << 32);
		}
		pixman_region32_fini(&clip);
	}
	pixman_region32_fini(&corners);
	return hash ? hash : 1;
}

static bool rounded_produce(struct rounded_cache *cache, struct render_list_entry *entries,
		int len, const struct render_data *data) {
	struct scene_rounded *rounded = cache->rounded;
	struct wlr_renderer *renderer = data->output->output->renderer;
	uint64_t content = 0;
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		struct corner_tile *tile = &cache->tiles[i];
		if (!corner_damaged(tile, data)) {
			continue;
		}
		if (!content) {
			content = rounded_content_signature(rounded, entries, len, data, cache->inner);
		}
		if (tile->content == content) {
			continue;
		}
		tile->content = 0;
		if (!rounded_reuse(tile->raw, cache->timeline, cache->result_point[i]) ||
				!rounded_reuse(tile->result, data->output->in_timeline, cache->output_point)) {
			return false;
		}
		cache->raw_point[i] = ++cache->point;
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, tile->raw,
			&(struct wlr_buffer_pass_options) {
				.signal_timeline = cache->timeline, .signal_point = cache->raw_point[i],
			});
		if (!pass) {
			return false;
		}
		data->output->rounded_stats.passes++;
		data->output->rounded_stats.draws++;
		data->output->rounded_stats.pixels += tile->raw->width * tile->raw->height;
		rounded_clear(pass, tile);
		struct render_data raw = *data;
		raw.render_pass = pass;
		raw.raw_corner = true;
		raw.tile_x = data->tile_x + tile->box.x;
		raw.tile_y = data->tile_y + tile->box.y;
		pixman_region32_init_rect(&raw.damage, 0, 0, tile->box.width, tile->box.height);
		for (int j = len - 1; j >= 0; j--) {
			entries[j].sampled_corner = false;
			if (rounded_content(rounded, entries[j].node)) {
				scene_entry_render(&entries[j], &raw);
			}
		}
		pixman_region32_fini(&raw.damage);
		if (!wlr_render_pass_submit(pass)) {
			return false;
		}
		/* Publish client release points only after the producer was submitted.
		 * A later tile/output allocation failure cannot strand these points. */
		for (int j = 0; j < len; j++) {
			if (entries[j].sampled_corner) {
				struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(entries[j].node);
				struct wlr_scene_output_sample_event event = {
					.output = data->snapshot && buffer->primary_output ? buffer->primary_output : data->output,
					.release_timeline = cache->timeline,
					.release_point = cache->raw_point[i],
				};
				wl_signal_emit_mutable(&buffer->events.output_sample, &event);
			}
		}
		cache->result_point[i] = ++cache->point;
		pass = wlr_renderer_begin_buffer_pass(renderer, tile->result,
			&(struct wlr_buffer_pass_options) {
				.signal_timeline = cache->timeline, .signal_point = cache->result_point[i],
			});
		if (!pass) {
			return false;
		}
		data->output->rounded_stats.passes++;
		data->output->rounded_stats.draws++;
		data->output->rounded_stats.pixels += tile->result->width * tile->result->height;
		rounded_clear(pass, tile);
		for (int bin = 1; bin < AA_BINS; bin++) {
			float alpha = (float)bin / (AA_BINS - 1);
			if (pixman_region32_not_empty(&tile->client[bin])) {
				data->output->rounded_stats.draws++;
				wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options) {
					.texture = tile->raw_texture,
					.alpha = &alpha, .clip = &tile->client[bin],
					.filter_mode = WLR_SCALE_FILTER_NEAREST,
					.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
					.blend_mode = WLR_RENDER_BLEND_MODE_ADD,
					.wait_timeline = cache->timeline, .wait_point = cache->raw_point[i],
				});
			}
			if (rounded->color[3] > 0 && pixman_region32_not_empty(&tile->border[bin])) {
				data->output->rounded_stats.draws++;
				wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options) {
					.box = { .width = tile->box.width, .height = tile->box.height },
					.color = { rounded->color[0] * alpha, rounded->color[1] * alpha,
						rounded->color[2] * alpha, rounded->color[3] * alpha },
					.clip = &tile->border[bin], .blend_mode = WLR_RENDER_BLEND_MODE_ADD,
				});
			}
		}
		if (tile->shadow_texture) {
			data->output->rounded_stats.draws++;
			wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options) {
				.texture = tile->shadow_texture,
				.dst_box = {.width = tile->box.width, .height = tile->box.height},
				.filter_mode = WLR_SCALE_FILTER_NEAREST,
				.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
				.blend_mode = WLR_RENDER_BLEND_MODE_ADD,
			});
		}
		if (!wlr_render_pass_submit(pass)) {
			return false;
		}
		tile->content = content;
	}
	return true;
}

static bool rounded_prepare(struct render_list_entry *entries, int len,
		const struct render_data *data, const struct wlr_output_state *state) {
	/* Reset before visiting: each group is prepared once even with many leaves. */
	for (int i = 0; i < len; i++) {
		struct scene_rounded *rounded = rounded_owner(entries[i].node);
		struct rounded_cache *cache = rounded ? rounded_cache_get(rounded, data->output) : NULL;
		if (cache) {
			cache->ready = false;
			cache->drawn = false;
		}
	}
	for (int i = 0; i < len; i++) {
		struct scene_rounded *rounded = rounded_owner(entries[i].node);
		if (!rounded || !rounded_content(rounded, entries[i].node)) {
			continue;
		}
		struct rounded_cache *cache = rounded_cache_get(rounded, data->output);
		if (cache && cache->ready) {
			continue;
		}
		if (!rounded_sdr(rounded, entries, len, state, data->output->output)) {
			continue;
		}
		double x, y;
		wlr_scene_node_coords_f(rounded->node, &x, &y);
		if (cache && cache->scale != data->scale) {
			rounded_cache_destroy(cache);
			cache = NULL;
		}
		struct wlr_box inner = rounded_geometry(rounded, data);
		/* A reshaped group (radius/border) needs new coverage even at equal size. */
		bool same_size = cache && !cache->reshape &&
			inner.width == cache->inner.width && inner.height == cache->inner.height;
		if (cache && (!same_size || cache->transform != data->transform || cache->width != data->trans_width ||
				cache->height != data->trans_height || cache->x != x - data->logical.x ||
				cache->y != y - data->logical.y)) {
			/* rounded_geometry() snaps the group to whole device pixels and every
			 * tile/bin/shadow sample is relative to it, so coverage only depends on
			 * the projected size and the output orientation. Interactive moves at
			 * fractional cursor positions then just translate the cached tiles. */
			bool same_output = cache->transform == data->transform &&
				cache->width == data->trans_width && cache->height == data->trans_height;
			bool same_phase = same_size && same_output;
			bool reuse_coverage = !cache->reshape && same_output &&
				rounded_saturated(rounded, &cache->inner, data->scale) &&
				rounded_saturated(rounded, &inner, data->scale);
			cache->inner = inner;
			cache->reshape = false;
			cache->transform = data->transform;
			cache->width = data->trans_width;
			cache->height = data->trans_height;
			cache->x = x - data->logical.x;
			cache->y = y - data->logical.y;
			for (int j = rounded->four ? 0 : 2; j < 4; j++) {
				struct corner_tile *tile = &cache->tiles[j];
				struct wlr_box old = tile->box;
				tile->box = rounded_tile_box(rounded, j, data, inner);
				if (same_phase) {
					continue;
				}
				/* Resized tiles keep their render targets while they still fit. */
				if (tile->box.width <= 0 || tile->box.height <= 0 ||
						tile->box.width > tile->raw->width || tile->box.height > tile->raw->height) {
					rounded_cache_destroy(cache);
					cache = NULL;
					break;
				}
				tile->content = 0;
				if (reuse_coverage && old.width == tile->box.width && old.height == tile->box.height) {
					continue;
				}
				for (int bin = 0; bin < AA_BINS; bin++) {
					pixman_region32_clear(&tile->client[bin]);
					pixman_region32_clear(&tile->border[bin]);
				}
				if (!rounded_bins(tile, rounded, data, inner)) {
					rounded_cache_destroy(cache);
					cache = NULL;
					break;
				}
			}
		}
		if (!cache) {
			cache = rounded_cache_create(rounded, data, inner);
		}
		if (!cache) {
			continue; // hard-clip fallback, never expose unrounded pixels
		}
		if (!rounded_produce(cache, entries, len, data)) {
			/* Submitted raw reads have independent producer release points. */
			rounded_cache_destroy(cache);
			continue;
		}
		cache->ready = true;
	}
	return true;
}

static void rounded_render(struct scene_rounded *rounded, const struct render_data *data) {
	struct rounded_cache *cache = rounded_cache_get(rounded, data->output);
	if (!cache || !cache->ready || cache->drawn) {
		return;
	}
	cache->drawn = true;
	cache->output_point = data->output->in_point;
	bool gles2 = wlr_renderer_is_gles2(data->output->output->renderer);
	uint64_t result_point = 0;
	if (gles2) {
		/* Published result fences share one ordered GL context, including retained tiles. */
		for (int i = rounded->four ? 0 : 2; i < 4; i++) {
			if (cache->result_point[i] > result_point) result_point = cache->result_point[i];
		}
	}
	size_t initial_flushes = data->output->rounded_stats.flushes;
	for (int i = rounded->four ? 0 : 2; i < 4; i++) {
		struct corner_tile *tile = &cache->tiles[i];
		if (!corner_damaged(tile, data)) {
			continue;
		}
		data->output->rounded_stats.draws++;
		wlr_render_pass_add_texture(data->render_pass, &(struct wlr_render_texture_options) {
			.texture = tile->texture, .dst_box = tile->box,
			.src_box = { .width = tile->box.width, .height = tile->box.height },
			.clip = &data->damage, .filter_mode = WLR_SCALE_FILTER_NEAREST,
			.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
			.wait_timeline = cache->timeline,
			.wait_point = gles2 ? result_point : cache->result_point[i],
			.private_corner_flushes = data->output->rounded_stats.flushes == initial_flushes ?
				&data->output->rounded_stats.flushes : NULL,
		});
	}
}
