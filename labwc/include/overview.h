/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_OVERVIEW_H
#define LABWC_OVERVIEW_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

struct output;
struct view;
struct workspace;

/*
 * Compositor-side window overview (fork patch 0011).
 *
 * Desktops in labwc are global: one workspace spans every output. The
 * overview is shown on one output at a time and lays out the views whose
 * output is that output. Switching desktop from the overview switches the
 * global desktop (all outputs), exactly like workspaces_switch_to().
 *
 * Views are never moved, resized or reconfigured by the overview. Each
 * shown view is represented by a scaled snapshot proxy. An opaque stage
 * covers live scene trees without changing their render-suppression state;
 * LAB_INPUT_STATE_OVERVIEW grabs input. Removing the stage reveals the
 * unchanged live windows on exit.
 *
 * All entry points are safe to call when the overview is inactive; input
 * callbacks then return false / do nothing.
 */

/* --- lifecycle ----------------------------------------------------- */

/* Open on @output (NULL: output under the cursor) or close if open.
 * Returns true if the request was accepted (state changes or a close
 * started), false if refused. */
bool overview_toggle(struct output *output);
/* Runtime support: renderer can produce SDR snapshots for at least one
 * usable output. Independent of rc.overview_enabled (policy). */
bool overview_available(void);
/* Open with animation if allowed. Returns false if refused (disabled in
 * rc.xml, session locked, no usable output, input busy). */
bool overview_open(struct output *output);
/* Animated close; focus/stacking restored, selected view (if any) is
 * NOT activated. Use overview_activate_selection() to activate. */
void overview_close(void);
/* Immediate teardown without animation (session lock, output loss,
 * reconfigure, server shutdown). Idempotent. */
void overview_cancel(void);
bool overview_active(void);
/*
 * How far the overview on @output has opened (0..1), for fading in panels a
 * fullscreen view hides; negative when no overview is shown there.
 */
float overview_top_layer_reveal(struct output *output);
/* Active and meant to stay open (false while closing / plain desktop swipe). */
bool overview_target_open(void);
/* Output currently showing the overview, or NULL. */
struct output *overview_output(void);

/* Hooks called from core (view/output/workspace/session code). */
void overview_view_mapped(struct view *view);
void overview_view_unmapped(struct view *view);   /* also on destroy */
void overview_view_changed(struct view *view);    /* geometry/title/min/ws/output */
void overview_output_changed(struct output *output); /* usable area, scale, mode */
void overview_output_destroyed(struct output *output);
void overview_workspace_switched(void);
void overview_reconfigure(void);
void overview_finish(void); /* server shutdown */

/* --- input (call only while server.input_mode == LAB_INPUT_STATE_OVERVIEW)
 * Coordinates are layout coordinates. Return true when consumed (always
 * true while active: nothing leaks to clients). */
bool overview_pointer_motion(double lx, double ly);
bool overview_pointer_button(uint32_t button, bool pressed, double lx, double ly);
/* Scroll: discrete steps (sign of delta) switch desktop cards. */
bool overview_pointer_axis(bool horizontal, double delta_discrete);
/* Key press only (releases ignored). Arrows select nearest window,
 * Return/KP_Enter/space activate, Escape closes, Left/Right with no
 * window in that direction move to the neighbouring desktop card. */
bool overview_key(xkb_keysym_t sym, uint32_t modifiers);
/* Touch: down/up on same target behaves like a left click; motion past
 * the DND threshold drags. Only the first touch point is tracked. */
bool overview_touch_down(int32_t id, double lx, double ly);
bool overview_touch_motion(int32_t id, double lx, double ly);
bool overview_touch_up(int32_t id);
void overview_touch_cancel(void);

/* --- interactive gesture (tracker math owned by input/gestures.c) ----
 * begin: @horizontal false: direction +1 opens (only when closed),
 * -1 closes (only when open). @horizontal true: direction +1 next
 * desktop, -1 previous; when open the card row slides, when closed the
 * global desktop switches on completion (no live slide outside the
 * overview; requires rc.overview_workspace_swipe). @output NULL means
 * the cursor output. On success the overview owns modal focus
 * (seat_focus_override_begin with LAB_INPUT_STATE_OVERVIEW) for the
 * whole sequence, including a cancelled open.
 *
 * Progress is absolute in the gesture direction: vertical +1 uses the
 * open fraction p, vertical -1 uses 1-p; horizontal uses the card offset
 * from the base desktop times direction. begin takes over a running
 * animation, so overview_gesture_progress() right after begin returns the
 * current (possibly non-zero) value. The tracker may overshoot; the
 * overview clamps to [-0.25, 1.25].
 * end(complete=false) restores the starting state exactly. duration_ms
 * is clamped to 0..400; 0, or animations disabled, settles immediately.
 */
bool overview_gesture_reachable(bool horizontal, int direction);
bool overview_gesture_begin(struct output *output, bool horizontal, int direction);
double overview_gesture_progress(void);
void overview_gesture_update(double progress);
void overview_gesture_end(bool complete, uint32_t duration_ms);
/* true when a gesture sequence started by overview_gesture_begin runs */
bool overview_gesture_active(void);

/* Session not locked, no keyboard-grabbing layer/inhibitor, input mode
 * passthrough or overview, rc.overview_enabled. */
bool overview_input_allowed(void);

/* --- testing ------------------------------------------------------- */

/* Gesture release curve 1-(1-t)^3 (slope 3 at t=0), clamped to [0,1]. */
double overview_ease_out_cubic(double t);

/* Pure layout of @count windows of given sizes into @area (Wayfire
 * layout_workspace port). Writes scale and position per window into
 * out_x/out_y/out_scale. Exposed for unit tests. */
struct overview_layout_input {
	double width, height;
};
struct overview_layout_slot {
	double x, y, scale;
};
void overview_layout(const struct overview_layout_input *windows, int count,
	double area_x, double area_y, double area_width, double area_height,
	double spacing, double max_scale, struct overview_layout_slot *out);

#endif /* LABWC_OVERVIEW_H */
