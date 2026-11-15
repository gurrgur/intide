// SPDX-License-Identifier: GPL-2.0-only
#include "input/gestures.h"
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include "common/macros.h"
#include "labwc.h"
#include "idle.h"
#include "config/rcxml.h"
#include "overview.h"
#include "session-lock.h"
#include "input/overview-gesture.h"

/* labwc has one seat. Sequence ownership survives modal close/lock. */
static struct overview_gesture_tracker swipe;
static bool swipe_forwarded, pinch_forwarded, hold_forwarded;
static uint32_t gesture_time;
static bool swipe_began_locked;

static bool
session_locked(void)
{
	return server.session_lock_manager && server.session_lock_manager->locked;
}
static struct wlr_surface *swipe_surface;
static struct wl_listener swipe_surface_destroy;

static void
clear_swipe_surface(void)
{
	if (swipe_surface) {
		wl_list_remove(&swipe_surface_destroy.link);
		swipe_surface = NULL;
	}
}

static void
handle_swipe_surface_destroy(struct wl_listener *listener, void *data)
{
	/* Resource destruction also terminates the client's sequence. */
	clear_swipe_surface();
	swipe_forwarded = false;
}

void
gestures_cancel_for_overview(struct seat *seat)
{
	/* Must precede clearing pointer focus: wlroots sends to that client. */
	if (swipe_forwarded) {
		wlr_pointer_gestures_v1_send_swipe_end_for_surface(seat->pointer_gestures,
			seat->wlr_seat, swipe_surface, gesture_time, true);
		swipe_forwarded = false;
	}
	if (pinch_forwarded) {
		wlr_pointer_gestures_v1_send_pinch_end(seat->pointer_gestures,
			seat->wlr_seat, gesture_time, true);
		pinch_forwarded = false;
	}
	if (hold_forwarded) {
		wlr_pointer_gestures_v1_send_hold_end(seat->pointer_gestures,
			seat->wlr_seat, gesture_time, true);
		hold_forwarded = false;
	}
}

static void
handle_pinch_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_begin);
	struct wlr_pointer_pinch_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	pinch_forwarded = server.input_mode != LAB_INPUT_STATE_OVERVIEW;
	if (!pinch_forwarded) {
		return;
	}
	wlr_pointer_gestures_v1_send_pinch_begin(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->fingers);
}

static void
handle_pinch_update(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_update);
	struct wlr_pointer_pinch_update_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	if (!pinch_forwarded) {
		return;
	}
	wlr_pointer_gestures_v1_send_pinch_update(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->dx, event->dy,
		event->scale, event->rotation);
}

static void
handle_pinch_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_end);
	struct wlr_pointer_pinch_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	if (pinch_forwarded) {
		wlr_pointer_gestures_v1_send_pinch_end(seat->pointer_gestures,
			seat->wlr_seat, event->time_msec, event->cancelled);
	}
	pinch_forwarded = false;
}

static void
handle_swipe_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_begin);
	struct wlr_pointer_swipe_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	swipe_began_locked = session_locked();
	if (swipe.claimed && overview_gesture_active()) {
		overview_gesture_end(false, 0);
	}
	if (swipe_forwarded) {
		wlr_pointer_gestures_v1_send_swipe_end_for_surface(seat->pointer_gestures,
			seat->wlr_seat, swipe_surface, gesture_time, true);
	}
	clear_swipe_surface();
	memset(&swipe, 0, sizeof(swipe));
	if (overview_input_allowed() && event->fingers == (uint32_t)rc.overview_fingers) {
		overview_gesture_start(&swipe, overview_active(), rc.overview_invert);
	}
	swipe_forwarded = server.input_mode != LAB_INPUT_STATE_OVERVIEW;
	if (swipe_forwarded) {
		swipe_surface = seat->wlr_seat->pointer_state.focused_surface;
		if (swipe_surface) {
			swipe_surface_destroy.notify = handle_swipe_surface_destroy;
			wl_signal_add(&swipe_surface->events.destroy, &swipe_surface_destroy);
		}
		wlr_pointer_gestures_v1_send_swipe_begin_for_surface(seat->pointer_gestures,
			seat->wlr_seat, swipe_surface, event->time_msec, event->fingers);
	}
}

static void
handle_swipe_update(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_update);
	struct wlr_pointer_swipe_update_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	if (swipe_began_locked != session_locked()) {
		if (swipe_forwarded) {
			wlr_pointer_gestures_v1_send_swipe_end_for_surface(seat->pointer_gestures,
				seat->wlr_seat, swipe_surface, event->time_msec, true);
			swipe_forwarded = false;
		}
		swipe.tracking = false;
	}
	if (swipe.claimed && (!overview_input_allowed() || !overview_gesture_active())) {
		overview_gesture_end(false, 0);
		swipe.tracking = false;
		return;
	}
	if (swipe.tracking && !overview_input_allowed()) {
		swipe.tracking = false;
	}
	if (overview_gesture_motion(&swipe, event->time_msec, event->dx, event->dy)) {
		bool reachable = overview_gesture_reachable(swipe.horizontal, swipe.direction);
		/* Core knows the target of an in-flight open/close animation. */
		bool valid = swipe.horizontal ? rc.overview_workspace_swipe : reachable;
		if (valid && overview_gesture_begin(NULL, swipe.horizontal, swipe.direction)) {
			/* seat_focus_override_begin cancelled the forwarded sequence
			 * before dropping pointer focus. */
			swipe_forwarded = false;
			overview_gesture_claim(&swipe, overview_gesture_progress(), reachable);
		} else {
			swipe.tracking = false;
		}
	}
	if (swipe.claimed) {
		if (swipe.tracking) {
			overview_gesture_update(swipe.progress);
		}
		return;
	}
	if (swipe_forwarded) {
		wlr_pointer_gestures_v1_send_swipe_update_for_surface(seat->pointer_gestures,
			seat->wlr_seat, swipe_surface, event->time_msec, event->dx, event->dy);
	}
}

static void
handle_swipe_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_end);
	struct wlr_pointer_swipe_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	if (swipe_began_locked != session_locked()) {
		if (swipe_forwarded) {
			wlr_pointer_gestures_v1_send_swipe_end_for_surface(seat->pointer_gestures,
				seat->wlr_seat, swipe_surface, event->time_msec, true);
			swipe_forwarded = false;
		}
		swipe.tracking = false;
	}
	if (swipe.claimed && swipe.tracking && overview_gesture_active()) {
		unsigned duration;
		bool complete = overview_gesture_release(&swipe, event->time_msec,
			event->cancelled || !overview_input_allowed(), &duration);
		overview_gesture_end(complete, duration);
	} else if (swipe_forwarded) {
		wlr_pointer_gestures_v1_send_swipe_end_for_surface(seat->pointer_gestures,
			seat->wlr_seat, swipe_surface, event->time_msec, event->cancelled);
	}
	memset(&swipe, 0, sizeof(swipe));
	swipe_forwarded = false;
	clear_swipe_surface();
}

static void
handle_hold_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, hold_begin);
	struct wlr_pointer_hold_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	hold_forwarded = server.input_mode != LAB_INPUT_STATE_OVERVIEW;
	if (!hold_forwarded) {
		return;
	}
	wlr_pointer_gestures_v1_send_hold_begin(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->fingers);
}

static void
handle_hold_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, hold_end);
	struct wlr_pointer_hold_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	gesture_time = event->time_msec;
	if (hold_forwarded) {
		wlr_pointer_gestures_v1_send_hold_end(seat->pointer_gestures,
			seat->wlr_seat, event->time_msec, event->cancelled);
	}
	hold_forwarded = false;
}

void
gestures_init(struct seat *seat)
{
	seat->pointer_gestures = wlr_pointer_gestures_v1_create(server.wl_display);

	CONNECT_SIGNAL(seat->cursor, seat, pinch_begin);
	CONNECT_SIGNAL(seat->cursor, seat, pinch_update);
	CONNECT_SIGNAL(seat->cursor, seat, pinch_end);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_begin);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_update);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_end);
	CONNECT_SIGNAL(seat->cursor, seat, hold_begin);
	CONNECT_SIGNAL(seat->cursor, seat, hold_end);
}

void
gestures_finish(struct seat *seat)
{
	clear_swipe_surface();
	memset(&swipe, 0, sizeof(swipe));
	swipe_forwarded = pinch_forwarded = hold_forwarded = false;
	wl_list_remove(&seat->pinch_begin.link);
	wl_list_remove(&seat->pinch_update.link);
	wl_list_remove(&seat->pinch_end.link);
	wl_list_remove(&seat->swipe_begin.link);
	wl_list_remove(&seat->swipe_update.link);
	wl_list_remove(&seat->swipe_end.link);
	wl_list_remove(&seat->hold_begin.link);
	wl_list_remove(&seat->hold_end.link);
}
