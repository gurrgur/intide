/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef OVERVIEW_TOUCH_SOURCE
#define OVERVIEW_TOUCH_SOURCE "../../labwc/src/input/touch.c"
#endif
#include OVERVIEW_TOUCH_SOURCE
static unsigned touch_downs, touch_moves, touch_ups, touch_cancels;
static unsigned client_touch_events, client_touch_cancels;
static struct wlr_touch_point fake_touch_point;

void *xzalloc(size_t size) { void *p = calloc(1, size); assert(p); return p; }
bool overview_touch_down(int32_t id, double x, double y)
{ (void)id; (void)x; (void)y; ++touch_downs; return true; }
bool overview_touch_motion(int32_t id, double x, double y)
{ (void)id; (void)x; (void)y; ++touch_moves; return true; }
bool overview_touch_up(int32_t id) { (void)id; ++touch_ups; return true; }
void overview_touch_cancel(void) { ++touch_cancels; }
void wlr_cursor_absolute_to_layout_coords(struct wlr_cursor *c,
	struct wlr_input_device *d, double x, double y, double *lx, double *ly)
{ (void)c; (void)d; *lx = x * 100; *ly = y * 100; }
struct wlr_touch_point *wlr_seat_touch_get_point(struct wlr_seat *seat, int32_t id)
{ (void)seat; return id == fake_touch_point.touch_id && fake_touch_point.client ? &fake_touch_point : NULL; }
void wlr_seat_touch_notify_cancel(struct wlr_seat *seat, struct wlr_seat_client *client)
{ (void)seat; assert(client == fake_touch_point.client); fake_touch_point.client = NULL; ++client_touch_cancels; }
uint32_t wlr_seat_touch_notify_down(struct wlr_seat *s, struct wlr_surface *surface,
	uint32_t time, int32_t id, double x, double y)
{ (void)s; (void)surface; (void)time; (void)id; (void)x; (void)y; ++client_touch_events; return 0; }
void wlr_seat_touch_notify_motion(struct wlr_seat *s, uint32_t t, int32_t id, double x, double y)
{ (void)s; (void)t; (void)id; (void)x; (void)y; ++client_touch_events; }
uint32_t wlr_seat_touch_notify_up(struct wlr_seat *s, uint32_t t, int32_t id)
{ (void)s; (void)t; (void)id; ++client_touch_events; return 0; }
void wlr_seat_touch_notify_frame(struct wlr_seat *s) { (void)s; ++client_touch_events; }
struct touch_config_entry *touch_find_config_for_device(char *name) { (void)name; return NULL; }
struct wlr_surface *lab_wlr_surface_from_node(struct wlr_scene_node *node) { (void)node; return NULL; }
struct view *view_from_wlr_surface(struct wlr_surface *surface) { (void)surface; return NULL; }
void seat_pointer_end_grab(struct seat *seat, struct wlr_surface *surface) { (void)seat; (void)surface; }
void actions_run(struct view *view, struct wl_list *actions, struct cursor_context *ctx)
{ (void)view; (void)actions; (void)ctx; assert(!"modal touch ran an action"); }
void ssd_update_hovered_button(struct wlr_scene_node *button) { (void)button; }
void cursor_pointer_displace(struct seat *seat) { (void)seat; }
void cursor_emulate_move_absolute(struct seat *seat, struct wlr_input_device *d,
	double x, double y, uint32_t t)
{ (void)seat; (void)d; (void)x; (void)y; (void)t; ++client_touch_events; }
void cursor_emulate_button(struct seat *seat, uint32_t b, enum wl_pointer_button_state state, uint32_t t)
{ (void)seat; (void)b; (void)state; (void)t; ++client_touch_events; }

struct wlr_scene_node *wlr_scene_node_at(struct wlr_scene_node *node,
	double x, double y, double *sx, double *sy)
{ (void)node; (void)x; (void)y; (void)sx; (void)sy; assert(!"modal touch hit client scene"); return NULL; }
bool wlr_surface_accepts_touch(struct wlr_surface *surface, struct wlr_seat *seat)
{ (void)surface; (void)seat; return true; }
void wlr_cursor_warp_absolute(struct wlr_cursor *cursor, struct wlr_input_device *device, double x, double y)
{ (void)cursor; (void)device; (void)x; (void)y; ++client_touch_events; }
void wlr_seat_pointer_notify_clear_focus(struct wlr_seat *seat) { (void)seat; }
void osk_control_press(struct wlr_surface *s, double x, double y) { (void)s; (void)x; (void)y; }

static void test_touch_dispatch(void)
{
	struct wlr_seat seat = {0};
	struct wlr_touch touch = {0};
	struct wlr_seat_client client = {0};
	server.seat.wlr_seat = &seat;
	wl_list_init(&server.seat.touch_points);
	wl_list_init(&rc.mousebinds);
	server.input_mode = LAB_INPUT_STATE_OVERVIEW;
	struct wlr_touch_down_event down = {.touch = &touch, .touch_id = 1};
	struct wlr_touch_motion_event motion = {.touch = &touch, .touch_id = 1, .x = .5};
	struct wlr_touch_up_event up = {.touch = &touch, .touch_id = 1};
	struct wlr_touch_cancel_event cancel = {.touch = &touch, .touch_id = 2};
	handle_touch_down(&server.seat.touch_down, &down);
	handle_touch_motion(&server.seat.touch_motion, &motion);
	handle_touch_frame(&server.seat.touch_frame, NULL);
	assert(touch_downs == 1 && touch_moves == 1 && !client_touch_events);
	/* Closing while the finger is down still consumes its up. */
	server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
	handle_touch_up(&server.seat.touch_up, &up);
	assert(touch_ups == 1 && !client_touch_events);
	server.input_mode = LAB_INPUT_STATE_OVERVIEW;
	down.touch_id = 2;
	handle_touch_down(&server.seat.touch_down, &down);
	handle_touch_cancel(&touch_cancel, &cancel);
	assert(touch_cancels == 1 && !client_touch_events);
	assert(wl_list_empty(&server.seat.touch_points));
	/* Existing client touch is cancelled on modal entry. Its later motion/up
	 * must not become an emulated click, even after overview closes. */
	struct touch_point *old = xzalloc(sizeof(*old));
	old->touch_id = 3;
	old->surface = (struct wlr_surface *)&touch; /* never dereferenced */
	wl_list_insert(&server.seat.touch_points, &old->link);
	fake_touch_point.touch_id = 3;
	fake_touch_point.client = &client;
	touch_cancel_for_overview(&server.seat);
	assert(client_touch_cancels == 1 && old->suppressed);
	motion.touch_id = 3;
	handle_touch_motion(&server.seat.touch_motion, &motion);
	server.input_mode = LAB_INPUT_STATE_PASSTHROUGH;
	up.touch_id = 3;
	handle_touch_up(&server.seat.touch_up, &up);
	assert(!client_touch_events && wl_list_empty(&server.seat.touch_points));
	puts("overview touch event dispatch: OK");
}
