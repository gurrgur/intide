/* SPDX-License-Identifier: GPL-2.0-only
 * Optional fake-wlroots dispatch harness. Includes the real production handlers;
 * only compositor/Wayland sends are replaced. No production test hooks or IPC.
 */
#ifndef OVERVIEW_GESTURES_SOURCE
#define OVERVIEW_GESTURES_SOURCE "../../labwc/src/input/gestures.c"
#endif
#include OVERVIEW_GESTURES_SOURCE

struct server server;
struct rcxml rc;
static bool allowed = true, modal, interactive, reachable = true;
static unsigned begins, updates, ends, cancels, core_updates;
static double core_progress;
static struct wlr_surface *sent_surface;

void idle_manager_notify_activity(struct wlr_seat *seat) { (void)seat; }
void cursor_set_visible(struct seat *seat, bool visible) { (void)seat; (void)visible; }
bool overview_input_allowed(void) { return allowed; }
bool overview_active(void) { return modal; }
bool overview_gesture_active(void) { return interactive; }
bool overview_gesture_reachable(bool horizontal, int direction)
{ return horizontal ? reachable : ((direction > 0) != modal); }
double overview_gesture_progress(void) { return 0; }
bool overview_gesture_begin(struct output *output, bool horizontal, int direction)
{
	(void)output; (void)horizontal; (void)direction;
	if (!allowed) { return false; }
	gestures_cancel_for_overview(&server.seat);
	server.input_mode = LAB_INPUT_STATE_OVERVIEW;
	server.seat.wlr_seat->pointer_state.focused_surface = NULL;
	interactive = true;
	return true;
}
void overview_gesture_update(double progress) { ++core_updates; core_progress = progress; }
void overview_gesture_end(bool complete, uint32_t duration)
{ (void)complete; assert(duration <= 400); interactive = false; }

struct wlr_pointer_gestures_v1 *wlr_pointer_gestures_v1_create(struct wl_display *display)
{ (void)display; return NULL; }
void wlr_pointer_gestures_v1_send_swipe_begin_for_surface(
	struct wlr_pointer_gestures_v1 *g, struct wlr_seat *seat,
	struct wlr_surface *surface, uint32_t time, uint32_t fingers)
{ (void)g; (void)seat; (void)time; (void)fingers; ++begins; sent_surface = surface; }
void wlr_pointer_gestures_v1_send_swipe_update_for_surface(
	struct wlr_pointer_gestures_v1 *g, struct wlr_seat *seat,
	struct wlr_surface *surface, uint32_t time, double dx, double dy)
{ (void)g; (void)seat; (void)time; (void)dx; (void)dy; ++updates; assert(surface == sent_surface); }
void wlr_pointer_gestures_v1_send_swipe_end_for_surface(
	struct wlr_pointer_gestures_v1 *g, struct wlr_seat *seat,
	struct wlr_surface *surface, uint32_t time, bool cancelled)
{ (void)g; (void)seat; (void)time; ++ends; cancels += cancelled; assert(surface == sent_surface); }
#define UNUSED_GESTURE_BEGIN(name) \
void wlr_pointer_gestures_v1_send_##name##_begin(struct wlr_pointer_gestures_v1 *g, \
	struct wlr_seat *s, uint32_t t, uint32_t f) \
{ (void)g; (void)s; (void)t; (void)f; }
#define UNUSED_GESTURE_END(name) \
void wlr_pointer_gestures_v1_send_##name##_end(struct wlr_pointer_gestures_v1 *g, \
	struct wlr_seat *s, uint32_t t, bool c) \
{ (void)g; (void)s; (void)t; (void)c; }
UNUSED_GESTURE_BEGIN(pinch)
UNUSED_GESTURE_BEGIN(hold)
UNUSED_GESTURE_END(pinch)
UNUSED_GESTURE_END(hold)
void wlr_pointer_gestures_v1_send_pinch_update(struct wlr_pointer_gestures_v1 *g,
	struct wlr_seat *s, uint32_t t, double dx, double dy, double scale, double rotation)
{ (void)g; (void)s; (void)t; (void)dx; (void)dy; (void)scale; (void)rotation; }

static void fake_begin(unsigned fingers)
{
	struct wlr_pointer_swipe_begin_event ev = {.time_msec = 10, .fingers = fingers};
	handle_swipe_begin(&server.seat.swipe_begin, &ev);
}
static void fake_motion(uint32_t time, double dx, double dy)
{
	struct wlr_pointer_swipe_update_event ev = {.time_msec = time, .dx = dx, .dy = dy};
	handle_swipe_update(&server.seat.swipe_update, &ev);
}
static void fake_end(bool cancelled)
{
	struct wlr_pointer_swipe_end_event ev = {.time_msec = 100, .cancelled = cancelled};
	handle_swipe_end(&server.seat.swipe_end, &ev);
}
static void test_dispatch(void)
{
	struct wlr_seat seat = {0};
	struct wlr_surface first = {0}, second = {0};
	wl_signal_init(&first.events.destroy);
	wl_signal_init(&second.events.destroy);
	server.seat.wlr_seat = &seat;
	seat.pointer_state.focused_surface = &first;
	rc.overview_fingers = 3;
	rc.overview_workspace_swipe = true;
	/* Nonmatching fingers: all updates/end unchanged, original focus pinned. */
	fake_begin(2);
	seat.pointer_state.focused_surface = &second;
	fake_motion(20, 0, -400);
	fake_end(false);
	assert(begins == 1 && updates == 1 && ends == 1 && cancels == 0);
	assert(!interactive && core_updates == 0);
	/* Matching but wrong direction remains a client sequence. */
	fake_begin(3);
	fake_motion(20, 0, 100);
	fake_end(false);
	assert(updates == 2 && ends == 2 && cancels == 0);
	/* Forward until claimed, cancel exactly once to BEGIN's client. */
	fake_begin(3);
	seat.pointer_state.focused_surface = &first;
	fake_motion(20, 0, -8);
	assert(updates == 3 && cancels == 0);
	fake_motion(30, 0, -38);
	assert(cancels == 1 && ends == 3 && interactive);
	near(core_progress, .1);
	fake_motion(40, -1000, -30);
	near(core_progress, .2);
	assert(updates == 3); /* no claimed delta forwarded */
	fake_end(true);
	assert(!interactive && ends == 3);
	/* No re-forwarding after lock abort or a modal close mid-sequence. */
	server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
	seat.pointer_state.focused_surface = &first;
	fake_begin(3);
	fake_motion(20, -80, 0);
	assert(interactive && swipe.horizontal);
	allowed = false;
	fake_motion(30, -80, 0);
	assert(!interactive);
	fake_end(false);
	assert(ends == 4 && cancels == 2 && updates == 3);
	/* Modal begin with wrong fingers never forwards orphan end after close. */
	allowed = true;
	modal = true;
	server.input_mode = LAB_INPUT_STATE_OVERVIEW;
	fake_begin(2);
	server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
	modal = false;
	fake_motion(20, 1, 1);
	fake_end(false);
	assert(begins == 4 && ends == 4);
	/* Destruction drops pinned target, never redirects end to another client. */
	seat.pointer_state.focused_surface = &first;
	fake_begin(2);
	wl_signal_emit_mutable(&first.events.destroy, &first);
	seat.pointer_state.focused_surface = &second;
	fake_motion(20, 1, 1);
	fake_end(false);
	assert(ends == 4 && updates == 3);
	/* Session lock between begin and decision cancels the old client,
	 * never sends that client's input to the lock surface or vice versa. */
	struct session_lock_manager lock = {0};
	server.session_lock_manager = &lock;
	seat.pointer_state.focused_surface = &first;
	unsigned old_updates = updates, old_ends = ends;
	fake_begin(2);
	lock.locked = true;
	seat.pointer_state.focused_surface = &second;
	fake_motion(20, 1, 1);
	fake_end(false);
	assert(updates == old_updates && ends == old_ends + 1);
	server.session_lock_manager = NULL;
	puts("overview wlroots event dispatch: OK");
}
