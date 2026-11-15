/* Production SSD/state regression: same geometry, notifyTiled disabled. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend/headless.h>
#include <wlr/render/pixman.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "regions.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"

static unsigned notifications;
static struct wlr_box configured;
static void configure(struct view *view, struct wlr_box geometry) {
	configured = geometry;
	view->pending = geometry;
}
static void notify_tiled(struct view *view) {
	(void)view;
	notifications++;
}
static void check(struct view *view, bool tiled) {
	struct ssd *ssd = view->ssd;
	struct border b = ssd_thickness(view), m = ssd_get_margin(ssd);
	assert(b.top == ssd_titlebar_height(view) + (tiled ? 0 : rc.theme->border_width));
	assert(b.left == (tiled ? 0 : rc.theme->border_width));
	assert(b.right == b.left && b.bottom == b.left);
	assert(m.top == b.top && m.left == b.left && m.right == b.right && m.bottom == b.bottom);
	assert(ssd->border.tree->node.enabled == !tiled);
	assert(ssd->extents.tree->node.enabled == !tiled);
	assert(ssd->titlebar.tree->node.enabled);
	assert(ssd_should_be_squared(ssd) == tiled);
	assert((view->content_tree->node.clip_region == NULL) == tiled);
	assert((view->content_tree->node.rounded_owner == NULL) == tiled);
	double nx, ny;
	struct wlr_scene_node *hit = wlr_scene_node_at(&view->scene_tree->node,
		-1, view->current.height / 2, &nx, &ny);
	assert((hit == NULL) == tiled);
}
int __wrap_main(void);
int __wrap_main(void) {
	server.wl_display = wl_display_create();
	server.wl_event_loop = wl_display_get_event_loop(server.wl_display);
	server.renderer = wlr_pixman_renderer_create();
	assert(server.renderer);
	server.scene = wlr_scene_create();
	server.output_layout = wlr_output_layout_create(server.wl_display);
	wl_list_init(&server.outputs);
	wl_list_init(&server.views);
	rcxml_read("/dev/null");
	rc.corner_radius = 12;
	rc.resize_minimum_area = 8;
	rc.snap_tiling_events_mode = LAB_TILING_EVENTS_NEVER;
	struct theme theme = {0};
	theme_init(&theme, "__wfde_fixture_defaults__");
	rc.theme = &theme;
	theme.border_width = 2;
	struct wlr_backend *backend = wlr_headless_backend_create(server.wl_event_loop);
	struct wlr_output *wo = wlr_headless_add_output(backend, 1280, 720);
	assert(wo);
	wo->enabled = true;
	wlr_output_layout_add(server.output_layout, wo, 0, 0);
	struct output output = {.wlr_output = wo, .usable_area = {0, 0, 1280, 720}};
	output.scene_output = wlr_scene_output_create(server.scene, wo);
	wl_list_insert(&server.outputs, &output.link);
	struct view_impl impl = {.notify_tiled = notify_tiled, .configure = configure};
	struct view view = {.impl = &impl, .ssd_mode = LAB_SSD_MODE_FULL,
		.current = {100, 100, 400, 240}, .output = &output, .title = "Fixture"};
	wl_signal_init(&view.events.new_title);
	wl_signal_init(&view.events.new_app_id);
	wl_signal_init(&view.events.set_icon);
	wl_signal_init(&view.events.destroy);
	view.scene_tree = wlr_scene_tree_create(&server.scene->tree);
	view.content_tree = wlr_scene_tree_create(view.scene_tree);
	view.ssd = ssd_create(&view, true);
	struct wlr_box geometry = view.current;
	check(&view, false);
	for (int region = 0; region < 2; region++) {
		if (region) {
			/* Evacuated regions are actual tiling state too. */
			view.tiled_region_evacuate = strdup("fixture");
		} else {
			view.tiled = LAB_EDGE_LEFT;
		}
		/* Same refresh path used by view_notify_tiled, no geometry change. */
		ssd_update_margin(view.ssd);
		ssd_update_geometry(view.ssd);
		assert(!view_is_tiled_and_notify_tiled(&view));
		check(&view, true);
		ssd_destroy(view.ssd);
		view.ssd = ssd_create(&view, true);
		check(&view, true);
		view_set_untiled(&view);
		check(&view, false);
		assert(wlr_box_equal(&geometry, &view.current));
	}
	assert(notifications == 2);
	/* Exercise production assignment + margin refresh BEFORE region geometry. */
	rc.gap = 0;
	struct region region = {.output = &output, .name = "fixture",
		.geo = {200, 50, 600, 400}};
	view_snap_to_region(&view, &region);
	assert(view.tiled_region == &region);
	assert(!view_is_tiled_and_notify_tiled(&view));
	struct wlr_box expected = {200, 50 + ssd_titlebar_height(&view),
		600, 400 - ssd_titlebar_height(&view)};
	assert(wlr_box_equal(&expected, &configured));
	check(&view, true);
	view_set_untiled(&view);
	check(&view, false);
	/* Already-square narrow windows must still refresh invisible extents. */
	view.current.width = 8;
	ssd_update_geometry(view.ssd);
	view.tiled = LAB_EDGE_RIGHT;
	ssd_update_margin(view.ssd);
	ssd_update_geometry(view.ssd);
	assert(!view.ssd->extents.tree->node.enabled);
	view_set_untiled(&view);
	assert(view.ssd->extents.tree->node.enabled);
	ssd_destroy(view.ssd);
	wlr_scene_node_destroy(&view.scene_tree->node);
	wl_list_remove(&output.link);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_backend_destroy(backend);
	wlr_output_layout_destroy(server.output_layout);
	theme_finish(&theme);
	rcxml_finish();
	wlr_renderer_destroy(server.renderer);
	wl_display_destroy(server.wl_display);
	puts("snapped SSD: edge/region, notification=false, state-only, recreation, hit-test and restore passed");
	return 0;
}
