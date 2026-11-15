/* Included by production-linked animation fixture: per-layer exit bands only. */
static void exit_band_checks(struct output *output) {
	const enum view_layer layers[] = {VIEW_LAYER_ALWAYS_ON_BOTTOM, VIEW_LAYER_NORMAL, VIEW_LAYER_ALWAYS_ON_TOP};
	for (int test = 0; test < 3; test++) {
		struct workspace workspace = {.tree = wlr_scene_tree_create(&server.scene->tree)};
		wlr_scene_node_set_position(&workspace.tree->node, 5, 7);
		for (int i = 0; i < 3; i++) {
			workspace.view_trees[layers[i]] = wlr_scene_tree_create(workspace.tree);
			workspace.exit_trees[layers[i]] = wlr_scene_tree_create(workspace.tree);
		}
		struct wlr_scene_tree *parent = workspace.view_trees[layers[test]];
		struct wlr_scene_tree *behind = wlr_scene_tree_create(parent);
		wlr_scene_node_set_position(&behind->node, 20, 20);
		struct wlr_scene_rect *blue = wlr_scene_rect_create(behind, 100, 80, (float[4]){0, 0, 1, 1});
		struct view view = {.mapped = true, .workspace = &workspace, .layer = layers[test], .output = output,
			.current = {25, 27, 100, 80}, .pending = {25, 27, 100, 80}, .scene_tree = wlr_scene_tree_create(parent)};
		wlr_scene_node_set_position(&view.scene_tree->node, 20, 20);
		wlr_scene_rect_create(view.scene_tree, 100, 80, (float[4]){1, 0, 0, 1});
		window_animation_close(&view, false);
		assert(!wl_list_empty(&workspace.exit_trees[layers[test]]->children));
		struct wlr_scene_node *ghost = wl_container_of(workspace.exit_trees[layers[test]]->children.next, ghost, link);
		int x, y; wlr_scene_node_coords(ghost, &x, &y); assert(x == 25 && y == 27);
		assert(ghost->animation_snapshot && !ghost->data);
		wlr_scene_node_set_enabled(&view.scene_tree->node, false);
		wlr_scene_node_raise_to_top(&behind->node); // exact scene operation used by focus/raise
		uint32_t *pixels = capture(output->scene_output); near(pixels[60*WIDTH+60], 0xffff0000); free(pixels);
		double nx, ny;
		assert(wlr_scene_node_at(&server.scene->tree.node, 60, 60, &nx, &ny) == &blue->node);
		/* Next window layer, or a root popup/panel/lock boundary for top layer. */
		struct wlr_scene_tree *higher = wlr_scene_tree_create(test < 2 ? workspace.view_trees[layers[test+1]] : &server.scene->tree);
		wlr_scene_node_set_position(&higher->node, test < 2 ? 20 : 25, test < 2 ? 20 : 27);
		wlr_scene_rect_create(higher, 100, 80, (float[4]){0, 1, 0, 1});
		pixels = capture(output->scene_output); near(pixels[60*WIDTH+60], 0xff00ff00); free(pixels);
		wlr_scene_node_destroy(&higher->node);
		wlr_scene_node_set_enabled(&workspace.tree->node, false);
		pixels = capture(output->scene_output); near(pixels[60*WIDTH+60], 0xff1a334d); free(pixels);
		wlr_scene_node_destroy(&workspace.tree->node); // active tail's parent/workspace disappears
		window_animation_finish(&view);
	}
	puts("exit bands: all3 window layers, focus raise, world coordinates, input pass-through, higher security boundary, workspace hide/destroy passed");
}
