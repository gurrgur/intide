// SPDX-License-Identifier: GPL-2.0-only
/*
 * Compositor-side window overview (port of the Wayfire overview plugin).
 *
 * Rendering model
 * ---------------
 * A stage tree is inserted above the workspace/popup/unmanaged trees and
 * below the top layer (panels stay visible above it, input is grabbed).
 * The stage covers the overview output with an opaque base, so live view
 * trees below it are occluded, not hidden: the overview never
 * moves/resizes/configures a view, and closing simply
 * destroys the stage, which restores the exact pre-overview scene.
 *
 * Every shown view is drawn by a private SDR snapshot proxy
 * (wlr_scene_tree_snapshot_image, including SSD and
 * shadows) positioned/scaled with set_position + dest_size. Proxies are
 * re-captured only when the view's scene visual_revision changes or the
 * required resolution changes. Occluded clients still receive frame
 * callbacks (sent explicitly) so the overview stays live.
 *
 * Desktops are global in labwc. One overview session exists at a time and is
 * drawn on one output; desktop switching from the overview switches the
 * global desktop like workspaces_switch_to().
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include "buffer.h"
#include "common/graphic-helpers.h"
#include "common/mem.h"
#include "common/scene-helpers.h"
#include "config/rcxml.h"
#include "input/cursor.h"
#include "labwc.h"
#include "output.h"
#include "overview.h"
#include "scaled-buffer/scaled-buffer.h"
#include "scaled-buffer/scaled-font-buffer.h"
#include "scaled-buffer/scaled-icon-buffer.h"
#include "session-lock.h"
#include "ssd.h"
#include "theme.h"
#include "view.h"
#include "window-animation.h"
#include "workspaces.h"

/* Wayfire overview defaults; visual constants are not user settings. */
#define CARD_SCALE 0.85
#define WORKSPACE_GAP 32.0
#define SPACING 32.0
#define OUTER_MARGIN 48.0
#define MAX_SCALE 1.0
#define HIGHLIGHT_WIDTH 4
/* Close button on the hovered window (GNOME style): circle diameter, its
 * centre's inset from the window corner, glyph size and stroke. */
#define CLOSE_SIZE 28
#define CLOSE_INSET 7.0
#define CLOSE_GLYPH 10.0
#define CLOSE_STROKE 1.5
/* App icon centred on the bottom edge of each window (GNOME style), half of
 * it below; hidden on windows narrower than ICON_MIN_WINDOW. */
#define ICON_SIZE 48
#define ICON_MIN_WINDOW 96.0
#define ICON_LABEL_GAP 4.0
#define MINIMIZED_ALPHA 0.5
#define DURATION_MS 300.0
#define MAX_GESTURE_MS 400.0
#define DND_THRESHOLD 8.0
#define DRAG_MAX_SIZE 256.0
#define DRAG_OPACITY (100.0 / 255.0)
#define DRAG_SCALE_MS 250.0
/* wlroots private snapshot cap (types/scene/snapshot.c) and our margin. */
#define SNAPSHOT_CAP_BYTES (128.0 * 1024 * 1024)
#define SNAPSHOT_MARGIN_BYTES (8.0 * 1024 * 1024)
#define SNAPSHOT_MAX_SIDE 4096.0
#define TICK_IDLE_MS 50
#define LIVE_GRACE_MS 400.0
#define CONTENT_HZ 60.0

struct rect {
	double x, y, width, height;
};

struct anim {
	double from, to, duration;
	struct timespec start;
	bool running;
	bool cubic; /* ease-out-cubic (gesture release), else CSS ease */
	double value;
};

struct item {
	struct wl_list link; /* state.items */
	struct view *view;
	struct item *root; /* NULL for roots, else the root item */
	struct workspace *workspace;
	uint64_t rank; /* stacking: higher is above */
	bool minimized;

	/* Snapshot proxy and the view frame geometry it was captured with */
	struct wlr_scene_snapshot_image image;
	struct wlr_scene_buffer *proxy;
	struct wlr_scene_rect *placeholder; /* only when no pixels exist */
	struct scaled_icon_buffer *icon;    /* roots only, in state.icons_tree */
	struct rect box;   /* captured logical extent, layout coords */
	struct rect frame; /* view frame (incl. SSD) at capture, layout coords */
	uint64_t revision;
	float capture_scale;
	bool captured;
	bool capture_failed_logged;

	/* Layout, workspace-local (= output-local) coordinates */
	struct rect target, prev_target, current;
	bool has_target;
};

struct card {
	struct workspace *workspace;
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *fill;
	struct wlr_scene_buffer *wallpaper[2];
};

static struct {
	bool active;
	bool target_open;
	struct output *output;
	struct wlr_output *wlr_output;
	struct wl_listener output_destroy;
	struct wl_listener renderer_destroy;
	struct wlr_renderer *renderer;
	struct wl_event_source *timer;
	bool tick_armed;
	double tick_due; /* CLOCK_MONOTONIC ms */
	double tick_ms; /* output frame interval */
	double frame_due_ms; /* fractional next-frame phase */
	bool frame_phase_valid;
	double content_interval_ms;
	double last_content_ms;
	bool content_due;
	double live_until_ms;

	struct wlr_box layout_box; /* output in layout coords */
	struct wlr_box usable;     /* output-local usable area */
	float scale;

	struct wlr_scene_tree *stage;
	struct wlr_scene_rect *base;
	struct wlr_scene_tree *cards_tree;
	struct wlr_scene_tree *windows_tree;
	struct wlr_scene_tree *highlight;         /* positioned at the frame origin */
	struct wlr_scene_rect *highlight_edges[4]; /* square accent edges */
	struct wlr_scene_rect *highlight_ring; /* rounded accent ring */
	struct wlr_scene_tree *icons_tree; /* above windows, below top_tree */
	struct wlr_scene_tree *top_tree;
	struct scaled_font_buffer *label;
	/* Close button of the selected window: [0] idle, [1] hovered */
	struct scaled_buffer *close_button[2];
	struct view *close_view;    /* window it closes, NULL: hidden */
	struct rect close_box;      /* output-local hit box */
	bool close_hovered;
	struct view *close_pressed; /* pressed on the button, acts on release */
	char *label_text;
	int label_max_width;

	struct wlr_scene_snapshot_image wallpaper[2]; /* workspace cards */

	struct card *cards;
	int nr_cards;

	struct wl_list items;
	bool dirty;

	struct anim progress; /* 0 closed .. 1 open */
	struct anim pos;      /* centred card index */
	struct anim relayout; /* prev_target -> target */
	struct anim drag_shrink, drag_return;

	struct workspace *workspace_at_open;
	bool focus_at_open; /* a surface had keyboard focus when we opened */
	bool activated; /* selected view already raised/focused */
	struct view *activate; /* pending activation at close */
	struct view *selected;
	struct view *pressed;
	int pressed_card; /* -1: none */
	bool pressed_valid;

	struct {
		struct view *view;
		bool armed, dragging, returning;
		double press_x, press_y; /* output-local */
		double pointer_x, pointer_y;
		double grab_x, grab_y;   /* relative 0..1 */
		struct rect start, from;
		double from_alpha;
	} drag;

	struct {
		bool active, horizontal, created;
		int direction;
		double progress, start_p, start_pos;
	} gesture;

	int touch_id;
	bool touch_down;
	double touch_x, touch_y; /* output-local, last down/motion */
} state = { .touch_id = -1, .pressed_card = -1 };

static void finalize(bool restore_focus);
static void schedule(void);
static bool animating(void);

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ---------------------------------------------------------------------- */

static double
clampd(double v, double lo, double hi)
{
	return fmin(hi, fmax(lo, v));
}

static double
lerp(double a, double b, double t)
{
	return a + (b - a) * t;
}

static struct rect
rect_lerp(struct rect a, struct rect b, double t)
{
	return (struct rect){ lerp(a.x, b.x, t), lerp(a.y, b.y, t),
		lerp(a.width, b.width, t), lerp(a.height, b.height, t) };
}

static bool
rect_contains(struct rect r, double x, double y)
{
	return x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height;
}

static bool
rect_equal(struct rect a, struct rect b)
{
	return fabs(a.x - b.x) < 1e-3 && fabs(a.y - b.y) < 1e-3
		&& fabs(a.width - b.width) < 1e-3 && fabs(a.height - b.height) < 1e-3;
}

/* CSS "ease": cubic-bezier(0.25, 0.1, 0.25, 1), solved for x. */
static double
ease(double progress)
{
	if (progress <= 0) {
		return 0;
	}
	if (progress >= 1) {
		return 1;
	}
	const double x1 = 0.25, y1 = 0.1, x2 = 0.25, y2 = 1.0;
	double low = 0, high = 1, t = progress;
	for (int i = 0; i < 32; i++) {
		t = (low + high) / 2;
		double s = 1 - t;
		double x = 3 * s * s * t * x1 + 3 * s * t * t * x2 + t * t * t;
		if (x < progress) {
			low = t;
		} else {
			high = t;
		}
	}
	double s = 1 - t;
	return 3 * s * s * t * y1 + 3 * s * t * t * y2 + t * t * t;
}

static void
now(struct timespec *ts)
{
	clock_gettime(CLOCK_MONOTONIC, ts);
}

static double
elapsed_ms(const struct timespec *start)
{
	struct timespec t;
	now(&t);
	double ms = ((double)t.tv_sec - (double)start->tv_sec) * 1000.0
		+ ((double)t.tv_nsec - (double)start->tv_nsec) / 1e6;
	return fmax(ms, 0);
}

static double
monotonic_ms(void)
{
	struct timespec t;
	now(&t);
	return (double)t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* Keep the tick at frame rate while content or input is still moving. */
static void
go_live(void)
{
	state.live_until_ms = monotonic_ms() + LIVE_GRACE_MS;
}

static bool
motion_active(void)
{
	return animating() || state.gesture.active || state.drag.dragging;
}

static bool
animations_allowed(void)
{
	return window_animation_enabled();
}

static void
anim_set(struct anim *a, double value)
{
	a->from = a->to = a->value = value;
	a->running = false;
}

static void
anim_start_curve(struct anim *a, double to, double duration_ms, bool cubic)
{
	a->cubic = cubic;
	if (!animations_allowed() || duration_ms <= 0 || fabs(a->value - to) < 1e-6) {
		anim_set(a, to);
		return;
	}
	a->from = a->value;
	a->to = to;
	a->duration = duration_ms;
	now(&a->start);
	a->running = true;
	schedule();
}

static void
anim_start(struct anim *a, double to, double duration_ms)
{
	anim_start_curve(a, to, duration_ms, false);
}

static void
anim_step(struct anim *a)
{
	if (!a->running) {
		return;
	}
	double t = elapsed_ms(&a->start) / a->duration;
	if (t >= 1) {
		a->value = a->to;
		a->running = false;
	} else {
		a->value = lerp(a->from, a->to, a->cubic ? overview_ease_out_cubic(t) : ease(t));
	}
}

static int
workspace_index(struct workspace *workspace)
{
	int i = 0;
	struct workspace *ws;
	wl_list_for_each(ws, &server.workspaces.all, link) {
		if (ws == workspace) {
			return i;
		}
		i++;
	}
	return -1;
}

static struct workspace *
workspace_at(int index)
{
	int i = 0;
	struct workspace *ws;
	wl_list_for_each(ws, &server.workspaces.all, link) {
		if (i++ == index) {
			return ws;
		}
	}
	return NULL;
}

static int
current_index(void)
{
	return workspace_index(server.workspaces.current);
}

/* Layout coordinates of a node, ignoring enabled state (minimized views,
 * hidden desktops). */
static void
node_layout_coords(struct wlr_scene_node *node, double *x, double *y)
{
	wlr_scene_node_coords_f(node, x, y);
}

static struct view *
root_of(struct view *view)
{
	return view->impl->get_root ? view->impl->get_root(view) : view;
}

static struct rect
view_frame(struct view *view)
{
	double x, y;
	node_layout_coords(&view->scene_tree->node, &x, &y);
	struct border margin = ssd_thickness(view);
	return (struct rect){
		x - margin.left, y - margin.top,
		fmax(1, view->current.width + margin.left + margin.right),
		fmax(1, view->current.height + margin.top + margin.bottom),
	};
}

static uint64_t
view_rank(struct view *view)
{
	/* Layer first, then index inside the layer tree (bottom = 0). */
	uint64_t index = 0;
	struct wlr_scene_node *node;
	struct wlr_scene_tree *parent = view->scene_tree->node.parent;
	if (parent) {
		wl_list_for_each(node, &parent->children, link) {
			if (node == &view->scene_tree->node) {
				break;
			}
			index++;
		}
	}
	return ((uint64_t)view->layer << 32) | index;
}

/* ---------------------------------------------------------------------- */
/* Policy                                                                  */
/* ---------------------------------------------------------------------- */

bool
overview_available(void)
{
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (output_is_usable(output)
				&& wlr_scene_output_snapshot_supported(output->wlr_output)) {
			return true;
		}
	}
	return false;
}

bool
overview_input_allowed(void)
{
	if (!rc.overview_enabled) {
		return false;
	}
	if (server.session_lock_manager && server.session_lock_manager->locked) {
		return false;
	}
	if (server.seat.focused_layer) {
		return false;
	}
	if (server.active_view && server.active_view->inhibits_keybinds) {
		return false;
	}
	return server.input_mode == LAB_INPUT_STATE_PASSTHROUGH
		|| server.input_mode == LAB_INPUT_STATE_OVERVIEW;
}

bool
overview_active(void)
{
	return state.active;
}

bool
overview_target_open(void)
{
	return state.active && state.target_open;
}

struct output *
overview_output(void)
{
	return state.active ? state.output : NULL;
}

/* ---------------------------------------------------------------------- */
/* Geometry                                                                */
/* ---------------------------------------------------------------------- */

static double
progress_value(void)
{
	return clampd(state.progress.value, 0.0, 1.05);
}

static double
pos_value(void)
{
	return state.pos.value;
}

static struct rect
full_rect(void)
{
	return (struct rect){ 0, 0, state.layout_box.width, state.layout_box.height };
}

/* The current desktop's card: full output at p=0, zoomed out at p=1. */
static struct rect
base_card(double p)
{
	struct rect full = full_rect();
	struct wlr_box wa = state.usable;
	double z = CARD_SCALE;
	z = fmin(z, fmin(wa.width / fmax(1, full.width), wa.height / fmax(1, full.height)));
	struct rect target = {
		wa.x + (wa.width - full.width * z) / 2.0,
		wa.y + (wa.height - full.height * z) / 2.0,
		full.width * z, full.height * z,
	};
	return rect_lerp(full, target, p);
}

static struct rect
card_rect(int index, double p, double pos)
{
	struct rect base = base_card(p);
	double step = base.width + WORKSPACE_GAP;
	base.x += (index - pos) * step;
	return base;
}

/* Map a workspace-local rect onto card @index (output-local result). */
static struct rect
on_card(int index, struct rect local, double p, double pos)
{
	struct rect full = full_rect();
	struct rect card = card_rect(index, p, pos);
	double sx = card.width / fmax(1, full.width);
	double sy = card.height / fmax(1, full.height);
	return (struct rect){
		card.x + (local.x - full.x) * sx,
		card.y + (local.y - full.y) * sy,
		local.width * sx, local.height * sy,
	};
}

static struct rect
effective_target(struct item *item)
{
	double t = state.relayout.running ? clampd(state.relayout.value, 0, 1) : 1.0;
	return rect_lerp(item->prev_target, item->target, t);
}

/* ---------------------------------------------------------------------- */
/* Items                                                                   */
/* ---------------------------------------------------------------------- */

static struct item *
item_for_view(struct view *view)
{
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		if (item->view == view) {
			return item;
		}
	}
	return NULL;
}

static bool
view_wanted(struct view *view)
{
	if (!view->mapped || !view->surface || !view->workspace || !view->scene_tree) {
		return false;
	}
	if (view->output != state.output) {
		return false;
	}
	if (view->minimized && !rc.overview_include_minimized) {
		return false;
	}
	if (view->current.width <= 0 || view->current.height <= 0) {
		return false;
	}
	if (workspace_index(view->workspace) < 0) {
		return false;
	}
	struct view *root = root_of(view);
	if (root != view) {
		/* Dialogs follow their root; only shown when the root is. */
		return root && view_wanted(root);
	}
	/* Unfocusable helpers (docks, conky, ...) are not windows to pick. */
	return view->minimized || view_is_focusable(view);
}

static void
item_drop_pixels(struct item *item)
{
	if (item->proxy) {
		wlr_scene_node_destroy(&item->proxy->node);
		item->proxy = NULL;
	}
	if (item->placeholder) {
		wlr_scene_node_destroy(&item->placeholder->node);
		item->placeholder = NULL;
	}
	wlr_scene_snapshot_image_finish(&item->image);
	item->captured = false;
}

static void
item_destroy(struct item *item)
{
	item_drop_pixels(item);
	if (item->icon) {
		wlr_scene_node_destroy(&item->icon->scene_buffer->node);
	}
	wl_list_remove(&item->link);
	free(item);
}

static void
end_drag(void)
{
	state.drag.view = NULL;
	state.drag.armed = state.drag.dragging = state.drag.returning = false;
	anim_set(&state.drag_shrink, 0);
	anim_set(&state.drag_return, 0);
}

static void
forget_view(struct view *view)
{
	if (state.selected == view) {
		state.selected = NULL;
	}
	if (state.close_view == view) {
		state.close_view = NULL;
	}
	if (state.close_pressed == view) {
		state.close_pressed = NULL;
	}
	if (state.pressed == view) {
		state.pressed = NULL;
	}
	if (state.activate == view) {
		state.activate = NULL;
	}
	if (state.drag.view == view) {
		end_drag();
	}
}

/* Desired device-pixel scale for one proxy. */
static float
wanted_capture_scale(struct item *item, double budget_factor)
{
	struct item *root = item->root ? item->root : item;
	struct rect frame = view_frame(root->view);
	struct rect target = root->has_target ? root->target : frame;
	struct rect card = base_card(1);
	double open_scale = fmin(target.width / frame.width, target.height / frame.height)
		* card.width / fmax(1, state.layout_box.width);
	double k = fmin(1.0, fmax(open_scale, budget_factor));
	struct rect own = view_frame(item->view);
	double side = fmax(own.width, own.height) + 128;
	k = fmin(k, SNAPSHOT_MAX_SIDE / (side * state.scale));
	return (float)fmax(0.02, k * state.scale);
}

static double
image_bytes(const struct wlr_scene_snapshot_image *image)
{
	return image->buffer ? (double)image->buffer->width * image->buffer->height * 4 : 0;
}

/*
 * Retained proxies get half of what the backgrounds leave of the global
 * snapshot cap: replacing any proxy allocates before the old one is
 * released, so the peak (retained + largest replacement) still fits.
 */
static double
proxy_budget(void)
{
	double used = image_bytes(&state.wallpaper[0]) + image_bytes(&state.wallpaper[1]);
	return fmax(4.0 * 1024 * 1024,
		(SNAPSHOT_CAP_BYTES - used - SNAPSHOT_MARGIN_BYTES) / 2.0);
}

static double
budget_factor(void)
{
	double total = 0;
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		struct rect f = view_frame(item->view);
		total += (f.width + 128) * (f.height + 128) * state.scale * state.scale * 4;
	}
	double budget = proxy_budget();
	if (total <= budget) {
		return 1.0;
	}
	return sqrt(budget / total);
}

/*
 * (Re)capture one proxy. On failure the previous proxy (if any) is kept.
 * Returns false only when the item has no pixels at all afterwards.
 */
static bool
item_capture(struct item *item, float scale)
{
	struct wlr_scene_snapshot_image image;
	bool ok = wlr_scene_tree_snapshot_image(item->view->scene_tree, state.wlr_output,
		scale, &image);
	/* Memory pressure (global snapshot cap): one retry at half resolution
	 * before keeping the previous proxy. */
	if (!ok && scale > 0.1f) {
		ok = wlr_scene_tree_snapshot_image(item->view->scene_tree, state.wlr_output,
			scale / 2, &image);
	}
	if (!ok) {
		if (!item->capture_failed_logged) {
			wlr_log(WLR_INFO, "overview: no snapshot for '%s'", item->view->title);
			item->capture_failed_logged = true;
		}
		/* Do not retry every tick for an unchanged view. */
		item->revision = item->view->scene_tree->node.visual_revision;
		item->capture_scale = scale;
		return item->captured;
	}
	struct wlr_scene_buffer *proxy =
		wlr_scene_snapshot_image_present(&image, state.windows_tree, state.wlr_output);
	if (!proxy) {
		wlr_scene_snapshot_image_finish(&image);
		item->revision = item->view->scene_tree->node.visual_revision;
		item->capture_scale = scale;
		return item->captured;
	}
	/* Keep z-order: replace in place. */
	if (item->proxy) {
		wlr_scene_node_place_above(&proxy->node, &item->proxy->node);
	} else if (item->placeholder) {
		wlr_scene_node_place_above(&proxy->node, &item->placeholder->node);
	}
	item_drop_pixels(item);
	item->image = image;
	item->proxy = proxy;
	item->box = (struct rect){ image.box.x, image.box.y, image.box.width, image.box.height };
	item->frame = view_frame(item->view);
	item->revision = item->view->scene_tree->node.visual_revision;
	item->capture_scale = scale;
	item->captured = true;
	item->capture_failed_logged = false;
	return true;
}

/* Minimized views whose client dropped its buffer: titled placeholder,
 * never a synthetic live window. */
static void
item_placeholder(struct item *item)
{
	if (item->captured || item->placeholder) {
		return;
	}
	struct theme *theme = rc.theme;
	float color[4] = { theme->osd_bg_color[0], theme->osd_bg_color[1],
		theme->osd_bg_color[2], 0.9f };
	item->placeholder = lab_wlr_scene_rect_create(state.windows_tree, 1, 1, color);
	item->frame = view_frame(item->view);
	item->box = item->frame;
}

static void
sort_items(void)
{
	/* Insertion sort by rank; restack proxies to match (bottom first). */
	struct wl_list sorted;
	wl_list_init(&sorted);
	while (!wl_list_empty(&state.items)) {
		struct item *item = wl_container_of(state.items.next, item, link);
		wl_list_remove(&item->link);
		struct item *pos;
		struct wl_list *insert = &sorted;
		wl_list_for_each(pos, &sorted, link) {
			if (pos->rank > item->rank) {
				break;
			}
			insert = &pos->link;
		}
		wl_list_insert(insert, &item->link);
	}
	wl_list_insert_list(&state.items, &sorted);
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		struct wlr_scene_node *node = item->proxy ? &item->proxy->node
			: item->placeholder ? &item->placeholder->node : NULL;
		if (node) {
			wlr_scene_node_raise_to_top(node);
		}
	}
}

static int
compare_creation(const void *a, const void *b)
{
	const struct item *ia = *(struct item *const *)a;
	const struct item *ib = *(struct item *const *)b;
	return ia->view->creation_id < ib->view->creation_id ? -1
		: ia->view->creation_id > ib->view->creation_id;
}

static void
layout(void)
{
	bool animate = state.progress.value > 0.0 && state.active;
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		if (!item->root && item->has_target) {
			item->prev_target = effective_target(item);
		}
	}

	int count = wl_list_length(&state.items);
	if (!count) {
		return;
	}
	struct item **roots = xzalloc(sizeof(*roots) * count);
	struct overview_layout_input *inputs = xzalloc(sizeof(*inputs) * count);
	struct overview_layout_slot *slots = xzalloc(sizeof(*slots) * count);

	struct wlr_box wa = state.usable;
	double ax = wa.x + OUTER_MARGIN, ay = wa.y + OUTER_MARGIN;
	double aw = fmax(1, wa.width - 2 * OUTER_MARGIN);
	double ah = fmax(1, wa.height - 2 * OUTER_MARGIN);

	bool moved = false;
	struct workspace *ws;
	wl_list_for_each(ws, &server.workspaces.all, link) {
		int n = 0;
		wl_list_for_each(item, &state.items, link) {
			if (!item->root && item->workspace == ws) {
				roots[n++] = item;
			}
		}
		if (!n) {
			continue;
		}
		/* Oldest first: order never changes when windows move/focus. */
		qsort(roots, n, sizeof(*roots), compare_creation);
		for (int i = 0; i < n; i++) {
			struct rect f = roots[i]->captured ? roots[i]->frame : view_frame(roots[i]->view);
			inputs[i] = (struct overview_layout_input){ f.width, f.height };
		}
		overview_layout(inputs, n, ax, ay, aw, ah, SPACING, MAX_SCALE, slots);
		for (int i = 0; i < n; i++) {
			struct item *r = roots[i];
			struct rect target = { slots[i].x, slots[i].y,
				inputs[i].width * slots[i].scale, inputs[i].height * slots[i].scale };
			r->target = target;
			if (!r->has_target || !animate) {
				r->prev_target = target;
				r->has_target = true;
			}
			moved |= !rect_equal(r->prev_target, r->target);
		}
	}
	free(roots);
	free(inputs);
	free(slots);

	if (moved) {
		anim_set(&state.relayout, 0);
		anim_start(&state.relayout, 1, DURATION_MS);
	} else {
		anim_set(&state.relayout, 1);
	}
}

/* Cards outside the clipped output cannot show content updates. */
static bool
item_on_screen(struct item *item)
{
	int index = workspace_index(item->workspace);
	if (index < 0) {
		return false;
	}
	struct rect card = card_rect(index, progress_value(), pos_value());
	struct rect full = full_rect();
	/* One card of look-ahead keeps sliding neighbours ready. */
	return card.x + card.width > -full.width && card.x < 2 * full.width;
}

/* More windows share the same snapshot budget: keep previews live without
 * letting every content change force a full round of offscreen renders. */
static void
update_content_cadence(void)
{
	int on_screen = 0;
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		if (!item->minimized && item_on_screen(item)) {
			on_screen++;
		}
	}
	double hz = fmin(CONTENT_HZ, fmax(30.0, 120.0 / fmax(1, on_screen)));
	state.content_interval_ms = fmax(1000.0 / hz, state.tick_ms) * 0.9;
}

/*
 * Sync items with the wanted views. Returns false if @atomic and a required
 * proxy (current desktop, not minimized) could not be captured.
 */
static bool
refresh(bool atomic)
{
	bool changed = false;
	struct item *item, *tmp;
	wl_list_for_each_safe(item, tmp, &state.items, link) {
		if (!view_wanted(item->view)) {
			forget_view(item->view);
			item_destroy(item);
			changed = true;
		}
	}
	struct view *view;
	wl_list_for_each(view, &server.views, link) {
		if (!view_wanted(view)) {
			continue;
		}
		item = item_for_view(view);
		if (!item) {
			item = xzalloc(sizeof(*item));
			item->view = view;
			wl_list_insert(state.items.prev, &item->link);
			changed = true;
		}
		struct workspace *ws = view->workspace;
		bool minimized = view->minimized;
		uint64_t rank = view_rank(view);
		changed |= ws != item->workspace || minimized != item->minimized
			|| rank != item->rank;
		item->workspace = ws;
		item->minimized = minimized;
		item->rank = rank;
	}
	wl_list_for_each(item, &state.items, link) {
		struct view *root = root_of(item->view);
		item->root = root != item->view ? item_for_view(root) : NULL;
	}
	if (changed || state.dirty) {
		/* dirty: output geometry/workspace changes invalidate targets. */
		state.dirty = false;
		sort_items();
		layout();
		go_live();
	}

	double factor = budget_factor();
	/* Snapshot passes during motion steal the frame budget on GLES2. */
	bool motion = motion_active();
	wl_list_for_each(item, &state.items, link) {
		if (!item_on_screen(item)) {
			continue;
		}
		float scale = wanted_capture_scale(item, factor);
		bool first = !item->captured && !item->capture_failed_logged;
		bool scale_changed =
			fabsf(scale - item->capture_scale) > 0.05f * item->capture_scale;
		bool force = first || scale_changed;
		bool stale = force
			|| item->revision != item->view->scene_tree->node.visual_revision;
		if (!stale) {
			continue;
		}
		go_live();
		/* Content updates are capped; motion stays at output frame rate. */
		if (item->captured && !force && (!state.content_due || motion)) {
			continue;
		}
		struct rect old_frame = item->frame;
		bool had = item->captured;
		if (!item_capture(item, scale)) {
			bool required = !item->minimized
				&& item->workspace == server.workspaces.current;
			if (atomic && required) {
				return false;
			}
			item_placeholder(item);
		}
		if (had && item->captured && !item->root
				&& (fabs(old_frame.width - item->frame.width) > 0.5
				|| fabs(old_frame.height - item->frame.height) > 0.5)) {
			changed = true;
		}
	}
	if (changed) {
		sort_items();
		layout();
	}
	return true;
}

/* ---------------------------------------------------------------------- */
/* Backgrounds                                                             */
/* ---------------------------------------------------------------------- */

static void
destroy_cards(void)
{
	for (int i = 0; i < state.nr_cards; i++) {
		struct card *card = &state.cards[i];
		if (card->tree) {
			wlr_scene_node_destroy(&card->tree->node);
		}
	}
	free(state.cards);
	state.cards = NULL;
	state.nr_cards = 0;
}

static void
drop_backgrounds(void)
{
	destroy_cards();
	for (int i = 0; i < 2; i++) {
		wlr_scene_snapshot_image_finish(&state.wallpaper[i]);
	}
}

static void
theme_colors(float base[4], float card[4])
{
	struct theme *theme = rc.theme;
	/* Solid backdrop from the active light/dark theme; card fill is a
	 * separate shade so empty desktops stay distinguishable. */
	for (int i = 0; i < 3; i++) {
		base[i] = theme->osd_bg_color[i];
		card[i] = fminf(1.0f, theme->osd_bg_color[i] * 0.85f + 0.05f);
	}
	base[3] = card[3] = 1.0f;
}

static void
build_backgrounds(void)
{
	drop_backgrounds();
	for (int i = 0; i < 2; i++) {
		/* NULL result (empty layer) is fine: the base color shows. */
		wlr_scene_tree_snapshot_image(state.output->layer_tree[i], state.wlr_output,
			state.scale, &state.wallpaper[i]);
	}

	float base[4], card_color[4];
	theme_colors(base, card_color);
	state.nr_cards = wl_list_length(&server.workspaces.all);
	state.cards = xzalloc(sizeof(*state.cards) * state.nr_cards);
	for (int i = 0; i < state.nr_cards; i++) {
		struct card *card = &state.cards[i];
		card->workspace = workspace_at(i);
		card->tree = lab_wlr_scene_tree_create(state.cards_tree);
		card->fill = lab_wlr_scene_rect_create(card->tree, 1, 1, card_color);
		for (int k = 0; k < 2; k++) {
			if (state.wallpaper[k].buffer) {
				card->wallpaper[k] = wlr_scene_snapshot_image_present(
					&state.wallpaper[k], card->tree, state.wlr_output);
				if (card->wallpaper[k]) {
					wlr_scene_buffer_set_filter_mode(card->wallpaper[k],
						WLR_SCALE_FILTER_BILINEAR);
				}
			}
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Per-frame scene update                                                  */
/* ---------------------------------------------------------------------- */

static void
place_buffer(struct wlr_scene_buffer *buffer, struct rect r, double alpha)
{
	if (r.width < 0.5 || r.height < 0.5 || alpha <= 0.001) {
		wlr_scene_node_set_enabled(&buffer->node, false);
		return;
	}
	wlr_scene_node_set_enabled(&buffer->node, true);
	wlr_scene_node_set_position(&buffer->node,
		state.layout_box.x + r.x, state.layout_box.y + r.y);
	wlr_scene_buffer_set_dest_size(buffer, r.width, r.height);
	wlr_scene_buffer_set_opacity(buffer, (float)clampd(alpha, 0, 1));
}

static void
place_rect(struct wlr_scene_rect *rect, struct rect r)
{
	int w = (int)lround(r.width), h = (int)lround(r.height);
	if (w <= 0 || h <= 0) {
		wlr_scene_node_set_enabled(&rect->node, false);
		return;
	}
	wlr_scene_node_set_enabled(&rect->node, true);
	wlr_scene_node_set_position(&rect->node,
		state.layout_box.x + r.x, state.layout_box.y + r.y);
	wlr_scene_rect_set_size(rect, w, h);
}

/* Map a captured layout-coords rect through a frame->display transform. */
static struct rect
map_box(struct rect box, struct rect frame, struct rect display)
{
	double k = display.width / fmax(1, frame.width);
	return (struct rect){
		display.x + (box.x - frame.x) * k,
		display.y + (box.y - frame.y) * k,
		box.width * k, box.height * k,
	};
}

static bool
drag_shown(void)
{
	return state.drag.view && (state.drag.dragging || state.drag.returning);
}

static void
drag_state(double p, double pos, struct rect *out, double *alpha)
{
	if (state.drag.dragging) {
		double k = clampd(state.drag_shrink.value, 0, 1);
		double big = fmax(state.drag.start.width, state.drag.start.height);
		double to = big > DRAG_MAX_SIZE ? DRAG_MAX_SIZE / big : 1.0;
		double s = 1.0 + (to - 1.0) * k;
		double w = state.drag.start.width * s, h = state.drag.start.height * s;
		*out = (struct rect){ state.drag.pointer_x - state.drag.grab_x * w,
			state.drag.pointer_y - state.drag.grab_y * h, w, h };
		*alpha = 1.0 + (DRAG_OPACITY - 1.0) * k;
		return;
	}
	struct item *item = item_for_view(state.drag.view);
	struct rect slot = item ? on_card(workspace_index(item->workspace),
		item->current, p, pos) : state.drag.from;
	double t = clampd(state.drag_return.value, 0, 1);
	*out = rect_lerp(state.drag.from, slot, t);
	*alpha = state.drag.from_alpha + (1.0 - state.drag.from_alpha) * t;
}

/* Display rect (output-local) of a root item's frame. */
static struct rect
root_display(struct item *item, double p, double pos)
{
	return on_card(workspace_index(item->workspace), item->current, p, pos);
}

/* App icon of root @item on the bottom edge of its @display rect (output-local) */
static void
update_icon(struct item *item, struct rect display, double alpha, bool shown)
{
	shown = shown && alpha > 0.001 && display.width >= ICON_MIN_WINDOW;
	if (!shown) {
		if (item->icon) {
			wlr_scene_node_set_enabled(&item->icon->scene_buffer->node, false);
		}
		return;
	}
	if (!item->icon) {
		item->icon = scaled_icon_buffer_create(state.icons_tree, ICON_SIZE, ICON_SIZE);
		scaled_icon_buffer_set_view(item->icon, item->view);
	}
	struct wlr_scene_buffer *buffer = item->icon->scene_buffer;
	wlr_scene_node_set_enabled(&buffer->node, true);
	wlr_scene_buffer_set_opacity(buffer, (float)alpha);
	wlr_scene_node_set_position(&buffer->node,
		state.layout_box.x + (int)round(display.x + (display.width - ICON_SIZE) / 2.0),
		state.layout_box.y + (int)round(display.y + display.height - ICON_SIZE / 2.0));
}

static void
update_label(struct rect rect)
{
	struct view *view = state.selected;
	int max_width = (int)fmax(80.0, rect.width);
	if (!state.label) {
		state.label = scaled_font_buffer_create(state.top_tree);
		if (!state.label) {
			return;
		}
	}
	if (!state.label_text || strcmp(state.label_text, view->title)
			|| state.label_max_width != max_width) {
		free(state.label_text);
		state.label_text = xstrdup(view->title);
		state.label_max_width = max_width;
		struct theme *theme = rc.theme;
		scaled_font_buffer_update(state.label, view->title[0] ? view->title : view->app_id,
			max_width, &rc.font_osd, theme->osd_label_text_color, theme->osd_bg_color);
	}
	struct rect full = full_rect();
	double x = rect.x + (rect.width - state.label->width) / 2.0;
	/* Below the app icon when the window shows one, else on the edge */
	double y = rect.width >= ICON_MIN_WINDOW
		? rect.y + rect.height + ICON_SIZE / 2.0 + ICON_LABEL_GAP
		: rect.y + rect.height - state.label->height / 2.0;
	x = clampd(x, 0, fmax(0, full.width - state.label->width));
	y = clampd(y, 0, fmax(0, full.height - state.label->height));
	wlr_scene_node_set_enabled(&state.label->scene_buffer->node, true);
	wlr_scene_node_set_position(&state.label->scene_buffer->node,
		state.layout_box.x + round(x), state.layout_box.y + round(y));
}

static void
hide_label(void)
{
	if (state.label) {
		wlr_scene_node_set_enabled(&state.label->scene_buffer->node, false);
	}
}

static struct lab_data_buffer *
close_button_create_buffer(struct scaled_buffer *scaled_buffer, double scale)
{
	bool hovered = scaled_buffer->data != NULL;
	struct theme *theme = rc.theme;
	struct lab_data_buffer *buffer = buffer_create_cairo(CLOSE_SIZE, CLOSE_SIZE, scale);
	if (!buffer) {
		return NULL;
	}
	cairo_t *cairo = cairo_create(buffer->surface);
	/* Inverted OSD colours stand out on light and dark titlebars alike;
	 * hovered it turns into the theme's close-button red. */
	set_cairo_color(cairo, hovered ? theme->window_button_close_hover_bg_color
		: theme->osd_label_text_color);
	cairo_arc(cairo, CLOSE_SIZE / 2.0, CLOSE_SIZE / 2.0, CLOSE_SIZE / 2.0, 0, 2 * acos(-1.0));
	cairo_fill(cairo);
	float white[4] = { 1, 1, 1, 1 };
	set_cairo_color(cairo, hovered ? white : theme->osd_bg_color);
	cairo_set_line_width(cairo, CLOSE_STROKE);
	cairo_set_line_cap(cairo, CAIRO_LINE_CAP_ROUND);
	double lo = (CLOSE_SIZE - CLOSE_GLYPH) / 2.0, hi = lo + CLOSE_GLYPH;
	cairo_move_to(cairo, lo, lo);
	cairo_line_to(cairo, hi, hi);
	cairo_move_to(cairo, hi, lo);
	cairo_line_to(cairo, lo, hi);
	cairo_stroke(cairo);
	cairo_destroy(cairo);
	return buffer;
}

static const struct scaled_buffer_impl close_button_impl = {
	.create_buffer = close_button_create_buffer,
};

static void
hide_close_button(void)
{
	state.close_view = NULL;
	state.close_hovered = false;
	for (int i = 0; i < 2; i++) {
		if (state.close_button[i]) {
			wlr_scene_node_set_enabled(&state.close_button[i]->scene_buffer->node, false);
		}
	}
}

/* Close button at the top corner of @rect (output-local) where the titlebar
 * layout puts the close button: right unless it is on the left. */
static void
update_close_button(struct rect rect)
{
	bool left = false;
	for (int i = 0; i < rc.nr_title_buttons_left; i++) {
		left |= rc.title_buttons_left[i] == LAB_NODE_BUTTON_CLOSE;
	}
	double cx = left ? rect.x + CLOSE_INSET : rect.x + rect.width - CLOSE_INSET;
	double cy = rect.y + CLOSE_INSET;
	struct rect full = full_rect();
	struct rect box = {
		clampd(round(cx - CLOSE_SIZE / 2.0), 0, fmax(0, full.width - CLOSE_SIZE)),
		clampd(round(cy - CLOSE_SIZE / 2.0), 0, fmax(0, full.height - CLOSE_SIZE)),
		CLOSE_SIZE, CLOSE_SIZE,
	};
	for (int i = 0; i < 2; i++) {
		if (!state.close_button[i]) {
			state.close_button[i] = scaled_buffer_create(state.top_tree,
				&close_button_impl, /* drop_buffer */ true);
			state.close_button[i]->data = i ? (void *)1 : NULL;
			scaled_buffer_request_update(state.close_button[i], CLOSE_SIZE, CLOSE_SIZE);
		}
		struct wlr_scene_node *node = &state.close_button[i]->scene_buffer->node;
		wlr_scene_node_set_position(node, state.layout_box.x + (int)box.x,
			state.layout_box.y + (int)box.y);
		wlr_scene_node_set_enabled(node, state.close_hovered == (i == 1));
	}
	state.close_view = state.selected;
	state.close_box = box;
}

/*
 * Accent frame around the selected window's frame rect @r (output-local),
 * drawn below the window proxy so windows stacked above occlude it. It follows
 * the window's corner radius (cornerRadius, scaled like the proxy): one ring
 * with a rounded hole where the renderer draws rounded shapes, else four
 * square edges.
 */
static void
update_highlight(struct item *item, struct rect r, double alpha)
{
	if (!item || !item->proxy || alpha <= 0.001) {
		wlr_scene_node_set_enabled(&state.highlight->node, false);
		return;
	}
	float color[4];
	const float *accent = rc.theme->osd_window_switcher_thumbnail.item_active_border_color;
	for (int i = 0; i < 4; i++) {
		color[i] = accent[i] * (float)alpha; /* premultiplied */
	}
	int b = HIGHLIGHT_WIDTH;
	int w = (int)lround(r.width), h = (int)lround(r.height);
	if (w < 1 || h < 1) {
		update_highlight(NULL, r, 0);
		return;
	}
	wlr_scene_node_set_position(&state.highlight->node,
		state.layout_box.x + r.x, state.layout_box.y + r.y);

	double scale = item->frame.width > 0 ? r.width / item->frame.width : 1.0;
	double radius = MIN(view_frame_corner_radius(item->view) * scale, MIN(w, h) / 2.0);
	bool ring = radius > 0 && state.renderer && state.renderer->features.rounded;
	wlr_scene_node_set_enabled(&state.highlight_ring->node, ring);
	for (int i = 0; i < 4; i++) {
		wlr_scene_node_set_enabled(&state.highlight_edges[i]->node, !ring);
	}
	if (ring) {
		/* The hole reaches one pixel under the proxy: both edges are
		 * fractional and filtered, and two partial coverages would leave
		 * a light seam. */
		wlr_scene_rect_set_color(state.highlight_ring, color);
		wlr_scene_node_set_position(&state.highlight_ring->node, -b, -b);
		wlr_scene_rect_set_size(state.highlight_ring, w + 2 * b, h + 2 * b);
		struct wlr_fbox clip = { 0, 0, w + 2 * b, h + 2 * b };
		struct wlr_fbox hole = { b + 1, b + 1, w - 2, h - 2 };
		wlr_scene_rect_set_rounded(state.highlight_ring, &clip, (float)(radius + b),
			&hole, (float)MAX(radius - 1, 0));
	} else {
		/* Edges reach one pixel under the proxy, as the ring's hole does. */
		struct wlr_box edges[4] = {
			{ -b, -b, w + 2 * b, b + 1 },
			{ -b, h - 1, w + 2 * b, b + 1 },
			{ -b, 0, b + 1, h },
			{ w - 1, 0, b + 1, h },
		};
		for (int i = 0; i < 4; i++) {
			wlr_scene_rect_set_color(state.highlight_edges[i], color);
			wlr_scene_node_set_position(&state.highlight_edges[i]->node,
				edges[i].x, edges[i].y);
			wlr_scene_rect_set_size(state.highlight_edges[i],
				edges[i].width, edges[i].height);
		}
	}
	wlr_scene_node_set_enabled(&state.highlight->node, true);
	/* Below the selected window: windows stacked above occlude the frame. */
	wlr_scene_node_place_below(&state.highlight->node, &item->proxy->node);
}

static bool
settled(void)
{
	return state.target_open && !state.progress.running && !state.relayout.running
		&& !state.pos.running && !state.gesture.active && state.progress.value >= 1.0;
}

float
overview_top_layer_reveal(struct output *output)
{
	if (!state.active || !state.stage || state.output != output) {
		return -1;
	}
	return clampd(progress_value(), 0, 1);
}

static void
apply(void)
{
	const double p = progress_value();
	const double pc = clampd(p, 0, 1);
	const double pos = pos_value();
	struct rect full = full_rect();

	/* Solid backdrop covering the whole output. */
	float base[4], card_fill[4];
	theme_colors(base, card_fill);
	(void)card_fill;
	wlr_scene_rect_set_color(state.base, base);
	place_rect(state.base, full);

	for (int i = 0; i < state.nr_cards; i++) {
		struct card *card = &state.cards[i];
		struct rect rect = card_rect(i, p, pos);
		bool visible = rect.x < full.width && rect.x + rect.width > 0;
		wlr_scene_node_set_enabled(&card->tree->node, visible);
		if (!visible) {
			continue;
		}
		/* Card tree at the card origin; children are card-relative. */
		struct rect origin = { rect.x, rect.y, 0, 0 };
		wlr_scene_node_set_position(&card->tree->node,
			state.layout_box.x + rect.x, state.layout_box.y + rect.y);
		int w = (int)lround(rect.width), h = (int)lround(rect.height);
		wlr_scene_node_set_position(&card->fill->node, 0, 0);
		wlr_scene_rect_set_size(card->fill, w > 0 ? w : 1, h > 0 ? h : 1);
		for (int k = 0; k < 2; k++) {
			if (!card->wallpaper[k]) {
				continue;
			}
			struct rect local = {
				state.wallpaper[k].box.x - state.layout_box.x,
				state.wallpaper[k].box.y - state.layout_box.y,
				state.wallpaper[k].box.width, state.wallpaper[k].box.height };
			struct rect r = on_card(i, local, p, pos);
			/* place_buffer adds the output origin; children are card-relative. */
			r.x -= origin.x + state.layout_box.x;
			r.y -= origin.y + state.layout_box.y;
			place_buffer(card->wallpaper[k], r, 1.0);
		}
	}

	/* Roots first: compute current rect and display transform. */
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		if (item->root || !item->has_target) {
			continue;
		}
		struct rect frame = item->captured || item->placeholder ? item->frame
			: view_frame(item->view);
		struct rect local = { frame.x - state.layout_box.x, frame.y - state.layout_box.y,
			frame.width, frame.height };
		struct rect target = effective_target(item);
		double ts = fmin(target.width / frame.width, target.height / frame.height);
		double s = 1.0 + (ts - 1.0) * p;
		double gcx = local.x + local.width / 2, gcy = local.y + local.height / 2;
		double tcx = target.x + target.width / 2, tcy = target.y + target.height / 2;
		double cx = lerp(gcx, tcx, p), cy = lerp(gcy, tcy, p);
		item->current = (struct rect){ cx - frame.width * s / 2, cy - frame.height * s / 2,
			frame.width * s, frame.height * s };
	}

	struct item *selected_item = NULL;
	struct rect selected_rect = { 0 };
	wl_list_for_each(item, &state.items, link) {
		struct item *root = item->root ? item->root : item;
		if (!root->has_target) {
			continue;
		}
		struct rect display = root_display(root, p, pos);
		double alpha = 1.0;
		bool activating = state.activate && root_of(state.activate) == root->view;
		if (root->minimized && !activating) {
			alpha = pc * MINIMIZED_ALPHA;
		} else if (root->minimized) {
			alpha = fmax(pc * MINIMIZED_ALPHA, 1.0 - pc);
		}
		if (state.drag.view == root->view && drag_shown()) {
			drag_state(p, pos, &display, &alpha);
		}
		struct rect root_frame = root->captured || root->placeholder ? root->frame
			: view_frame(root->view);
		struct rect box = map_box(item->box, root_frame, display);
		if (item->proxy) {
			place_buffer(item->proxy, box, alpha);
			bool exact = fabs(box.width * state.scale - item->image.buffer->width) < 1.0
				&& fabs(box.height * state.scale - item->image.buffer->height) < 1.0;
			wlr_scene_buffer_set_filter_mode(item->proxy, exact
				? WLR_SCALE_FILTER_NEAREST : WLR_SCALE_FILTER_BILINEAR);
		} else if (item->placeholder) {
			place_rect(item->placeholder, box);
			float color[4] = { rc.theme->osd_bg_color[0] * (float)alpha,
				rc.theme->osd_bg_color[1] * (float)alpha,
				rc.theme->osd_bg_color[2] * (float)alpha, (float)alpha };
			wlr_scene_rect_set_color(item->placeholder, color);
		}
		if (!item->root) {
			bool dragged = state.drag.view == item->view && drag_shown();
			update_icon(item, display, fmin(alpha, pc), !dragged);
		}
		if (!item->root && root->view == state.selected && !drag_shown()) {
			selected_item = item;
			selected_rect = (struct rect){ state.layout_box.x + display.x,
				state.layout_box.y + display.y, display.width, display.height };
		}
	}

	/* The dragged window floats above everything else. */
	if (drag_shown()) {
		wl_list_for_each(item, &state.items, link) {
			struct item *root = item->root ? item->root : item;
			if (root->view == state.drag.view && item->proxy) {
				wlr_scene_node_raise_to_top(&item->proxy->node);
			}
		}
	}

	if (selected_item && state.target_open) {
		struct rect r = { selected_rect.x - state.layout_box.x,
			selected_rect.y - state.layout_box.y, selected_rect.width, selected_rect.height };
		update_highlight(selected_item, r, pc);
		bool on_screen = r.x >= 0 && r.x + r.width <= full.width;
		if (settled() && on_screen) {
			update_label(r);
			update_close_button(r);
		} else {
			hide_label();
			hide_close_button();
		}
	} else {
		update_highlight(NULL, (struct rect){ 0 }, 0);
		hide_label();
		hide_close_button();
	}
}

/* Keep occluded clients rendering: the stage hides them from scene output. */
static void
send_frame_done_iter(struct wlr_surface *surface, int sx, int sy, void *data)
{
	wlr_surface_send_frame_done(surface, data);
}

static void
send_frame_dones(void)
{
	struct timespec t;
	now(&t);
	struct item *item;
	wl_list_for_each(item, &state.items, link) {
		if (item->minimized || !item->view->surface
				|| item->workspace != server.workspaces.current) {
			continue;
		}
		wlr_surface_for_each_surface(item->view->surface, send_frame_done_iter, &t);
	}
}

/* ---------------------------------------------------------------------- */
/* Lifecycle                                                               */
/* ---------------------------------------------------------------------- */

static bool
animating(void)
{
	return state.progress.running || state.pos.running || state.relayout.running
		|| state.drag_shrink.running || state.drag_return.running;
}

/*
 * Arm the tick unless an earlier one is pending: timer_update replaces the
 * deadline, so re-arming on every input event would starve rendering while
 * a >125 Hz pointer or touchpad keeps moving.
 */
static void
schedule(void)
{
	if (!state.timer) {
		return;
	}
	double now_ms = monotonic_ms();
	bool fast = animating() || state.gesture.active || state.drag.dragging
		|| now_ms < state.live_until_ms;
	double target;
	if (fast) {
		/* Carry the fractional frame phase so 120 Hz paces 8/9 ms. */
		target = state.frame_phase_valid && state.frame_due_ms >= now_ms - 2 * state.tick_ms
			? state.frame_due_ms + state.tick_ms : now_ms + state.tick_ms;
	} else {
		target = now_ms + TICK_IDLE_MS;
	}
	if (state.tick_armed && state.tick_due <= target) {
		return;
	}
	int delay = (int)ceil(target - now_ms);
	if (delay < 1) {
		delay = 1;
	}
	state.tick_armed = true;
	state.tick_due = now_ms + delay;
	state.frame_due_ms = target;
	state.frame_phase_valid = fast;
	wl_event_source_timer_update(state.timer, delay);
}

static bool
output_geometry_changed(void)
{
	struct wlr_box box;
	wlr_output_layout_get_box(server.output_layout, state.wlr_output, &box);
	return !wlr_box_equal(&box, &state.layout_box)
		|| !wlr_box_equal(&state.output->usable_area, &state.usable)
		|| state.wlr_output->scale != state.scale;
}

static void
read_output_geometry(void)
{
	wlr_output_layout_get_box(server.output_layout, state.wlr_output, &state.layout_box);
	state.usable = state.output->usable_area;
	state.scale = state.wlr_output->scale;
	double refresh_hz = state.wlr_output->refresh > 0
		? state.wlr_output->refresh / 1000.0 : 60.0;
	state.tick_ms = 1000.0 / refresh_hz;
	state.content_interval_ms = state.tick_ms;
	if (state.stage) {
		/* Per-output stage: neighbour cards and spanning proxies must not
		 * draw on adjacent outputs. Stage is at the scene origin. */
		pixman_region32_t clip;
		pixman_region32_init_rect(&clip, state.layout_box.x, state.layout_box.y,
			state.layout_box.width, state.layout_box.height);
		wlr_scene_tree_set_clip_region(state.stage, &clip);
		pixman_region32_fini(&clip);
	}
}

static int
tick(void *data)
{
	(void)data;
	state.tick_armed = false;
	if (!state.active) {
		return 0;
	}
	if (!output_is_usable(state.output)
			|| (server.session_lock_manager && server.session_lock_manager->locked)) {
		overview_cancel();
		return 0;
	}
	anim_step(&state.progress);
	anim_step(&state.pos);
	anim_step(&state.relayout);
	anim_step(&state.drag_shrink);
	anim_step(&state.drag_return);

	if (state.drag.returning && !state.drag_return.running) {
		end_drag();
	}

	if (!state.target_open && !state.gesture.active && !animating()) {
		finalize(true);
		return 0;
	}

	if (output_geometry_changed()) {
		read_output_geometry();
		build_backgrounds();
		struct item *item;
		wl_list_for_each(item, &state.items, link) {
			item->has_target = false;
			item->capture_scale = 0; /* force recapture at the new scale */
		}
		state.dirty = true;
	}
	if (wl_list_length(&server.workspaces.all) != state.nr_cards) {
		build_backgrounds();
		state.dirty = true;
	}
	update_content_cadence();
	double now_ms = monotonic_ms();
	state.content_due = state.last_content_ms <= 0
		|| now_ms - state.last_content_ms >= state.content_interval_ms;
	if (state.content_due) {
		state.last_content_ms = now_ms;
	}
	refresh(false);
	apply();
	/* Panels hidden by a fullscreen view follow the opening progress */
	desktop_update_top_layer_visibility();
	if (state.content_due && !motion_active()) {
		send_frame_dones();
	}
	schedule();
	return 0;
}

static void
handle_output_destroy(struct wl_listener *listener, void *data)
{
	(void)listener;
	(void)data;
	overview_cancel();
}

static void
handle_renderer_destroy(struct wl_listener *listener, void *data)
{
	(void)listener;
	(void)data;
	overview_cancel();
}

static void
teardown(void)
{
	struct item *item, *tmp;
	wl_list_for_each_safe(item, tmp, &state.items, link) {
		item_destroy(item);
	}
	drop_backgrounds();
	if (state.stage) {
		/* Font buffer and rects are destroyed with the tree. */
		wlr_scene_node_destroy(&state.stage->node);
	}
	state.stage = NULL;
	state.base = NULL;
	state.cards_tree = state.windows_tree = state.icons_tree = state.top_tree = NULL;
	state.highlight = NULL;
	state.highlight_ring = NULL;
	state.label = NULL;
	state.close_button[0] = state.close_button[1] = NULL;
	state.close_view = state.close_pressed = NULL;
	state.close_hovered = false;
	free(state.label_text);
	state.label_text = NULL;
	if (state.timer) {
		wl_event_source_remove(state.timer);
		state.timer = NULL;
	}
	state.tick_armed = false;
	state.content_due = false;
	/* The stage is gone: hide panels again behind a fullscreen view */
	desktop_update_top_layer_visibility();
	state.last_content_ms = 0;
	state.live_until_ms = 0;
	state.frame_phase_valid = false;
	state.activated = false;
	if (state.wlr_output) {
		wl_list_remove(&state.output_destroy.link);
		state.wlr_output = NULL;
	}
	if (state.renderer) {
		wl_list_remove(&state.renderer_destroy.link);
		state.renderer = NULL;
	}
	state.output = NULL;
	state.active = false;
	state.target_open = false;
	state.selected = state.pressed = NULL;
	state.pressed_valid = false;
	state.gesture.active = false;
	state.touch_down = false;
	state.touch_id = -1;
	end_drag();
}

static void
finalize(bool restore_focus)
{
	if (!state.active) {
		return;
	}
	struct view *activate = state.activate;
	struct workspace *at_open = state.workspace_at_open;
	bool focus_at_open = state.focus_at_open;
	bool activated = state.activated;
	state.activate = NULL;
	teardown();

	struct seat *seat = &server.seat;
	bool locked = server.session_lock_manager && server.session_lock_manager->locked;
	if (server.input_mode != LAB_INPUT_STATE_OVERVIEW) {
		return;
	}
	if (activated && !locked) {
		/* Activation already raised/focused the selection at close start. */
		seat_focus_override_end(seat, /*restore_focus*/ false);
		cursor_update_focus();
	} else if (activate && !locked) {
		seat_focus_override_end(seat, /*restore_focus*/ false);
		if (activate->workspace && activate->workspace != server.workspaces.current) {
			workspaces_switch_to(activate->workspace, /*update_focus*/ false);
		}
		if (activate->minimized) {
			view_minimize(activate, false);
		}
		desktop_focus_view(activate, /*raise*/ true);
		cursor_update_focus();
	} else if (server.workspaces.current != at_open && !locked) {
		seat_focus_override_end(seat, /*restore_focus*/ false);
		desktop_focus_topmost_view();
		cursor_update_focus();
	} else {
		/* The saved focus may have been unmapped, minimized or dragged to
		 * another desktop while focus changes were held back. */
		struct wlr_surface *saved = seat->focus_override.surface;
		struct view *saved_view = saved ? view_from_wlr_surface(saved) : NULL;
		/* NULL saved focus is only valid if nothing was focused at entry;
		 * otherwise the focused surface was destroyed meanwhile. */
		bool valid = saved ? !saved_view || (saved_view->mapped && !saved_view->minimized
			&& (saved_view->workspace == server.workspaces.current
				|| saved_view->visible_on_all_workspaces)) : !focus_at_open;
		if (valid) {
			seat_focus_override_end(seat, restore_focus && !locked);
		} else {
			seat_focus_override_end(seat, /*restore_focus*/ false);
			if (!locked) {
				desktop_focus_topmost_view();
				cursor_update_focus();
			}
		}
	}
}

static bool
start(struct output *output)
{
	if (state.active || !output || !output_is_usable(output)) {
		return false;
	}
	if (!overview_input_allowed() || server.input_mode != LAB_INPUT_STATE_PASSTHROUGH) {
		return false;
	}
	if (!wlr_scene_output_snapshot_supported(output->wlr_output)) {
		wlr_log(WLR_INFO, "overview: output %s cannot produce SDR snapshots",
			output->wlr_output->name);
		return false;
	}
	if (!workspace_at(0)) {
		return false;
	}

	state.output = output;
	state.wlr_output = output->wlr_output;
	state.output_destroy.notify = handle_output_destroy;
	wl_signal_add(&state.wlr_output->events.destroy, &state.output_destroy);
	state.renderer = state.wlr_output->renderer;
	state.renderer_destroy.notify = handle_renderer_destroy;
	wl_signal_add(&state.renderer->events.destroy, &state.renderer_destroy);
	read_output_geometry();
	wl_list_init(&state.items);
	state.active = true;
	state.target_open = false;
	state.workspace_at_open = server.workspaces.current;
	state.activate = NULL;
	anim_set(&state.progress, 0);
	anim_set(&state.pos, current_index());
	anim_set(&state.relayout, 1);
	state.last_content_ms = 0;
	state.content_due = true;
	state.live_until_ms = 0;
	state.frame_phase_valid = false;
	state.activated = false;
	end_drag();

	state.stage = lab_wlr_scene_tree_create(&server.scene->tree);
	/* Above views, popups and unmanaged surfaces; below panels and OSDs. */
	wlr_scene_node_place_below(&state.stage->node, &output->layer_tree[2]->node);
	float base[4], card_color[4];
	theme_colors(base, card_color);
	state.base = lab_wlr_scene_rect_create(state.stage, 1, 1, base);
	float clear[4] = { 0 };
	state.cards_tree = lab_wlr_scene_tree_create(state.stage);
	state.windows_tree = lab_wlr_scene_tree_create(state.stage);
	state.highlight = lab_wlr_scene_tree_create(state.windows_tree);
	for (int i = 0; i < 4; i++) {
		state.highlight_edges[i] = lab_wlr_scene_rect_create(state.highlight,
			1, 1, clear);
	}
	state.highlight_ring = lab_wlr_scene_rect_create(state.highlight, 1, 1, clear);
	wlr_scene_node_set_enabled(&state.highlight->node, false);
	state.icons_tree = lab_wlr_scene_tree_create(state.stage);
	state.top_tree = lab_wlr_scene_tree_create(state.stage);
	read_output_geometry(); /* applies the stage clip */
	/* Scene allocations use labwc's fail-fast wrappers (OOM aborts). */
	state.timer = wl_event_loop_add_timer(server.wl_event_loop, tick, NULL);
	if (!state.timer) {
		teardown();
		return false;
	}

	/* Hidden while capturing so the background snapshot never sees it. */
	wlr_scene_node_set_enabled(&state.stage->node, false);
	build_backgrounds();
	/* Atomic: every visible window must have pixels, or nothing changes. */
	if (!refresh(true)) {
		wlr_log(WLR_INFO, "overview: refusing to open, window snapshot failed");
		teardown();
		return false;
	}
	wlr_scene_node_set_enabled(&state.stage->node, true);
	state.focus_at_open = server.seat.wlr_seat->keyboard_state.focused_surface != NULL;
	seat_focus_override_begin(&server.seat, LAB_INPUT_STATE_OVERVIEW, LAB_CURSOR_DEFAULT);
	apply();
	/* After apply(): the stage is placed, so the panel lookup is current. */
	cursor_overview_entered();
	go_live();
	schedule();
	return true;
}

/* Selection is a commitment: raise/unminimize/focus now so the exit
 * animation reveals an already-active window. */
static void
activate_now(struct view *view)
{
	if (!view || state.activated) {
		return;
	}
	state.activated = true;
	if (view->minimized) {
		view_restore_without_animation(view);
	}
	desktop_focus_view(view, /* raise */ true);
	struct view *focus = view_get_modal_dialog(view);
	seat_focus_view_during_overview(&server.seat, focus ? focus : view);
}

static void
close_overview(struct view *activate, double duration_ms)
{
	if (!state.active) {
		return;
	}
	state.target_open = false;
	state.activate = activate;
	state.selected = NULL;
	state.pressed = NULL;
	end_drag();
	if (activate && activate->workspace && activate->workspace != server.workspaces.current) {
		int index = workspace_index(activate->workspace);
		if (index >= 0) {
			anim_start(&state.pos, index, duration_ms);
		}
	}
	if (activate) {
		activate_now(activate);
	}
	anim_start(&state.progress, 0, duration_ms);
	schedule();
	if (!animating()) {
		/* Animations disabled: restore synchronously (deterministic). */
		finalize(true);
	}
}

static void
goto_card(int index)
{
	struct workspace *ws = workspace_at(index);
	if (!ws) {
		return;
	}
	if (ws != server.workspaces.current) {
		workspaces_switch_to(ws, /*update_focus*/ false);
	}
	anim_start(&state.pos, index, DURATION_MS);
	state.selected = NULL;
}

bool
overview_open(struct output *output)
{
	if (!output) {
		output = output_nearest_to_cursor();
	}
	if (state.active) {
		if (!state.target_open && !state.gesture.active && output == state.output) {
			/* A selected window has already committed the close. */
			if (state.activated) {
				return false;
			}
			/* Reverse a running close. */
			state.target_open = true;
			state.activate = NULL;
			anim_start(&state.progress, 1, DURATION_MS);
			return true;
		}
		return false;
	}
	if (!start(output)) {
		return false;
	}
	state.target_open = true;
	anim_start(&state.progress, 1, DURATION_MS);
	apply();
	return true;
}

void
overview_close(void)
{
	if (state.active && state.target_open) {
		close_overview(NULL, DURATION_MS);
	}
}

bool
overview_toggle(struct output *output)
{
	if (state.active && state.target_open) {
		if (state.gesture.active) {
			return false;
		}
		close_overview(NULL, DURATION_MS);
		return true;
	}
	return overview_open(output);
}

void
overview_cancel(void)
{
	if (!state.active) {
		return;
	}
	state.activate = NULL;
	finalize(true);
}

void
overview_finish(void)
{
	overview_cancel();
}

/* ---------------------------------------------------------------------- */
/* Core hooks                                                              */
/* ---------------------------------------------------------------------- */

void
overview_view_mapped(struct view *view)
{
	(void)view;
	if (state.active) {
		state.dirty = true;
		go_live();
		schedule();
	}
}

void
overview_view_unmapped(struct view *view)
{
	if (!state.active) {
		return;
	}
	/* Synchronous: the view pointer may be freed right after. */
	forget_view(view);
	struct item *item = item_for_view(view), *other;
	if (item) {
		wl_list_for_each(other, &state.items, link) {
			if (other->root == item) {
				other->root = NULL;
			}
		}
		item_destroy(item);
		layout();
	}
	go_live();
	schedule();
}

void
overview_view_changed(struct view *view)
{
	if (!state.active) {
		return;
	}
	if (state.label_text && view == state.selected) {
		/* Title redraw on next tick. */
		free(state.label_text);
		state.label_text = NULL;
	}
	state.dirty = true;
	go_live();
	schedule();
}

void
overview_output_changed(struct output *output)
{
	if (state.active && output == state.output) {
		go_live();
		schedule();
	}
}

void
overview_output_destroyed(struct output *output)
{
	if (state.active && output == state.output) {
		overview_cancel();
	}
}

void
overview_workspace_switched(void)
{
	if (!state.active) {
		return;
	}
	int index = current_index();
	if (!state.gesture.active && fabs(state.pos.to - index) > 1e-6) {
		anim_start(&state.pos, index, DURATION_MS);
	}
	state.dirty = true;
	go_live();
	schedule();
}

void
overview_reconfigure(void)
{
	/* Theme/config changed under us: stage colours and fonts are stale. */
	overview_cancel();
}

/* ---------------------------------------------------------------------- */
/* Hit testing                                                             */
/* ---------------------------------------------------------------------- */

static bool
to_local(double lx, double ly, double *x, double *y)
{
	*x = lx - state.layout_box.x;
	*y = ly - state.layout_box.y;
	return rect_contains(full_rect(), *x, *y);
}

static int
card_at(double x, double y)
{
	/* Cards outside the (clipped) output are invisible: never targets. */
	if (!rect_contains(full_rect(), x, y)) {
		return -1;
	}
	double p = progress_value(), pos = pos_value();
	for (int i = 0; i < state.nr_cards; i++) {
		if (rect_contains(card_rect(i, p, pos), x, y)) {
			return i;
		}
	}
	return -1;
}

static struct view *
view_at(double x, double y)
{
	double p = progress_value(), pos = pos_value();
	struct item *item;
	wl_list_for_each_reverse(item, &state.items, link) {
		if (item->root || !item->has_target) {
			continue;
		}
		struct rect display = root_display(item, p, pos);
		/* The app icon below the window belongs to it */
		struct rect icon = { display.x + (display.width - ICON_SIZE) / 2.0,
			display.y + display.height - ICON_SIZE / 2.0, ICON_SIZE, ICON_SIZE };
		if (rect_contains(display, x, y) || (display.width >= ICON_MIN_WINDOW
				&& item->icon && item->icon->scene_buffer->node.enabled
				&& rect_contains(icon, x, y))) {
			return item->view;
		}
	}
	return NULL;
}

static void
set_selected(struct view *view)
{
	if (view != state.selected) {
		state.selected = view;
		go_live();
		schedule();
	}
}

/* ---------------------------------------------------------------------- */
/* Pointer / touch                                                         */
/* ---------------------------------------------------------------------- */

static void
start_drag(void)
{
	struct item *item = item_for_view(state.drag.view);
	if (!item) {
		end_drag();
		return;
	}
	state.drag.start = root_display(item, progress_value(), pos_value());
	state.drag.grab_x = clampd((state.drag.press_x - state.drag.start.x)
		/ fmax(1, state.drag.start.width), 0, 1);
	state.drag.grab_y = clampd((state.drag.press_y - state.drag.start.y)
		/ fmax(1, state.drag.start.height), 0, 1);
	state.drag.armed = false;
	state.drag.dragging = true;
	anim_set(&state.drag_shrink, 0);
	anim_start(&state.drag_shrink, 1, DRAG_SCALE_MS);
	/* A drag is not a click. */
	state.pressed = NULL;
	state.pressed_valid = false;
	state.selected = NULL;
	schedule();
}

static void
drop(double x, double y)
{
	struct rect r;
	double alpha;
	drag_state(progress_value(), pos_value(), &r, &alpha);
	state.drag.from = r;
	state.drag.from_alpha = alpha;
	state.drag.dragging = false;
	state.drag.returning = true;

	int card = card_at(x, y);
	struct view *view = state.drag.view;
	struct workspace *ws = card >= 0 ? workspace_at(card) : NULL;
	if (ws && view->workspace != ws) {
		/* Geometry is untouched: same position on the other desktop.
		 * The whole transient group moves, as it was dragged together. */
		struct view *v;
		wl_list_for_each(v, &server.views, link) {
			if (v == view || root_of(v) == view) {
				view_move_to_workspace(v, ws);
			}
		}
		refresh(false);
		layout();
	}
	anim_set(&state.drag_return, 0);
	anim_start(&state.drag_return, 1, DURATION_MS);
	if (!state.drag_return.running) {
		end_drag();
	}
	schedule();
}

static void
pointer_moved(double x, double y)
{
	if (state.drag.armed && hypot(x - state.drag.press_x, y - state.drag.press_y)
			>= DND_THRESHOLD) {
		start_drag();
	}
	if (state.drag.dragging) {
		state.drag.pointer_x = x;
		state.drag.pointer_y = y;
		go_live();
		schedule();
	} else if (!drag_shown()) {
		/* The button sticks out of the window: over it, the window stays
		 * selected. */
		bool on_close = state.close_view && rect_contains(state.close_box, x, y);
		if (on_close != state.close_hovered) {
			state.close_hovered = on_close;
			schedule();
		}
		set_selected(on_close ? state.close_view : view_at(x, y));
	}
}

bool
overview_pointer_motion(double lx, double ly)
{
	if (!state.active) {
		return false;
	}
	if (!state.target_open || state.gesture.active) {
		return true;
	}
	double x, y;
	bool inside = to_local(lx, ly, &x, &y);
	if (!inside && !state.drag.dragging) {
		set_selected(NULL);
		return true;
	}
	pointer_moved(x, y);
	return true;
}

static void
process_button(uint32_t button, bool pressed, double x, double y, bool inside)
{
	/* Close button: closes its window on release over it, nothing else. */
	bool on_close = inside && state.close_view && rect_contains(state.close_box, x, y);
	if (button == BTN_LEFT && pressed && on_close && !drag_shown()) {
		state.close_pressed = state.close_view;
		state.pressed_valid = false;
		return;
	}
	if (button == BTN_LEFT && !pressed && state.close_pressed) {
		struct view *view = state.close_pressed;
		state.close_pressed = NULL;
		if (on_close && state.close_view == view) {
			view_close(view);
		}
		return;
	}

	struct view *view = inside ? view_at(x, y) : NULL;
	int card = inside ? card_at(x, y) : -1;
	if (pressed) {
		state.pressed = view;
		state.pressed_card = card;
		state.pressed_valid = true;
		if (button == BTN_LEFT && view && !drag_shown()) {
			state.drag.view = view;
			state.drag.armed = true;
			state.drag.press_x = state.drag.pointer_x = x;
			state.drag.press_y = state.drag.pointer_y = y;
		}
		return;
	}
	if (button == BTN_LEFT) {
		if (state.drag.dragging) {
			drop(x, y);
			state.pressed_valid = false;
			return;
		}
		if (state.drag.armed) {
			state.drag.armed = false;
			state.drag.view = NULL;
		}
	}
	/* Act on release, only over what was pressed. */
	bool same = state.pressed_valid && view == state.pressed && card == state.pressed_card;
	state.pressed = NULL;
	state.pressed_valid = false;
	if (!same) {
		return;
	}
	if (button == BTN_LEFT) {
		if (view) {
			close_overview(view, DURATION_MS);
		} else if (card >= 0 && card != current_index()) {
			goto_card(card); /* another desktop: go there, stay open */
		} else {
			close_overview(NULL, DURATION_MS);
		}
	} else if (button == BTN_MIDDLE && view && rc.overview_middle_click_close) {
		view_close(view);
	}
}

bool
overview_pointer_button(uint32_t button, bool pressed, double lx, double ly)
{
	if (!state.active) {
		return false;
	}
	if (!state.target_open || state.gesture.active) {
		return true;
	}
	double x, y;
	bool inside = to_local(lx, ly, &x, &y);
	if (!inside && pressed && !state.drag.dragging) {
		/* Press on another output dismisses without activation. */
		close_overview(NULL, DURATION_MS);
		return true;
	}
	process_button(button, pressed, x, y, inside);
	return true;
}

bool
overview_pointer_axis(bool horizontal, double delta_discrete)
{
	(void)horizontal;
	if (!state.active) {
		return false;
	}
	if (!state.target_open || state.gesture.active || drag_shown() || delta_discrete == 0) {
		return true;
	}
	int target = (int)lround(state.pos.to) + (delta_discrete > 0 ? 1 : -1);
	if (target >= 0 && target < state.nr_cards) {
		goto_card(target);
	}
	return true;
}

bool
overview_touch_down(int32_t id, double lx, double ly)
{
	if (!state.active) {
		return false;
	}
	if (state.touch_down || !state.target_open || state.gesture.active) {
		return true;
	}
	double x, y;
	bool inside = to_local(lx, ly, &x, &y);
	state.touch_down = true;
	state.touch_id = id;
	state.touch_x = x;
	state.touch_y = y;
	if (!inside) {
		close_overview(NULL, DURATION_MS);
		return true;
	}
	set_selected(view_at(x, y));
	process_button(BTN_LEFT, true, x, y, true);
	return true;
}

bool
overview_touch_motion(int32_t id, double lx, double ly)
{
	if (!state.active) {
		return false;
	}
	if (!state.touch_down || id != state.touch_id || !state.target_open) {
		return true;
	}
	double x, y;
	to_local(lx, ly, &x, &y);
	state.touch_x = x;
	state.touch_y = y;
	pointer_moved(x, y);
	return true;
}

bool
overview_touch_up(int32_t id)
{
	if (!state.active) {
		return false;
	}
	if (!state.touch_down || id != state.touch_id) {
		return true;
	}
	state.touch_down = false;
	state.touch_id = -1;
	if (!state.target_open) {
		return true;
	}
	double x = state.touch_x, y = state.touch_y;
	process_button(BTN_LEFT, false, x, y, rect_contains(full_rect(), x, y));
	return true;
}

void
overview_touch_cancel(void)
{
	state.touch_down = false;
	state.touch_id = -1;
	state.pressed = NULL;
	state.pressed_valid = false;
	if (state.drag.dragging || state.drag.armed) {
		if (state.drag.dragging) {
			/* Return the window to its slot; nothing changes. */
			struct rect r;
			double alpha;
			drag_state(progress_value(), pos_value(), &r, &alpha);
			state.drag.from = r;
			state.drag.from_alpha = alpha;
			state.drag.dragging = false;
			state.drag.returning = true;
			anim_set(&state.drag_return, 0);
			anim_start(&state.drag_return, 1, DURATION_MS);
			if (!state.drag_return.running) {
				end_drag();
			}
		} else {
			end_drag();
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Keyboard                                                                */
/* ---------------------------------------------------------------------- */

static void
move_selection(int dx, int dy)
{
	struct workspace *cur = server.workspaces.current;
	struct item *item, *selected = NULL;
	int count = 0;
	wl_list_for_each(item, &state.items, link) {
		if (!item->root && item->workspace == cur) {
			count++;
			if (item->view == state.selected) {
				selected = item;
			}
		}
	}
	if (!count) {
		if (dx) {
			int target = (int)lround(state.pos.to) + dx;
			if (target >= 0 && target < state.nr_cards) {
				goto_card(target);
			}
		}
		return;
	}
	if (!selected) {
		struct view *active = server.active_view ? root_of(server.active_view) : NULL;
		/* Focus is overridden while open; prefer the view that had it. */
		struct item *fallback = NULL;
		wl_list_for_each(item, &state.items, link) {
			if (item->root || item->workspace != cur) {
				continue;
			}
			if (!fallback || item->view->creation_id < fallback->view->creation_id) {
				fallback = item;
			}
			if (item->view == active) {
				selected = item;
			}
		}
		set_selected((selected ? selected : fallback)->view);
		return;
	}
	double fx = selected->target.x + selected->target.width / 2;
	double fy = selected->target.y + selected->target.height / 2;
	struct item *best = NULL;
	double best_score = 1e18;
	wl_list_for_each(item, &state.items, link) {
		if (item->root || item->workspace != cur || item == selected) {
			continue;
		}
		double cx = item->target.x + item->target.width / 2;
		double cy = item->target.y + item->target.height / 2;
		double along = dx ? (cx - fx) * dx : (cy - fy) * dy;
		double across = dx ? fabs(cy - fy) : fabs(cx - fx);
		if (along <= 1.0) {
			continue;
		}
		double score = along + 2.0 * across;
		if (score < best_score) {
			best_score = score;
			best = item;
		}
	}
	if (best) {
		set_selected(best->view);
	} else if (dx) {
		/* Nothing further this way: neighbouring desktop. */
		int target = (int)lround(state.pos.to) + dx;
		if (target >= 0 && target < state.nr_cards) {
			goto_card(target);
		}
	}
}

bool
overview_key(xkb_keysym_t sym, uint32_t modifiers)
{
	(void)modifiers;
	if (!state.active) {
		return false;
	}
	if (!state.target_open || state.gesture.active) {
		return true;
	}
	if (drag_shown() || state.drag.armed) {
		if (sym == XKB_KEY_Escape) {
			/* Cancel the drag (nothing moves) and dismiss. */
			end_drag();
			state.pressed = NULL;
			state.pressed_valid = false;
			close_overview(NULL, DURATION_MS);
		}
		return true;
	}
	switch (sym) {
	case XKB_KEY_Escape:
		close_overview(NULL, DURATION_MS);
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		close_overview(state.selected, DURATION_MS);
		break;
	case XKB_KEY_Left:
		move_selection(-1, 0);
		break;
	case XKB_KEY_Right:
		move_selection(1, 0);
		break;
	case XKB_KEY_Up:
		move_selection(0, -1);
		break;
	case XKB_KEY_Down:
		move_selection(0, 1);
		break;
	default:
		break;
	}
	return true;
}

/* ---------------------------------------------------------------------- */
/* Gestures                                                                */
/* ---------------------------------------------------------------------- */

bool
overview_gesture_active(void)
{
	return state.active && state.gesture.active;
}

bool
overview_gesture_reachable(bool horizontal, int direction)
{
	if (!horizontal) {
		bool open = state.active && state.target_open;
		return direction > 0 ? !open : open;
	}
	int from = state.active ? (int)lround(state.pos.to) : current_index();
	int target = from + (direction > 0 ? 1 : -1);
	return target >= 0 && target < wl_list_length(&server.workspaces.all);
}

bool
overview_gesture_begin(struct output *output, bool horizontal, int direction)
{
	if (state.gesture.active || direction == 0) {
		return false;
	}
	if (!output) {
		output = output_nearest_to_cursor();
	}
	bool open = state.active && state.target_open;
	if (state.active && output != state.output) {
		return false;
	}
	if (!horizontal) {
		if ((direction > 0) == open) {
			return false;
		}
		if (!state.active && !start(output)) {
			return false;
		}
		if (!open) {
			/* Opening (also from a reversed running close). */
			state.target_open = true;
			state.activate = NULL;
		}
	} else {
		if (!state.active) {
			if (!rc.overview_workspace_swipe || !start(output)) {
				return false;
			}
			state.target_open = false; /* plain desktop swipe */
		}
	}
	/* Take over running animations where they are (absolute progress). */
	state.progress.running = false;
	state.gesture.active = true;
	state.gesture.horizontal = horizontal;
	state.gesture.direction = direction > 0 ? 1 : -1;
	state.gesture.start_p = state.progress.value;
	if (horizontal) {
		int base = (int)lround(state.pos.running ? state.pos.to : state.pos.value);
		state.pos.running = false;
		state.gesture.start_pos = base;
		state.gesture.progress = (state.pos.value - base) * state.gesture.direction;
	} else {
		state.gesture.start_pos = state.pos.value;
		state.gesture.progress = state.gesture.direction > 0
			? state.progress.value : 1.0 - state.progress.value;
	}
	state.selected = NULL;
	end_drag();
	schedule();
	return true;
}

double
overview_gesture_progress(void)
{
	return state.gesture.active ? state.gesture.progress : 0.0;
}

void
overview_gesture_update(double progress)
{
	if (!overview_gesture_active() || !isfinite(progress)) {
		return;
	}
	progress = clampd(progress, -0.25, 1.25);
	state.gesture.progress = progress;
	if (state.gesture.horizontal) {
		anim_set(&state.pos, state.gesture.start_pos + state.gesture.direction * progress);
	} else {
		anim_set(&state.progress, state.gesture.direction > 0 ? progress : 1.0 - progress);
	}
	schedule();
}

void
overview_gesture_end(bool complete, uint32_t duration_ms)
{
	if (!overview_gesture_active()) {
		return;
	}
	double duration = fmin(duration_ms, MAX_GESTURE_MS);
	state.gesture.active = false;
	if (state.gesture.horizontal) {
		int start_index = (int)lround(state.gesture.start_pos);
		int target = start_index + state.gesture.direction;
		if (!complete || target < 0 || target >= state.nr_cards) {
			target = start_index;
		}
		struct workspace *ws = workspace_at(target);
		if (ws && ws != server.workspaces.current) {
			workspaces_switch_to(ws, /*update_focus*/ false);
		}
		anim_start_curve(&state.pos, target, duration, true);
	} else {
		bool open = state.gesture.direction > 0 ? complete : !complete;
		state.target_open = open;
		if (!open) {
			state.activate = NULL;
		}
		anim_start_curve(&state.progress, open ? 1.0 : 0.0, duration, true);
	}
	schedule();
	/* Immediate settle (no animation): finish synchronously. */
	if (!state.target_open && !animating()) {
		finalize(true);
	}
}
