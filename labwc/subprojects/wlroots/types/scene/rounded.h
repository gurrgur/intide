/* SPDX-License-Identifier: MIT
 * Private corner-only compositing. Included by wlr_scene.c. */
#include <wlr/util/rounded_shadow.h>
#define AA_SAMPLES 8
#define AA_BINS (AA_SAMPLES * AA_SAMPLES + 1)
#define AA_MAX_TILE 256

struct scene_rounded;
struct corner_tile {
	struct wlr_box box;
	struct wlr_buffer *raw, *result;
	struct wlr_texture *raw_texture, *texture, *shadow_texture;
	pixman_region32_t client[AA_BINS], border[AA_BINS];
	/* Content signature the result was produced from; 0 forces a producer pass. */
	uint64_t content;
};
struct rounded_cache {
	struct wl_list link, output_link;
	struct scene_rounded *rounded;
	struct wlr_scene_output *output;
	struct wl_listener destroy;
	struct corner_tile tiles[4];
	struct wlr_box inner;
	struct wlr_drm_syncobj_timeline *timeline;
	uint64_t point, output_point;
	uint64_t raw_point[4], result_point[4];
	float scale;
	enum wl_output_transform transform;
	double x, y;
	int width, height;
	bool ready, drawn;
	bool reshape; /* radius/border changed; recompute coverage before use */
};
struct scene_rounded {
	struct wlr_scene_node *node, *frame, *extra, *shadow;
	struct wlr_rounded_shadow material;
	int width, height, radius, border, caption;
	bool four;
	float color[4];
	struct wl_list caches;
};
static void rounded_destroy(struct scene_rounded *rounded);
static void rounded_cache_destroy(struct rounded_cache *cache);
static void rounded_damage_region(struct wlr_scene_node *node, pixman_region32_t *damage);
static struct wlr_box rounded_box(struct scene_rounded *rounded, int corner);
static struct wlr_box rounded_tile_box(struct scene_rounded *rounded, int corner,
	const struct render_data *data, struct wlr_box inner);
static void rounded_opaque(struct wlr_scene_node *node, pixman_region32_t *opaque);
static void rounded_render_clip(struct wlr_scene_node *node,
	const struct render_data *data, pixman_region32_t *region);
static bool rounded_prepare(struct render_list_entry *entries, int len,
	const struct render_data *data, const struct wlr_output_state *state);
static void rounded_render(struct scene_rounded *rounded, const struct render_data *data);

static struct scene_rounded *rounded_owner(struct wlr_scene_node *node) {
	for (; node; node = node->parent ? &node->parent->node : NULL) {
		if (node->rounded_owner) {
			return node->rounded_owner;
		}
	}
	return NULL;
}

static bool rounded_content(struct scene_rounded *rounded, struct wlr_scene_node *node) {
	for (; node; node = node->parent ? &node->parent->node : NULL) {
		if (node == rounded->node || node == rounded->extra) {
			return true;
		}
	}
	return false;
}
