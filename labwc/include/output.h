/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_OUTPUT_H
#define LABWC_OUTPUT_H

#include <wlr/types/wlr_output.h>
#include "common/edge.h"
#include <wlr/types/wlr_scene.h>
#include "common/repaint.h"
#include "common/repaint-budget.h"
#include "common/repaint-diagnostics.h"

#define LAB_NR_LAYERS (4)

struct output {
	struct wl_list link; /* server.outputs */
	struct wlr_output *wlr_output;
	struct wlr_output_state pending;
	struct wlr_scene_output *scene_output;
	struct wlr_scene_tree *layer_tree[LAB_NR_LAYERS];
	struct wlr_scene_tree *layer_popup_tree;
	struct wlr_scene_tree *cycle_osd_tree;
	struct wlr_scene_tree *session_lock_tree;
	struct wlr_scene_buffer *workspace_osd;

	/* In output-relative scene coordinates */
	struct wlr_box usable_area;

	struct wl_list regions;  /* struct region.link */

	struct wl_listener destroy;
	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener repaint_present;
	struct wl_listener repaint_commit;
	struct wl_event_source *repaint_timer;
	struct wl_event_source *repaint_callback_timer;
	struct repaint repaint;
	struct repaint_diagnostics repaint_diag;
	/* Render latency for the automatic compositor budget (and the trace) */
	struct repaint_estimator repaint_auto;
	struct wlr_scene_timer render_timer;
	bool render_timer_pending; /* a timed composite awaits its presentation */
	bool render_timer_unsupported; /* renderer without timer queries */
	int64_t composite_wall_ns; /* CPU path of that composite */

	/*
	 * Adaptive sync allowed here, by <core><adaptiveSync> or output
	 * management; with "fullscreen" it is enabled only while the focused
	 * window on the output is fullscreen (vrr_fullscreen).
	 */
	bool vrr_allowed;
	bool vrr_fullscreen;

	/*
	 * Panels (the top layer) were brought up over a fullscreen window,
	 * e.g. by opening the start menu. They stay up until a fullscreen
	 * window here is activated again, like on Windows.
	 */
	bool top_layer_revealed;

	/*
	 * Unique power-of-two ID used in bitsets such as view->outputs.
	 * (This assumes there are never more than 64 outputs connected
	 * at once; wlr_scene_output has a similar limitation.)
	 *
	 * There's currently no attempt to maintain the same ID if the
	 * same physical output is disconnected and reconnected.
	 * However, IDs do get reused eventually if enough outputs are
	 * disconnected and connected again.
	 */
	uint64_t id_bit;
};

#undef LAB_NR_LAYERS

void output_init(void);
void output_finish(void);
void output_repaint_invalidate(struct output *output);
void output_repaint_report(struct output *output);
struct output *output_from_wlr_output(struct wlr_output *wlr_output);
struct output *output_from_name(const char *name);
struct output *output_nearest_to(double lx, double ly);
struct output *output_nearest_to_cursor(void);

/**
 * output_get_adjacent() - get next output, in a given direction,
 * from a given output
 *
 * @output: reference output
 * @edge: direction in which to look for the nearest output
 * @wrap: if true, wrap around at layout edge
 *
 * Note: if output is NULL, the output nearest the cursor will be used as the
 * reference instead.
 */
struct output *output_get_adjacent(struct output *output,
	enum lab_edge edge, bool wrap);

bool output_is_usable(struct output *output);
void output_update_usable_area(struct output *output);
void output_update_all_usable_areas(bool layout_changed);
bool output_get_tearing_allowance(struct output *output);
struct wlr_box output_usable_area_in_layout_coords(struct output *output);
void handle_output_power_manager_set_mode(struct wl_listener *listener,
	void *data);
void output_enable_adaptive_sync(struct output *output, bool enabled);
/* Allow adaptive sync on @output (if supported) and stage what it should use */
void output_allow_adaptive_sync(struct output *output, bool allowed);
void output_enable_hdr(struct output *output, struct wlr_output_state *os,
	bool enabled, bool silent);
void output_state_setup_hdr(struct output *output, bool silent);

/**
 * Notifies whether a fullscreen view is displayed on the given output.
 * Depending on user config, this may enable/disable adaptive sync.
 *
 * Does nothing if output is NULL or disabled.
 */
void output_set_has_fullscreen_view(struct output *output,
	bool has_fullscreen_view);
/* Apply a changed <core><adaptiveSync> mode to every output. */
void output_reconfigure_adaptive_sync(void);

/* Effective compositor render budget of @output in ns (0: immediate) */
int64_t output_repaint_budget_ns(struct output *output);

#endif // LABWC_OUTPUT_H
