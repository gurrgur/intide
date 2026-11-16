/* SPDX-License-Identifier: MIT
 * Output-pixel decoration coverage, shared by square/round rings and captions.
 * No allocation-dependent texture path: all render backends use the same mask. */
void wlr_scene_node_set_frame(struct wlr_scene_node *node, double radius,
		double border, bool ring, bool top_only) {
	assert(radius >= 0 && border >= 0 && isfinite(radius) && isfinite(border));
	if (node->frame_reference) node->frame_reference->node.frame_reference_root = true;
	if (node->frame_shape && node->frame_radius == radius && node->frame_border == border &&
			node->frame_ring == ring && node->frame_top == top_only) return;
	node->frame_shape = true;
	node->frame_radius = radius;
	node->frame_border = border;
	node->frame_ring = ring;
	node->frame_top = top_only;
	scene_node_update(node, NULL);
}

void wlr_scene_rect_set_frame_top_color(struct wlr_scene_rect *rect, const float *color, double inset) {
	assert(isfinite(inset) && inset >= 0);
	bool enabled = color != NULL;
	if (rect->frame_top_override == enabled && rect->frame_top_inset == inset &&
			(!color || !memcmp(rect->frame_top_color, color, sizeof(rect->frame_top_color)))) return;
	rect->frame_top_override = enabled;
	rect->frame_top_inset = inset;
	if (color) memcpy(rect->frame_top_color, color, sizeof(rect->frame_top_color));
	scene_node_update(&rect->node, NULL);
}

static bool frame_inside(double x, double y, double w, double h, double r, bool top) {
	if (x < 0 || y < 0 || x >= w || y >= h) return false;
	r = fmin(r, fmin(w / 2, h / (top ? 1 : 2)));
	double dx = x < r ? r - x : fmax(0, x - w + r);
	double dy = y < r ? r - y : (top ? 0 : fmax(0, y - h + r));
	return dx * dx + dy * dy <= r * r;
}

static int frame_coverage(struct wlr_scene_node *node, struct wlr_box inner,
		int b, double r, int x, int y) {
	int coverage = 0;
	for (int sy = 0; sy < AA_SAMPLES; sy++) {
		for (int sx = 0; sx < AA_SAMPLES; sx++) {
			double px = x + (sx + .5) / AA_SAMPLES - inner.x;
			double py = y + (sy + .5) / AA_SAMPLES - inner.y;
			bool in = frame_inside(px, py, inner.width, inner.height, r, node->frame_top);
			coverage += node->frame_ring ? !in && frame_inside(px + b, py + b,
				inner.width + 2 * b, inner.height + 2 * b, node->frame_radius > 0 ? r + b : 0, node->frame_top) : in;
		}
	}
	return coverage;
}

static void frame_regions(struct wlr_scene_node *node, struct wlr_box inner,
		const struct render_data *data, pixman_region32_t bins[static AA_BINS]) {
	int b = floor(node->frame_border * data->scale);
	double r = fmax(node->frame_radius - node->frame_border, 0) * data->scale;
	r = fmin(r, fmin(inner.width / 2.0, node->frame_top ? inner.height : inner.height / 2.0));
	int left = inner.x - b, right = inner.x + inner.width + b;
	int top = inner.y - b, bottom = inner.y + inner.height + b;
	if (!node->frame_ring) { left += b; right -= b; top += b; bottom -= b; }
	if (node->frame_ring && !b) return;
	/* Middle strips are exact integer spans; supersample corner pixels only. */
	for (int y = top; y < bottom; y++) {
		int last = 0, start = left;
		for (int x = left; x <= right; x++) {
			int coverage = 0;
			bool middle_y = y >= inner.y + r &&
				(node->frame_top || y + 1 <= inner.y + inner.height - r);
			if (x < right) {
				if (middle_y) {
					bool in = x >= inner.x && x < inner.x + inner.width;
					coverage = (node->frame_ring ? !in : in) ? AA_BINS - 1 : 0;
				} else {
					coverage = frame_coverage(node, inner, b, r, x, y);
				}
			}
			if (coverage != last) {
				if (last) pixman_region32_union_rect(&bins[last], &bins[last], start, y, x - start, 1);
				start = x; last = coverage;
			}
			/* Skip flat center of a row, including the empty ring interior. */
			int center = ceil(inner.x + r), end = floor(inner.x + inner.width - r);
			if (x >= center && x < end - 1) x = end - 1;
		}
	}
	for (int i = 1; i < AA_BINS; i++) {
		wlr_region_transform(&bins[i], &bins[i], wlr_output_transform_invert(data->transform),
			data->trans_width, data->trans_height);
		pixman_region32_translate(&bins[i], -data->tile_x, -data->tile_y);
	}
}

struct scene_frame_cache {
	struct scene_frame_cache *next;
	struct wlr_scene_node *node;
	struct wlr_scene_output *output;
	struct wl_listener destroy;
	struct wlr_box inner;
	float scale;
	enum wl_output_transform transform;
	int width, height, tile_x, tile_y;
	double radius, border;
	bool ring, top, ready, fractional_valid;
	pixman_region32_t bins[AA_BINS], fractional;
};

static void frame_cache_destroy(struct scene_frame_cache *cache) {
	struct scene_frame_cache **link = &cache->node->frame_cache;
	while (*link != cache) link = &(*link)->next;
	*link = cache->next;
	wl_list_remove(&cache->destroy.link);
	for (int i = 0; i < AA_BINS; i++) pixman_region32_fini(&cache->bins[i]);
	pixman_region32_fini(&cache->fractional);
	free(cache);
}

static void frame_output_destroy(struct wl_listener *listener, void *data) {
	struct scene_frame_cache *cache = wl_container_of(listener, cache, destroy);
	frame_cache_destroy(cache);
}

static void frame_finish(struct wlr_scene_node *node) {
	while (node->frame_cache) frame_cache_destroy(node->frame_cache);
}

static struct scene_frame_cache *frame_cache_get(struct wlr_scene_node *node,
		struct wlr_box inner, const struct render_data *data) {
	struct scene_frame_cache *cache = node->frame_cache;
	while (cache && cache->output != data->output) cache = cache->next;
	if (!cache) {
		cache = calloc(1, sizeof(*cache));
		if (!cache) return NULL; // identical uncached raster fallback
		cache->node = node; cache->output = data->output;
		cache->next = node->frame_cache; node->frame_cache = cache;
		cache->destroy.notify = frame_output_destroy;
		wl_signal_add(&data->output->events.destroy, &cache->destroy);
		for (int i = 0; i < AA_BINS; i++) pixman_region32_init(&cache->bins[i]);
		pixman_region32_init(&cache->fractional);
	}
	bool reusable = cache->ready && cache->scale == data->scale && cache->transform == data->transform &&
		cache->width == data->trans_width && cache->height == data->trans_height &&
		cache->inner.width == inner.width && cache->inner.height == inner.height &&
		cache->radius == node->frame_radius && cache->border == node->frame_border &&
		cache->ring == node->frame_ring && cache->top == node->frame_top;
	if (reusable) {
		struct wlr_box old = cache->inner, next = inner;
		wlr_box_transform(&old, &old, wlr_output_transform_invert(data->transform),
			data->trans_width, data->trans_height);
		wlr_box_transform(&next, &next, wlr_output_transform_invert(data->transform),
			data->trans_width, data->trans_height);
		int dx = next.x - old.x + cache->tile_x - data->tile_x;
		int dy = next.y - old.y + cache->tile_y - data->tile_y;
		if (dx || dy) {
			for (int i = 1; i < AA_BINS; i++) pixman_region32_translate(&cache->bins[i], dx, dy);
			if (cache->fractional_valid) pixman_region32_translate(&cache->fractional, dx, dy);
		}
	} else {
		for (int i = 0; i < AA_BINS; i++) pixman_region32_clear(&cache->bins[i]);
		frame_regions(node, inner, data, cache->bins);
		pixman_region32_clear(&cache->fractional);
		cache->fractional_valid = true;
		for (int i = 1; i < AA_BINS - 1; i++) {
			if (!pixman_region32_union(&cache->fractional, &cache->fractional, &cache->bins[i])) {
				cache->fractional_valid = false;
				break;
			}
		}
	}
	cache->ready = true; cache->inner = inner;
	cache->scale = data->scale; cache->transform = data->transform;
	cache->width = data->trans_width; cache->height = data->trans_height;
	cache->tile_x = data->tile_x; cache->tile_y = data->tile_y;
	cache->radius = node->frame_radius; cache->border = node->frame_border;
	cache->ring = node->frame_ring; cache->top = node->frame_top;
	return cache;
}
