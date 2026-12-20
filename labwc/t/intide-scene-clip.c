#include <assert.h>
#include <stdio.h>
#include <wlr/types/wlr_scene.h>

int main(void)
{
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene);
	struct wlr_scene_rect *behind = wlr_scene_rect_create(&scene->tree,
		20, 20, (float[4]){0, 0, 1, 1});
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&scene->tree);
	struct wlr_scene_rect *front = wlr_scene_rect_create(tree,
		20, 20, (float[4]){1, 0, 0, 1});
	struct wlr_scene_buffer *client = wlr_scene_buffer_create(tree, NULL);
	wlr_scene_buffer_set_dest_size(client, 20, 20);
	pixman_region32_t clip, corners;
	pixman_region32_init_rect(&clip, 0, 0, 20, 20);
	pixman_region32_init(&corners);
	for (int y = 0; y <= 17; y += 17) {
		for (int x = 0; x <= 17; x += 17) {
			pixman_region32_union_rect(&corners, &corners, x, y, 3, 3);
		}
	}
	pixman_region32_subtract(&clip, &clip, &corners);
	wlr_scene_tree_set_clip_region(tree, &clip);
	for (int y = 0; y <= 19; y += 19) {
		for (int x = 0; x <= 19; x += 19) {
			assert(!pixman_region32_contains_point(&client->node.visible, x, y, NULL));
			assert(!pixman_region32_contains_point(&front->node.visible, x, y, NULL));
			assert(pixman_region32_contains_point(&behind->node.visible, x, y, NULL));
			assert(wlr_scene_node_at(&scene->tree.node, x, y, NULL, NULL) == &behind->node);
		}
	}
	assert(wlr_scene_node_at(&scene->tree.node, 10, 10, NULL, NULL) == &client->node);
	assert(!pixman_region32_contains_point(&behind->node.visible, 10, 10, NULL));
	/* Moving and nesting masks use tree-local coordinates. */
	wlr_scene_node_set_position(&tree->node, 5, 5);
	assert(wlr_scene_node_at(&scene->tree.node, 5, 5, NULL, NULL) == &behind->node);
	assert(wlr_scene_node_at(&scene->tree.node, 15, 15, NULL, NULL) == &client->node);
	pixman_region32_clear(&clip);
	wlr_scene_tree_set_clip_region(tree, &clip);
	assert(!pixman_region32_not_empty(&client->node.visible));
	assert(!pixman_region32_not_empty(&front->node.visible));
	wlr_scene_tree_set_clip_region(tree, NULL);
	assert(wlr_scene_node_at(&scene->tree.node, 5, 5, NULL, NULL) == &client->node);
	assert(pixman_region32_contains_point(&front->node.visible, 5, 5, NULL));
	pixman_region32_fini(&clip);
	pixman_region32_fini(&corners);
	wlr_scene_node_destroy(&scene->tree.node);
	puts("PASS: all-four scene masks, client hit testing, occlusion, movement and reset");
	return 0;
}
