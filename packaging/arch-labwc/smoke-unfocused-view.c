// Map a window, then take its keyboard with an exclusive layer surface, with the
// popup menu of a layer surface and with the overview. The xdg_toplevel activated state has to follow wl_keyboard
// focus, while foreign-toplevel (taskbars) keeps reporting the window as active.
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell.h"
#define namespace namespace_
#include "layer-shell.h"
#undef namespace
#include "foreign.h"
#include "overview.h"
#include "virtual-keyboard.h"

static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct zwlr_layer_shell_v1 *shell;
static struct zwp_virtual_keyboard_manager_v1 *vkm;
static struct intide_overview_manager_v1 *overview;
static struct wl_keyboard *kbd;
static struct wl_surface *window;
static bool activated, focused, taskbar_active;
static int failures;

static void nop() {}

static bool has_state(struct wl_array *states, uint32_t wanted)
{
	uint32_t *state;
	wl_array_for_each(state, states) {
		if (*state == wanted) return true;
	}
	return false;
}

static void h_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states)
{ taskbar_active = has_state(states, ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED); }
static const struct zwlr_foreign_toplevel_handle_v1_listener h_l = { (void *)nop, (void *)nop, (void *)nop, (void *)nop, h_state, (void *)nop, (void *)nop, (void *)nop };
static void f_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h)
{ zwlr_foreign_toplevel_handle_v1_add_listener(h, &h_l, NULL); }
static const struct zwlr_foreign_toplevel_manager_v1_listener f_l = { f_toplevel, (void *)nop };

static void reg(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v)
{
	if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
	else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
	else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
	else if (!strcmp(i, "wl_seat") && !seat) seat = wl_registry_bind(r, n, &wl_seat_interface, 1);
	else if (!strcmp(i, "zwlr_layer_shell_v1")) shell = wl_registry_bind(r, n, &zwlr_layer_shell_v1_interface, 1);
	else if (!strcmp(i, "zwp_virtual_keyboard_manager_v1")) vkm = wl_registry_bind(r, n, &zwp_virtual_keyboard_manager_v1_interface, 1);
	else if (!strcmp(i, "intide_overview_manager_v1")) overview = wl_registry_bind(r, n, &intide_overview_manager_v1_interface, 1);
	else if (!strcmp(i, "zwlr_foreign_toplevel_manager_v1"))
		zwlr_foreign_toplevel_manager_v1_add_listener(
			wl_registry_bind(r, n, &zwlr_foreign_toplevel_manager_v1_interface, 1), &f_l, NULL);
}
static const struct wl_registry_listener reg_l = { reg, (void *)nop };

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t s) { close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) { if (sf == window) focused = true; }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { if (sf == window) focused = false; }
static const struct wl_keyboard_listener k_l = { k_keymap, k_enter, k_leave, (void *)nop, (void *)nop };

static void ping(void *d, struct xdg_wm_base *w, uint32_t s) { xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { ping };
static void t_conf(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{ activated = has_state(states, XDG_TOPLEVEL_STATE_ACTIVATED); }
static const struct xdg_toplevel_listener t_l = { t_conf, (void *)nop };

static void show(struct wl_surface *sf)
{
	const int w = 300, h = 200;
	int fd = memfd_create("buf", 0);
	if (ftruncate(fd, w * h * 4)) return;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, w * h * 4);
	wl_surface_attach(sf, wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888), 0, 0);
	wl_surface_commit(sf);
}
static void xs_conf(void *d, struct xdg_surface *x, uint32_t s)
{
	static bool mapped;
	xdg_surface_ack_configure(x, s);
	if (!mapped) show(window); else wl_surface_commit(window);
	mapped = true;
}
static const struct xdg_surface_listener xs_l = { xs_conf };
static void l_conf(void *d, struct zwlr_layer_surface_v1 *l, uint32_t s, uint32_t w, uint32_t h)
{ zwlr_layer_surface_v1_ack_configure(l, s); show(d); }
static const struct zwlr_layer_surface_v1_listener l_l = { l_conf, (void *)nop };

static void p_conf(void *d, struct xdg_surface *x, uint32_t s)
{ xdg_surface_ack_configure(x, s); show(d); }
static const struct xdg_surface_listener p_l = { p_conf };
static const struct xdg_popup_listener pop_l = { (void *)nop, (void *)nop, (void *)nop };

/* A menu that grabs the seat, on a layer surface or else on the window */
struct menu { struct wl_surface *sf; struct xdg_surface *xs; struct xdg_popup *popup; };
static struct menu open_menu(struct zwlr_layer_surface_v1 *layer, struct xdg_surface *parent)
{
	struct menu m = { .sf = wl_compositor_create_surface(comp) };
	struct xdg_positioner *pos = xdg_wm_base_create_positioner(wm);
	xdg_positioner_set_size(pos, 300, 200);
	xdg_positioner_set_anchor_rect(pos, 0, 0, 1, 1);
	m.xs = xdg_wm_base_get_xdg_surface(wm, m.sf);
	xdg_surface_add_listener(m.xs, &p_l, m.sf);
	m.popup = xdg_surface_get_popup(m.xs, parent, pos);
	xdg_popup_add_listener(m.popup, &pop_l, NULL);
	if (layer) zwlr_layer_surface_v1_get_popup(layer, m.popup);
	xdg_popup_grab(m.popup, seat, 0);
	wl_surface_commit(m.sf);
	return m;
}
static void close_menu(struct menu m)
{
	xdg_popup_destroy(m.popup);
	xdg_surface_destroy(m.xs);
	wl_surface_destroy(m.sf);
}

static struct zwlr_layer_surface_v1 *open_layer(struct wl_surface *sf, bool exclusive)
{
	struct zwlr_layer_surface_v1 *layer = zwlr_layer_shell_v1_get_layer_surface(shell, sf, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "layer");
	zwlr_layer_surface_v1_add_listener(layer, &l_l, sf);
	zwlr_layer_surface_v1_set_size(layer, 300, 200);
	zwlr_layer_surface_v1_set_keyboard_interactivity(layer, exclusive);
	wl_surface_commit(sf);
	return layer;
}

static void check(const char *when, bool active)
{
	for (int i = 0; i < 40; i++) { wl_display_roundtrip(dpy); usleep(20000); }
	bool ok = focused == active && activated == active && taskbar_active;
	printf("%s %s: keyboard=%d activated=%d taskbar=%d\n", ok ? "ok  " : "FAIL",
		when, focused, activated, taskbar_active);
	failures += !ok;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	dpy = wl_display_connect(NULL);
	if (!dpy) return 2;
	wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm || !seat || !shell || !vkm || !overview) { fprintf(stderr, "missing globals\n"); return 2; }
	xdg_wm_base_add_listener(wm, &wm_l, NULL);

	/* Virtual keyboard with a default keymap gives the seat keyboard capability. */
	struct zwp_virtual_keyboard_v1 *vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vkm, seat);
	char *str = xkb_keymap_get_as_string(xkb_keymap_new_from_names(xkb_context_new(0), NULL, 0), XKB_KEYMAP_FORMAT_TEXT_V1);
	size_t len = strlen(str) + 1;
	int fd = memfd_create("km", 0);
	if (write(fd, str, len) != (ssize_t)len) return 2;
	zwp_virtual_keyboard_v1_keymap(vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, len);
	wl_display_roundtrip(dpy);
	kbd = wl_seat_get_keyboard(seat);
	wl_keyboard_add_listener(kbd, &k_l, NULL);

	window = wl_compositor_create_surface(comp);
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, window);
	xdg_surface_add_listener(xs, &xs_l, NULL);
	struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
	xdg_toplevel_add_listener(tl, &t_l, NULL);
	wl_surface_commit(window);
	check("window mapped", true);

	struct wl_surface *sf = wl_compositor_create_surface(comp);
	struct zwlr_layer_surface_v1 *layer = open_layer(sf, true);
	check("layer surface open", false);
	zwlr_layer_surface_v1_destroy(layer);
	wl_surface_destroy(sf);
	check("layer surface closed", true);

	sf = wl_compositor_create_surface(comp);
	layer = open_layer(sf, false);
	check("panel without keyboard open", true);
	struct menu menu = open_menu(layer, NULL);
	check("panel menu open", false);
	close_menu(menu);
	check("panel menu closed", true);
	zwlr_layer_surface_v1_destroy(layer);
	wl_surface_destroy(sf);

	intide_overview_manager_v1_toggle(overview, 1, NULL);
	check("overview open", false);
	intide_overview_manager_v1_toggle(overview, 2, NULL);
	check("overview closed", true);

	/* The grab of the window's own menu keeps the keyboard on the window. */
	menu = open_menu(NULL, xs);
	check("window menu open", true);
	intide_overview_manager_v1_toggle(overview, 3, NULL);
	check("overview open over window menu", true);
	intide_overview_manager_v1_toggle(overview, 4, NULL);
	check("overview closed over window menu", true);
	close_menu(menu);
	check("window menu closed", true);
	return failures ? 1 : 0;
}
