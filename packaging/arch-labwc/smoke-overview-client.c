/* Native xdg-shell content and input recorder for the isolated overview suite. */
#define _GNU_SOURCE
#include <assert.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "foreign.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_keyboard *keyboard;
static struct wl_pointer *pointer;
static struct wl_touch *touch;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct xdg_surface *xdg;
static struct xdg_toplevel *top;
static struct zwlr_foreign_toplevel_handle_v1 *handle;
static const char *app_id;
static int width = 380, height = 240, mapped, active, minimized;
static unsigned paints, sizes, keys, buttons, motions, axes, touches, closes, enters;
static int keyboard_focus;
static uint32_t color;
static void release(void *d, struct wl_buffer *b) { wl_buffer_destroy(b); }
static const struct wl_buffer_listener bl = {.release = release};
static void paint(void)
{
	int stride = width * 4; size_t size = stride * height;
	int fd = memfd_create("overview-pattern", MFD_CLOEXEC); assert(fd >= 0);
	assert(!ftruncate(fd, size));
	uint32_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); assert(p != MAP_FAILED);
	for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
		uint32_t c = color;
		/* Asymmetric orientation marks: real content, not coloured placeholders. */
		if (x >= width/10 && x < width/4 && y >= height/10 && y < height/4) c = 0x00ffff;
		if (x >= 3*width/4 && x < 9*width/10 && y >= height/10 && y < height/4) c = 0xff00ff;
		if (x >= width/10 && x < width/4 && y >= 3*height/4 && y < 9*height/10) c = 0xffff00;
		if (x >= 3*width/4 && x < 9*width/10 && y >= 3*height/4 && y < 9*height/10) c = 0xffffff;
		p[y*width+x] = 0xff000000 | c;
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool); close(fd); munmap(p, size); wl_buffer_add_listener(b, &bl, NULL);
	wl_surface_attach(surface, b, 0, 0); wl_surface_damage(surface, 0, 0, width, height); wl_surface_commit(surface);
	mapped = 1; printf("paint %u %d %d\n", ++paints, width, height);
}
static void configured(void *d, struct xdg_surface *s, uint32_t serial) { xdg_surface_ack_configure(s, serial); paint(); }
static const struct xdg_surface_listener sl = {.configure = configured};
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
	w = w > 0 ? w : 380; h = h > 0 ? h : 240;
	if (w != width || h != height) ++sizes;
	width = w; height = h; active = 0; uint32_t *s;
	wl_array_for_each(s, states) if (*s == XDG_TOPLEVEL_STATE_ACTIVATED) active = 1;
	printf("configure %d %d %d\n", width, height, active);
}
static void close_request(void *d, struct xdg_toplevel *t) { printf("close %u\n", ++closes); }
static const struct xdg_toplevel_listener tl = {.configure = top_configure, .close = close_request};
static void ping(void *d, struct xdg_wm_base *w, uint32_t s) { xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wl = {.ping = ping};
static void title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {}
static void id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) { if (!strcmp(s, app_id)) handle = h; }
static void enter_output(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void leave_output(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states)
{
	if (h != handle) return;
	minimized = 0; uint32_t *s;
	wl_array_for_each(s, states) if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) minimized = 1;
	printf("state %d\n", minimized);
}
static void done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {}
static void closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) { if (h == handle) handle = NULL; zwlr_foreign_toplevel_handle_v1_destroy(h); }
static void parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *p) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener hl = {title, id, enter_output, leave_output, state, done, closed, parent};
static void new_handle(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h) { zwlr_foreign_toplevel_handle_v1_add_listener(h, &hl, NULL); }
static void finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener ml = {new_handle, finished};
static void keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) { close(fd); }
static void key_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) { keyboard_focus = 1; ++enters; puts("keyboard-enter"); }
static void key_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { keyboard_focus = 0; puts("keyboard-leave"); }
static void key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t code, uint32_t state) { ++keys; printf("input key %u %u\n", code, state); }
static void mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {}
static void repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {}
static const struct wl_keyboard_listener kl = {keymap, key_enter, key_leave, key, mods, repeat};
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) { puts("pointer-enter"); }
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { puts("pointer-leave"); }
static void motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { ++motions; printf("input motion %.2f %.2f\n", wl_fixed_to_double(x), wl_fixed_to_double(y)); }
static void button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t state) { ++buttons; printf("input button %u %u\n", b, state); }
static void axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { ++axes; puts("input axis"); }
static const struct wl_pointer_listener pl = {.enter = ptr_enter, .leave = ptr_leave, .motion = motion, .button = button, .axis = axis};
static void touch_down(void *d, struct wl_touch *t, uint32_t s, uint32_t tm, struct wl_surface *sf, int32_t id, wl_fixed_t x, wl_fixed_t y) { ++touches; puts("input touch-down"); }
static void touch_up(void *d, struct wl_touch *t, uint32_t s, uint32_t tm, int32_t id) { ++touches; puts("input touch-up"); }
static void touch_motion(void *d, struct wl_touch *t, uint32_t tm, int32_t id, wl_fixed_t x, wl_fixed_t y) { ++touches; puts("input touch-motion"); }
static void touch_frame(void *d, struct wl_touch *t) { ++touches; puts("input touch-frame"); }
static void touch_cancel(void *d, struct wl_touch *t) { puts("touch-cancel"); }
static const struct wl_touch_listener touchl = {touch_down, touch_up, touch_motion, touch_frame, touch_cancel};
static void caps(void *d, struct wl_seat *s, uint32_t c)
{
	if ((c & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) { keyboard = wl_seat_get_keyboard(s); wl_keyboard_add_listener(keyboard, &kl, NULL); }
	if ((c & WL_SEAT_CAPABILITY_POINTER) && !pointer) { pointer = wl_seat_get_pointer(s); wl_pointer_add_listener(pointer, &pl, NULL); }
	if ((c & WL_SEAT_CAPABILITY_TOUCH) && !touch) { touch = wl_seat_get_touch(s); wl_touch_add_listener(touch, &touchl, NULL); }
}
static void seat_name(void *d, struct wl_seat *s, const char *name) {}
static const struct wl_seat_listener seatl = {caps, seat_name};
static void global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v)
{
	if (!strcmp(i, "wl_compositor")) compositor = wl_registry_bind(r, n, &wl_compositor_interface, 4);
	else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
	else if (!strcmp(i, "wl_seat")) { seat = wl_registry_bind(r, n, &wl_seat_interface, 4); wl_seat_add_listener(seat, &seatl, NULL); }
	else if (!strcmp(i, "xdg_wm_base")) { wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1); xdg_wm_base_add_listener(wm, &wl, NULL); }
	else if (!strcmp(i, "zwlr_foreign_toplevel_manager_v1")) { struct zwlr_foreign_toplevel_manager_v1 *m = wl_registry_bind(r, n, &zwlr_foreign_toplevel_manager_v1_interface, 3); zwlr_foreign_toplevel_manager_v1_add_listener(m, &ml, NULL); }
}
static void removed(void *d, struct wl_registry *r, uint32_t n) {}
static void stats(const char *tag)
{
	assert(wl_display_roundtrip(display) >= 0);
	printf("stats %s %d %d %d %d %u %u %u %u %u %u %u %d %u\n", tag, width, height, active, minimized, sizes, keys, buttons, motions, axes, touches, closes, keyboard_focus, enters);
}
int main(int argc, char **argv)
{
	assert(argc == 3); app_id = argv[1]; char *end; color = strtoul(argv[2], &end, 16); assert(!*end && color <= 0xffffff);
	setvbuf(stdout, NULL, _IOLBF, 0);
	display = wl_display_connect(NULL); assert(display);
	struct wl_registry *registry = wl_display_get_registry(display);
	const struct wl_registry_listener rl = {global, removed}; wl_registry_add_listener(registry, &rl, NULL);
	assert(wl_display_roundtrip(display) >= 0 && compositor && shm && wm && seat);
	surface = wl_compositor_create_surface(compositor); xdg = xdg_wm_base_get_xdg_surface(wm, surface); xdg_surface_add_listener(xdg, &sl, NULL);
	top = xdg_surface_get_toplevel(xdg); xdg_toplevel_add_listener(top, &tl, NULL);
	xdg_toplevel_set_app_id(top, app_id); xdg_toplevel_set_title(top, app_id); wl_surface_commit(surface);
	struct pollfd fds[] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
	char command[512]; size_t used = 0;
	for (;;) {
		while (wl_display_prepare_read(display)) if (wl_display_dispatch_pending(display) < 0) return 1;
		assert(wl_display_flush(display) >= 0);
		assert(poll(fds, 2, -1) >= 0);
		if (fds[0].revents & POLLIN) { if (wl_display_read_events(display) < 0) return 1; } else wl_display_cancel_read(display);
		if (wl_display_dispatch_pending(display) < 0) return 1;
		if (fds[0].revents & (POLLHUP | POLLERR)) return 1;
		if (fds[1].revents & (POLLHUP | POLLERR)) break;
		if (!(fds[1].revents & POLLIN)) continue;
		char c; if (read(STDIN_FILENO, &c, 1) != 1) break;
		if (c != '\n') { assert(used + 1 < sizeof(command)); command[used++] = c; continue; }
		command[used] = 0; used = 0;
		if (!strncmp(command, "sync ", 5)) stats(command + 5);
		else if (!strncmp(command, "title ", 6)) xdg_toplevel_set_title(top, command + 6);
		else if (!strncmp(command, "color ", 6)) { color = strtoul(command + 6, &end, 16); assert(!*end); paint(); }
		else if (!strcmp(command, "minimize")) xdg_toplevel_set_minimized(top);
		else if (!strcmp(command, "activate")) { assert(handle); zwlr_foreign_toplevel_handle_v1_activate(handle, seat); }
		else if (!strcmp(command, "unmap")) { wl_surface_attach(surface, NULL, 0, 0); wl_surface_commit(surface); mapped = 0; }
		else if (!strcmp(command, "map")) { assert(!mapped); wl_surface_commit(surface); }
		else if (!strcmp(command, "quit")) break;
		else { fprintf(stderr, "bad command %s\n", command); return 2; }
	}
	xdg_toplevel_destroy(top); xdg_surface_destroy(xdg); wl_surface_destroy(surface);
	assert(wl_display_roundtrip(display) >= 0); wl_display_disconnect(display); return 0;
}
