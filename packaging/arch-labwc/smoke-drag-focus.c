// Map a window, click its client area with a virtual pointer, request
// xdg_toplevel.move, drag, release. Report wl_keyboard enter/leave per phase.
// Exit 0 if keyboard focus stays on the window during and after the drag.
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell.h"
#include "virtual-pointer.h"
#include "virtual-keyboard.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct zwlr_virtual_pointer_manager_v1 *vpm;
static struct zwp_virtual_keyboard_manager_v1 *vkm;
static struct wl_keyboard *kbd;
static struct wl_pointer *ptr;
static struct xdg_toplevel *tl;
static bool configured, have_focus, moving;
static int enters, leaves, leaves_during_move;
static uint32_t press_serial;

static void reg(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v)
{
	(void)d; (void)v;
	if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
	else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
	else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
	else if (!strcmp(i, "wl_seat") && !seat) seat = wl_registry_bind(r, n, &wl_seat_interface, 5);
	else if (!strcmp(i, "zwlr_virtual_pointer_manager_v1")) vpm = wl_registry_bind(r, n, &zwlr_virtual_pointer_manager_v1_interface, 1);
	else if (!strcmp(i, "zwp_virtual_keyboard_manager_v1")) vkm = wl_registry_bind(r, n, &zwp_virtual_keyboard_manager_v1_interface, 1);
}
static void reg_rm(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_l = { reg, reg_rm };

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t s) { (void)d; (void)k; (void)f; (void)s; close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a)
{ (void)d; (void)k; (void)s; (void)sf; (void)a; enters++; have_focus = true; printf("keyboard enter%s\n", moving ? " (during move)" : ""); }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf)
{ (void)d; (void)k; (void)s; (void)sf; leaves++; have_focus = false; if (moving) leaves_during_move++; printf("keyboard leave%s\n", moving ? " (during move)" : ""); }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) { (void)d; (void)k; (void)s; (void)t; (void)key; (void)st; }
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d; (void)k; (void)s; (void)a; (void)b; (void)c; (void)g; }
static void k_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t de) { (void)d; (void)k; (void)r; (void)de; }
static const struct wl_keyboard_listener k_l = { k_keymap, k_enter, k_leave, k_key, k_mods, k_rep };

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)s; (void)sf; (void)x; (void)y; }
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { (void)d; (void)p; (void)s; (void)sf; }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)t; (void)x; (void)y; }
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st)
{ (void)d; (void)p; (void)t; (void)b; if (st == WL_POINTER_BUTTON_STATE_PRESSED) press_serial = s; }
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d; (void)p; (void)t; (void)a; (void)v; }
static void p_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener p_l = { p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_src, p_stop, p_disc, NULL, NULL };

static void caps(void *d, struct wl_seat *s, uint32_t c)
{
	(void)d;
	if ((c & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) { kbd = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kbd, &k_l, NULL); }
	if ((c & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &p_l, NULL); }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_l = { caps, seat_name };
static void ping(void *d, struct xdg_wm_base *w, uint32_t s) { (void)d; xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { ping };
static void xs_conf(void *d, struct xdg_surface *x, uint32_t s) { (void)d; xdg_surface_ack_configure(x, s); configured = true; }
static const struct xdg_surface_listener xs_l = { xs_conf };

static uint32_t ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000 + t.tv_nsec / 1000000; }

int main(void)
{
	struct wl_display *dpy = wl_display_connect(NULL);
	if (!dpy) return 2;
	struct wl_registry *r = wl_display_get_registry(dpy);
	wl_registry_add_listener(r, &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm || !seat || !vpm || !vkm) { fprintf(stderr, "missing globals\n"); return 2; }
	xdg_wm_base_add_listener(wm, &wm_l, NULL);
	wl_seat_add_listener(seat, &seat_l, NULL);

	/* Virtual keyboard with a default keymap gives the seat keyboard capability. */
	struct zwp_virtual_keyboard_v1 *vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vkm, seat);
	struct xkb_context *ctx = xkb_context_new(0);
	struct xkb_keymap *km = xkb_keymap_new_from_names(ctx, NULL, 0);
	char *str = xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1);
	size_t len = strlen(str) + 1;
	int fd = memfd_create("km", 0);
	if (write(fd, str, len) != (ssize_t)len) return 2;
	zwp_virtual_keyboard_v1_keymap(vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, len);
	struct zwlr_virtual_pointer_v1 *vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vpm, seat);
	wl_display_roundtrip(dpy);
	wl_display_roundtrip(dpy);
	wl_display_roundtrip(dpy);

	int w = 300, h = 200;
	int sfd = memfd_create("buf", 0);
	if (ftruncate(sfd, w * h * 4)) return 2;
	uint32_t *px = mmap(NULL, w * h * 4, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
	for (int i = 0; i < w * h; i++) px[i] = 0xff808080;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, sfd, w * h * 4);
	struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	struct wl_surface *sf = wl_compositor_create_surface(comp);
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, sf);
	xdg_surface_add_listener(xs, &xs_l, NULL);
	tl = xdg_surface_get_toplevel(xs);
	xdg_toplevel_set_app_id(tl, "drag-focus");
	wl_surface_commit(sf);
	while (!configured) wl_display_dispatch(dpy);
	wl_surface_attach(sf, buf, 0, 0);
	wl_surface_commit(sf);
	for (int i = 0; i < 10; i++) { wl_display_roundtrip(dpy); usleep(20000); }
	if (!have_focus) { fprintf(stderr, "window never got keyboard focus\n"); return 3; }

	/* Absolute position over the output centre, where labwc places the window. */
	const uint32_t ext = 10000;
	zwlr_virtual_pointer_v1_motion_absolute(vp, ms(), ext / 2, ext / 2, ext, ext);
	zwlr_virtual_pointer_v1_frame(vp);
	wl_display_roundtrip(dpy);
	zwlr_virtual_pointer_v1_button(vp, ms(), 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
	zwlr_virtual_pointer_v1_frame(vp);
	for (int i = 0; i < 5 && !press_serial; i++) { wl_display_roundtrip(dpy); usleep(10000); }
	if (!press_serial) { fprintf(stderr, "no button press reached the window\n"); return 3; }
	moving = true;
	xdg_toplevel_move(tl, seat, press_serial);
	wl_display_roundtrip(dpy);
	for (int i = 1; i <= 20; i++) {
		zwlr_virtual_pointer_v1_motion(vp, ms(), wl_fixed_from_int(5), wl_fixed_from_int(3));
		zwlr_virtual_pointer_v1_frame(vp);
		wl_display_roundtrip(dpy);
		usleep(10000);
	}
	zwlr_virtual_pointer_v1_button(vp, ms(), 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
	zwlr_virtual_pointer_v1_frame(vp);
	for (int i = 0; i < 5; i++) { wl_display_roundtrip(dpy); usleep(10000); }
	moving = false;
	for (int i = 0; i < 5; i++) { wl_display_roundtrip(dpy); usleep(10000); }
	printf("enters=%d leaves=%d leaves_during_move=%d focus_after=%d\n", enters, leaves, leaves_during_move, have_focus);
	return (leaves_during_move == 0 && have_focus) ? 0 : 1;
}
