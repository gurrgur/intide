/* SPDX-License-Identifier: MIT
 * Private scene geometry. Integer regions are coverage, never layout storage. */
static struct wlr_fbox scene_node_box(struct wlr_scene_node *node, double x, double y) {
	struct wlr_fbox box = {.x = x, .y = y};
	if (node->type == WLR_SCENE_NODE_RECT) {
		struct wlr_scene_rect *rect = wlr_scene_rect_from_node(node);
		box.width = rect->width;
		box.height = rect->height;
	} else if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);
		box.width = buffer->dst_width;
		box.height = buffer->dst_height;
		if (!box.width || !box.height) {
			box.width = buffer->buffer_width;
			box.height = buffer->buffer_height;
			if (buffer->transform & WL_OUTPUT_TRANSFORM_90) {
				box.width = buffer->buffer_height;
				box.height = buffer->buffer_width;
			}
		}
	}
	return box;
}

static int geometry_margin(struct wlr_scene_node *node) {
	double margin = 2;
	struct wlr_scene *scene = scene_node_get_root(node);
	struct wlr_scene_output *output;
	wl_list_for_each(output, &scene->outputs, link) {
		if (output->output->scale > 0) margin = fmax(margin, ceil(2.0 / output->output->scale));
	}
	return margin;
}

static struct wlr_fbox scene_node_cover(struct wlr_scene_node *node, double x, double y) {
	struct wlr_fbox box = scene_node_box(node, x, y);
	if ((node->type == WLR_SCENE_NODE_BUFFER && wlr_scene_buffer_from_node(node)->native_size) ||
			node->frame_reference) {
		int margin = geometry_margin(node);
		box.x -= margin; box.y -= margin; box.width += 2 * margin; box.height += 2 * margin;
	}
	return box;
}

static struct wlr_box geometry_bounds(struct wlr_fbox box, bool inward) {
	double x = inward ? ceil(box.x) : floor(box.x);
	double y = inward ? ceil(box.y) : floor(box.y);
	double right = inward ? floor(box.x + box.width) : ceil(box.x + box.width);
	double bottom = inward ? floor(box.y + box.height) : ceil(box.y + box.height);
	return (struct wlr_box){x, y, fmax(0, right - x), fmax(0, bottom - y)};
}

static void geometry_region_translate(pixman_region32_t *region,
		double x, double y, bool inward) {
	pixman_region32_t result;
	pixman_region32_init(&result);
	int count;
	pixman_box32_t *rects = pixman_region32_rectangles(region, &count);
	for (int i = 0; i < count; i++) {
		struct wlr_box box = geometry_bounds((struct wlr_fbox){
			rects[i].x1 + x, rects[i].y1 + y,
			rects[i].x2 - rects[i].x1, rects[i].y2 - rects[i].y1}, inward);
		pixman_region32_union_rect(&result, &result, box.x, box.y, box.width, box.height);
	}
	pixman_region32_copy(region, &result);
	pixman_region32_fini(&result);
}

static bool scene_native_size(struct wlr_scene_buffer *buffer, double scale,
		double *width, double *height) {
	if (!buffer->native_size || buffer->is_single_pixel_buffer) return false;
	struct wlr_fbox logical = scene_node_box(&buffer->node, 0, 0);
	struct wlr_fbox source = buffer->src_box;
	if (wlr_fbox_empty(&source)) source = (struct wlr_fbox){0, 0, buffer->buffer_width, buffer->buffer_height};
	wlr_fbox_transform(&source, &source, buffer->transform, buffer->buffer_width, buffer->buffer_height);
	if (logical.width <= 0 || logical.height <= 0 ||
			fabs(source.width - logical.width * scale) > 1.0 + 1e-6 ||
			fabs(source.height - logical.height * scale) > 1.0 + 1e-6 ||
			fabs(source.width - round(source.width)) > 1e-6 ||
			fabs(source.height - round(source.height)) > 1e-6) return false;
	*width = source.width; *height = source.height;
	return true;
}

static bool scene_project_reference(struct wlr_scene_node *root, struct wlr_fbox client,
	double output_x, double output_y, double scale, struct wlr_box *result);

/* Decoration thickness: whole device pixels, rounded down (1px at 1.0 and 1.75,
 * 2px at 2.0), but never erased while the logical thickness is nonzero. */
static int decoration_pixels(double logical, double scale) {
	if (logical <= 1e-9) return 0;
	int pixels = floor(logical * scale + 1e-6);
	return pixels > 0 ? pixels : 1;
}

/* Map one logical coordinate onto the projected client edges. Inside the client
 * it follows the client's projection; outside, distances to the nearest client
 * edge are decoration thickness. Above the client the caption band (@caption,
 * logical) and the band beyond it are measured separately, so a top border
 * above a titlebar gets the same thickness as the side borders. */
static int edge_project(double u, double start, double length, int pstart, int plength,
		double scale, double caption) {
	if (u <= start + 1e-9) {
		double d = start - u;
		return pstart - decoration_pixels(fmin(d, caption), scale)
			- decoration_pixels(fmax(d - caption, 0), scale);
	}
	if (u >= start + length - 1e-9) {
		return pstart + plength + decoration_pixels(u - start - length, scale);
	}
	return pstart + round((u - start) * scale);
}

/* A decoration node's client edges, projected onto one output. */
struct frame_projection {
	struct wlr_box projected; // client edges, output pixels
	struct wlr_fbox client; // client bounds, output-local logical
	double caption, scale;
};

/* @node (at output-local logical @x/@y) follows client @client (relative
 * to @node, with @caption above it) of @reference here. */
static bool frame_projection_for(struct wlr_scene_tree *reference, struct wlr_fbox client,
		double caption, struct wlr_scene_node *node, double x, double y,
		double scale, struct frame_projection *frame) {
	double nx, ny;
	wlr_scene_node_coords_f(node, &nx, &ny);
	client.x += nx; client.y += ny;
	if (!scene_project_reference(&reference->node, client, nx - x, ny - y,
			scale, &frame->projected)) return false;
	client.x -= nx - x; client.y -= ny - y;
	frame->client = client;
	frame->caption = caption;
	frame->scale = scale;
	return true;
}

/* @node (at output-local logical @x/@y) follows its frame reference here. */
static bool scene_frame_projection(struct wlr_scene_node *node, double x, double y,
		double scale, struct frame_projection *frame) {
	if (!node->frame_reference || node->type == WLR_SCENE_NODE_TREE) return false;
	return frame_projection_for(node->frame_reference, node->frame_client,
		node->frame_caption, node, x, y, scale, frame);
}

/* Any output-local logical box of a decoration, projected like its edges:
 * shapes drawn inside a decoration node line up with its floored edges. */
static struct wlr_box frame_project_box(const struct frame_projection *frame, struct wlr_fbox box) {
	const struct wlr_fbox *c = &frame->client;
	const struct wlr_box *p = &frame->projected;
	int left = edge_project(box.x, c->x, c->width, p->x, p->width, frame->scale, 0);
	int right = edge_project(box.x + box.width, c->x, c->width, p->x, p->width, frame->scale, 0);
	int top = edge_project(box.y, c->y, c->height, p->y, p->height, frame->scale, frame->caption);
	int bottom = edge_project(box.y + box.height, c->y, c->height, p->y, p->height, frame->scale,
		frame->caption);
	return (struct wlr_box){left, top, right - left, bottom - top};
}

/* Output-local projection is the sole logical -> framebuffer rounding point.
 * Native source extents are accepted only within one physical pixel on BOTH
 * axes; mixed-scale outputs independently fall back to ordinary scaling. */
static struct wlr_box scene_project_box(struct wlr_scene_node *node,
		double x, double y, double scale) {
	struct wlr_fbox logical = scene_node_box(node, x, y);
	struct wlr_box box = {
		.x = round(x * scale), .y = round(y * scale),
		.width = round((x + logical.width) * scale) - round(x * scale),
		.height = round((y + logical.height) * scale) - round(y * scale),
	};
	for (struct wlr_scene_node *ancestor = node; ancestor;
			ancestor = ancestor->parent ? &ancestor->parent->node : NULL) {
		if (!ancestor->projection_anchor) continue;
		double nx, ny, ax, ay;
		wlr_scene_node_coords_f(node, &nx, &ny);
		wlr_scene_node_coords_f(ancestor, &ax, &ay);
		double dx = nx - ax, dy = ny - ay;
		box.x = round((x - dx) * scale) + round(dx * scale);
		box.y = round((y - dy) * scale) + round(dy * scale);
		box.width = round((dx + logical.width) * scale) - round(dx * scale);
		box.height = round((dy + logical.height) * scale) - round(dy * scale);
		break;
	}
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		double width, height;
		if (scene_native_size(wlr_scene_buffer_from_node(node), scale, &width, &height)) {
			/* Effective logical extent is output-specific, never stored on a view. */
			logical.width = width / scale; logical.height = height / scale;
			box.width = round(logical.width * scale); box.height = round(logical.height * scale);
		}
	}
	struct frame_projection frame;
	if (scene_frame_projection(node, x, y, scale, &frame)) {
		/* Decoration edges follow the client's native projection exactly:
		 * no gap or overlap where a native-size buffer rounds differently. */
		box = frame_project_box(&frame, (struct wlr_fbox){x, y, logical.width, logical.height});
	}
	return box;
}


/* @client's edges as drawn by one buffer with the logical box @logical (layout
 * coordinates). An edge outside the buffer has no meaningful result. */
static struct wlr_box buffer_project_client(struct wlr_scene_buffer *buffer,
		struct wlr_fbox logical, struct wlr_fbox client,
		double output_x, double output_y, double scale, bool native) {
	double x = logical.x, y = logical.y;
	struct wlr_box projected = scene_project_box(&buffer->node, x - output_x, y - output_y, scale);
	/*
	 * A native-size buffer was drawn at the output scale, so the client
	 * placed its geometry inset at inset * scale: 10 at 1.25 is 12.5,
	 * drawn from pixel 13. The buffer's own ratio (1251 / 1001 px) is a
	 * hair below the scale and rounded that to 12, leaving a one-pixel
	 * gap between the outline and the left and top window edges.
	 */
	double sx = native ? scale : projected.width / logical.width;
	double sy = native ? scale : projected.height / logical.height;
	int left = round((client.x - x) * sx), top = round((client.y - y) * sy);
	/*
	 * Its right and bottom edges are rounded on their own, like the
	 * left and top (Chromium's ScaleToRoundedRect): 19 + 563 at 1.5
	 * ends at 873, where 29 + round(563 * 1.5) gave 874 and left a
	 * one-pixel gap beside the toolbar of every odd-sized window.
	 * Its page layer paints a pixel past that edge at some sizes;
	 * the content clip cuts it at the outline. A scaled buffer maps
	 * linearly; geometry reaching the buffer's edge ends where its
	 * pixels end.
	 */
	int right = client.x + client.width >= x + logical.width - 1e-6 ? projected.width :
		(int)fmin(round((client.x + client.width - x) * sx), projected.width);
	int bottom = client.y + client.height >= y + logical.height - 1e-6 ? projected.height :
		(int)fmin(round((client.y + client.height - y) * sy), projected.height);
	return (struct wlr_box){projected.x + left, projected.y + top, right - left, bottom - top};
}

/* Project a client boundary through the same native viewport as its pixels,
 * including XDG geometry insets and fractional-content subsurfaces. */
static bool scene_project_reference_mode(struct wlr_scene_node *root, struct wlr_fbox client,
		double output_x, double output_y, double scale, struct wlr_box *result, bool native_only) {
	if (!root->enabled) return false;
	if (root->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(root);
		struct wlr_scene_node *child;
		wl_list_for_each_reverse(child, &tree->children, link) {
			if (scene_project_reference_mode(child, client, output_x, output_y, scale, result, native_only)) return true;
		}
	} else if (root->type == WLR_SCENE_NODE_BUFFER && !root->animation_snapshot
			&& !root->frame_reference) {
		/* Decoration buffers project against the client, never themselves. */
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(root);
		double width, height, x, y;
		if (native_only && !scene_native_size(buffer, scale, &width, &height)) return false;
		wlr_scene_node_coords_f(root, &x, &y);
		struct wlr_fbox logical = scene_node_box(root, x, y);
		/* No pixels yet (a view maximized before its first buffer) */
		if (logical.width <= 0 || logical.height <= 0) return false;
		if (client.x < x - 1e-6 || client.y < y - 1e-6 ||
				client.x + client.width > x + logical.width + 1e-6 ||
				client.y + client.height > y + logical.height + 1e-6) return false;
		*result = buffer_project_client(buffer, logical, client,
			output_x, output_y, scale, native_only);
		return true;
	}
	return false;
}

/* Client edges found so far, each from the buffer covering most of the client. */
struct split_client {
	double left_area, top_area, right_area, bottom_area;
	int left, top, right, bottom;
};

static void split_client_visit(struct wlr_scene_node *root, struct wlr_fbox client,
		double output_x, double output_y, double scale, struct split_client *split) {
	if (!root->enabled) return;
	if (root->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(root);
		struct wlr_scene_node *child;
		wl_list_for_each_reverse(child, &tree->children, link) {
			split_client_visit(child, client, output_x, output_y, scale, split);
		}
		return;
	}
	if (root->type != WLR_SCENE_NODE_BUFFER || root->animation_snapshot
			|| root->frame_reference) return;
	struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(root);
	double x, y, width, height;
	wlr_scene_node_coords_f(root, &x, &y);
	struct wlr_fbox logical = scene_node_box(root, x, y);
	double client_right = client.x + client.width, client_bottom = client.y + client.height;
	double right = x + logical.width, bottom = y + logical.height;
	double overlap_x = fmin(right, client_right) - fmax(x, client.x);
	double overlap_y = fmin(bottom, client_bottom) - fmax(y, client.y);
	/* Resize handles and shadows only touch the client from outside. */
	if (overlap_x <= 1e-6 || overlap_y <= 1e-6) return;
	double area = overlap_x * overlap_y;
	struct wlr_box box = buffer_project_client(buffer, logical, client, output_x, output_y,
		scale, scene_native_size(buffer, scale, &width, &height));
	if (x <= client.x + 1e-6 && area > split->left_area) {
		split->left_area = area;
		split->left = box.x;
	}
	if (y <= client.y + 1e-6 && area > split->top_area) {
		split->top_area = area;
		split->top = box.y;
	}
	if (right >= client_right - 1e-6 && area > split->right_area) {
		split->right_area = area;
		split->right = box.x + box.width;
	}
	if (bottom >= client_bottom - 1e-6 && area > split->bottom_area) {
		split->bottom_area = area;
		split->bottom = box.y + box.height;
	}
}

/*
 * No buffer holds the whole client when it draws its titlebar in a subsurface
 * next to the content (Intty, libdecor). Take each edge from the largest
 * buffer that reaches it. Rounding the logical edges instead moves the outline
 * against the native-size buffers, and changes its thickness, with position.
 */
static bool scene_project_split_client(struct wlr_scene_node *root, struct wlr_fbox client,
		double output_x, double output_y, double scale, struct wlr_box *result) {
	struct split_client split = {0};
	split_client_visit(root, client, output_x, output_y, scale, &split);
	if (split.left_area <= 0 || split.top_area <= 0 ||
			split.right_area <= 0 || split.bottom_area <= 0) return false;
	*result = (struct wlr_box){split.left, split.top,
		split.right - split.left, split.bottom - split.top};
	return true;
}

static bool scene_project_reference(struct wlr_scene_node *root, struct wlr_fbox client,
		double output_x, double output_y, double scale, struct wlr_box *result) {
	if (client.width <= 0 || client.height <= 0) {
		return false;
	}
	return scene_project_reference_mode(root, client, output_x, output_y, scale, result, true) ||
		scene_project_reference_mode(root, client, output_x, output_y, scale, result, false) ||
		scene_project_split_client(root, client, output_x, output_y, scale, result);
}
