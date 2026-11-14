/* Included by production-linked window-animation fixture. Deterministic pair pixels. */
struct pair_samples { struct wl_listener listener; unsigned count; };
static void pair_sample_event(struct wl_listener *listener, void *data) {
	(void)data;
	struct pair_samples *samples = wl_container_of(listener, samples, listener);
	samples->count++;
}
static uint32_t *pair_read_texture(struct wlr_texture *texture) {
	uint32_t *pixels = calloc((size_t)texture->width * texture->height, 4);
	assert(pixels && wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
		.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = texture->width * 4}));
	return pixels;
}
static uint32_t *pair_capture(struct wlr_scene_output *output) {
	struct wlr_output_state state; wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(output, &state, NULL));
	struct wlr_texture *texture = wlr_texture_from_buffer(output->output->renderer, state.buffer);
	assert(texture); uint32_t *pixels = pair_read_texture(texture);
	wlr_texture_destroy(texture);
	assert(wlr_output_commit_state(output->output, &state));
	wlr_output_state_finish(&state); return pixels;
}
static struct wlr_scene_buffer *pair_source(struct wlr_scene *scene, struct wlr_output *output,
		float scale, int width, int height, bool blue, int x, int y) {
	struct wlr_scene_tree *group = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_set_position(&group->node, x, y);
	struct wlr_scene_rect *shadow = wlr_scene_rect_create(group, width+8, height+8, (float[4]){0, 0, 0, .25});
	wlr_scene_node_set_position(&shadow->node, -4, -4);
	struct wlr_scene_tree *frame = wlr_scene_tree_create(group);
	float border[4] = {.1, .25, .05, .5};
	struct wlr_scene_rect *edge = wlr_scene_rect_create(frame, width+4, height+4, border);
	wlr_scene_node_set_position(&edge->node, -2, -2);
	struct wlr_scene_tree *content = wlr_scene_tree_create(group);
	wlr_scene_rect_create(content, width, height, blue ? (float[4]){0, .1, .4, .5} : (float[4]){.4, .1, 0, .5});
	struct wlr_scene_rect *opaque = wlr_scene_rect_create(content, 40, 40,
		blue ? (float[4]){0, 0, 1, 1} : (float[4]){1, 0, 0, 1});
	wlr_scene_node_set_position(&opaque->node, 10, 10);
	struct wlr_scene_rect *stripe = wlr_scene_rect_create(content, width, 4, (float[4]){.1, .1, .1, .2});
	wlr_scene_node_set_position(&stripe->node, 0, height-8);
	pixman_region32_t inner, ring; pixman_region32_init(&inner); pixman_region32_init(&ring);
	rounded_frame_region(&inner, 0, 0, width, height, 6);
	wlr_scene_tree_set_clip_region(content, &inner);
	rounded_frame_region(&ring, -2, -2, width+4, height+4, 8);
	pixman_region32_subtract(&ring, &ring, &inner);
	wlr_scene_tree_set_clip_region(frame, &ring);
	wlr_scene_tree_set_rounded(content, frame, width, height, 8, 2, true, border);
	struct wlr_scene_buffer *source = wlr_scene_tree_snapshot(group, &scene->tree, output, scale);
	assert(source); wlr_scene_node_destroy(&group->node);
	pixman_region32_fini(&inner); pixman_region32_fini(&ring);
	return source;
}
static void pair_near(uint32_t pixel, uint32_t a, uint32_t b, float t, bool alpha) {
	for (int k = 0; k < (alpha ? 4 : 3); k++) {
		int expected = lround(((a >> (8*k)) & 255) * (1-t) + ((b >> (8*k)) & 255) * t);
		assert(abs((int)((pixel >> (8*k)) & 255) - expected) <= 4);
	}
}
static void pair_resource_cap(struct wlr_output *output) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(wlr_scene_output_create(scene, output));
	struct wlr_scene_buffer *old = pair_source(scene, output, 1, 76, 60, false, 0, 0);
	struct wlr_scene_buffer *new = pair_source(scene, output, 1, 76, 60, true, 0, 0);
	wlr_scene_node_set_position(&old->node, 0, 0);
	wlr_scene_node_set_position(&new->node, 1964, 1980);
	wlr_scene_node_set_enabled(&old->node, false); wlr_scene_node_set_enabled(&new->node, false);
	struct wlr_scene_buffer *current = wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, 1, .5);
	assert(current && current->texture->width == 2048 && current->texture->height == 2048);
	wlr_scene_node_set_enabled(&current->node, false);
	struct wlr_scene_tree *big = wlr_scene_tree_create(&scene->tree);
	wlr_scene_rect_create(big, 2048, 2048, (float[4]){1, 0, 0, 1});
	wlr_scene_node_set_enabled(&big->node, false);
	struct wlr_scene_buffer *held[8] = {0}; int count = 0;
	while (count < 8 && (held[count] = wlr_scene_tree_snapshot(big, &scene->tree, output, 1))) {
		wlr_scene_node_set_enabled(&held[count]->node, false); count++;
	}
	assert(count == 6); //16MiB current +96MiB held +sources leave less than16MiB
	assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, 1, .75));
	assert(current->texture && current->opacity == 1); // failed replacement never destroyed current
	for (int i = 0; i < count; i++) wlr_scene_node_destroy(&held[i]->node);
	struct wlr_scene_buffer *replacement = wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, 1, .75);
	assert(replacement); wlr_scene_node_destroy(&replacement->node);
	wlr_scene_node_destroy(&scene->tree.node);
	puts("pair nominal128MiB cap: OLD/NEW/current/replacement accounting and failed replacement retention passed");
}
static void pair_reference_matrix(struct wlr_backend *backend, struct wlr_renderer *renderer,
		struct wlr_allocator *allocator) {
	const float scales[] = {1, 2, 1.25, 1.5};
	unsigned checked = 0, old_only_cases = 0, new_only_cases = 0;
	for (size_t s = 0; s < sizeof(scales)/sizeof(scales[0]); s++) {
		float scale = scales[s];
		for (int transform = 0; transform < 8; transform++) {
			int width = lround(240*scale), height = lround(180*scale);
			if (transform & WL_OUTPUT_TRANSFORM_90) { int temp = width; width = height; height = temp; }
			struct wlr_output *output = wlr_headless_add_output(backend, width, height);
			assert(output && wlr_output_init_render(output, allocator, renderer));
			struct wlr_output_state state; wlr_output_state_init(&state);
			wlr_output_state_set_enabled(&state, true);
			wlr_output_state_set_custom_mode(&state, width, height, 60000);
			wlr_output_state_set_scale(&state, scale);
			wlr_output_state_set_transform(&state, transform);
			assert(wlr_output_commit_state(output, &state)); wlr_output_state_finish(&state);
			struct wlr_scene *scene = wlr_scene_create();
			struct wlr_scene_output *so = wlr_scene_output_create(scene, output); assert(so);
			for (int y = 0; y < 18; y++) for (int x = 0; x < 24; x++) {
				float c = (x+y)%2 ? .2 : .8;
				struct wlr_scene_rect *tile = wlr_scene_rect_create(&scene->tree, 10, 10, (float[4]){c, .3, 1-c, 1});
				wlr_scene_node_set_position(&tile->node, x*10, y*10);
			}
			for (int unmaximize = 0; unmaximize < 2; unmaximize++) {
				struct wlr_scene_buffer *old = pair_source(scene, output, scale,
					unmaximize ? 116 : 76, unmaximize ? 92 : 60, false, 24, 24);
				struct wlr_scene_buffer *new = pair_source(scene, output, scale,
					unmaximize ? 76 : 116, unmaximize ? 60 : 92, true, 36, 32);
				wlr_scene_node_set_enabled(&old->node, false); wlr_scene_node_set_enabled(&new->node, false);
				struct pair_samples old_samples = {.listener = {.notify = pair_sample_event}};
				struct pair_samples new_samples = {.listener = {.notify = pair_sample_event}};
				wl_signal_add(&old->events.output_sample, &old_samples.listener);
				wl_signal_add(&new->events.output_sample, &new_samples.listener);
				for (int step = 0; step <= 4; step++) {
					float t = step/4.0f, ignored; int old_y, new_y;
					double elapsed = 250*(1-sqrt(1-t*t));
					motion_sample(elapsed, false, true, &ignored, &old_y);
					motion_sample(elapsed, true, unmaximize, &ignored, &new_y);
					wlr_scene_node_set_position(&old->node, 20, 20+old_y);
					wlr_scene_node_set_position(&new->node, 32, 28+new_y);
					wlr_scene_node_set_enabled(&old->node, true);
					uint32_t *a = pair_capture(so); wlr_scene_node_set_enabled(&old->node, false);
					wlr_scene_node_set_enabled(&new->node, true);
					uint32_t *b = pair_capture(so); wlr_scene_node_set_enabled(&new->node, false);
					old_samples.count = new_samples.count = 0;
					struct wlr_scene_buffer *endpoints[2]; uint32_t *rgba[2];
					for (int i = 0; i < 2; i++) {
						endpoints[i] = wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, i);
						assert(endpoints[i]); rgba[i] = pair_read_texture(endpoints[i]->texture);
						wlr_scene_node_set_enabled(&endpoints[i]->node, false);
					}
					struct wlr_scene_buffer *pair = wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, t);
					assert(pair && pair->opacity == 1 && pair->node.animation_snapshot);
					uint32_t *pixels = pair_capture(so), *raw = pair_read_texture(pair->texture);
					for (int i = 0; i < width*height; i++) pair_near(pixels[i], a[i], b[i], t, false);
					unsigned opaque = 0, transparent = 0, old_only = 0, new_only = 0;
					for (uint32_t i = 0; i < pair->texture->width * pair->texture->height; i++) {
						pair_near(raw[i], rgba[0][i], rgba[1][i], t, true);
						unsigned aa = rgba[0][i] >> 24, ba = rgba[1][i] >> 24;
						if (aa == 255 && ba == 255) { assert((raw[i] >> 24) >= 254); opaque++; }
						transparent += aa > 0 && aa < 255 && ba > 0 && ba < 255;
						old_only += aa > 0 && ba == 0; new_only += ba > 0 && aa == 0;
					}
					assert(old_samples.count == 0 && new_samples.count == 0); // producer is NOT client/output sampling
					assert(opaque && transparent && (old_only || new_only));
					old_only_cases += old_only > 0; new_only_cases += new_only > 0;
					free(a); free(b); free(pixels); free(raw);
					for (int i = 0; i < 2; i++) { free(rgba[i]); wlr_scene_node_destroy(&endpoints[i]->node); }
					wlr_scene_node_destroy(&pair->node); checked++;
				}
				assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, NAN));
				assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale*2, .5));
				wlr_scene_buffer_set_opacity(old, .5);
				assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, .5));
				wlr_scene_buffer_set_opacity(old, 1);
				wlr_scene_buffer_set_primaries(old, WLR_COLOR_NAMED_PRIMARIES_BT2020);
				assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, .5));
				wlr_scene_buffer_set_primaries(old, WLR_COLOR_NAMED_PRIMARIES_SRGB);
				uint32_t saved_format = output->render_format; output->render_format = DRM_FORMAT_XRGB2101010;
				assert(!wlr_scene_buffer_snapshot_pair(old, new, &scene->tree, output, scale, .5));
				output->render_format = saved_format;
				wl_list_remove(&old_samples.listener.link); wl_list_remove(&new_samples.listener.link);
				wlr_scene_node_destroy(&old->node); wlr_scene_node_destroy(&new->node);
			}
			wlr_scene_node_destroy(&scene->tree.node); wlr_output_destroy(output);
		}
	}
	assert(old_only_cases && new_only_cases);
	printf("pair reference: %u max/unmax cases, scales1/2/1.25/1.5, all8transforms, RGBA sum/opaque overlap/fringe/shadow/old-only/new-only passed\n", checked);
}
