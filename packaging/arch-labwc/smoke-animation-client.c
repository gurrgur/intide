/* Private compositor regression client; commands on stdin, state on stdout. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "foreign-client-protocol.h"

static const char *client_app_id = "motion-smoke";
static uint32_t custom_color;
static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct xdg_surface *xdg;
static struct xdg_toplevel *toplevel;
static struct zwlr_foreign_toplevel_handle_v1 *handle;
static uint32_t serial;
static int width = 300, height = 180;
static bool delay, mapped, activated, blue, constrain;
static unsigned paint_count;
static void release(void *data, struct wl_buffer *buffer) { (void)data; wl_buffer_destroy(buffer); }
static const struct wl_buffer_listener buffer_listener = {.release = release};
static void paint(void) {
	if (!serial && !mapped) return;
	if (serial) { xdg_surface_ack_configure(xdg, serial); serial = 0; }
	int stride = width * 4; size_t size = (size_t)stride * height;
	int fd = memfd_create("wfde-animation-smoke", MFD_CLOEXEC); assert(fd >= 0);
	assert(!ftruncate(fd, size));
	uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(pixels != MAP_FAILED);
	for (int y = 0; y < height; y++) for (int x = 0; x < width; x++) {
		/* Distinct body + fixed-size square make geometric scaling visible. */
		pixels[y*width+x] = x >= 20 && x < 60 && y >= 20 && y < 60 ? 0xffff0000 : custom_color ? custom_color : (blue && width <= 600 ? 0xff0000cc : 0xff00cc00);
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool); close(fd); munmap(pixels, size);
	wl_buffer_add_listener(buffer, &buffer_listener, NULL);
	wl_surface_attach(surface, buffer, 0, 0);
	wl_surface_damage(surface, 0, 0, width, height); wl_surface_commit(surface);
	mapped = true; paint_count++;
	printf("paint %d %d %u activated=%d\n", width, height, paint_count, activated); fflush(stdout);
}
static void configure(void *data, struct xdg_surface *object, uint32_t value) {
	(void)data; (void)object; serial = value;
	printf("configure %d %d activated=%d\n", width, height, activated); fflush(stdout);
	if (!delay) paint();
}
static const struct xdg_surface_listener surface_listener = {.configure = configure};
static void top_configure(void *data, struct xdg_toplevel *object, int32_t w, int32_t h, struct wl_array *states) {
	(void)data; (void)object;
	width = w > 0 ? w : 300; height = h > 0 ? h : 180;
	if (constrain && width > 600) width -= 17;
	if (constrain && height > 300) height -= 11;
	activated = false; uint32_t *state;
	wl_array_for_each(state, states) if (*state == XDG_TOPLEVEL_STATE_ACTIVATED) activated = true;
}
static void close_request(void *data, struct xdg_toplevel *object) { (void)data; (void)object; }
static const struct xdg_toplevel_listener top_listener = {.configure = top_configure, .close = close_request};
static void ping(void *data, struct xdg_wm_base *base, uint32_t value) { (void)data; xdg_wm_base_pong(base, value); }
static const struct xdg_wm_base_listener wm_listener = {.ping = ping};
static void title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) { (void)d; (void)h; (void)s; }
static void app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) { (void)d; if (!strcmp(s, client_app_id)) handle = h; }
static void output_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) { (void)d; (void)h; (void)o; }
static void output_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) { (void)d; (void)h; (void)o; }
static void state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *s) {
	(void)d; if (h != handle) return;
	bool minimized = false, active = false; uint32_t *value;
	wl_array_for_each(value, s) {
		minimized |= *value == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED;
		active |= *value == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
	}
	printf("state minimized=%d activated=%d\n", minimized, active); fflush(stdout);
}
static void done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) { (void)d; (void)h; }
static void closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) { (void)d; if (h == handle) handle = NULL; zwlr_foreign_toplevel_handle_v1_destroy(h); }
static void parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *p) { (void)d; (void)h; (void)p; }
static const struct zwlr_foreign_toplevel_handle_v1_listener handle_listener = {
	.title = title, .app_id = app_id, .output_enter = output_enter, .output_leave = output_leave,
	.state = state, .done = done, .closed = closed, .parent = parent,
};
static void new_handle(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h) { (void)d; (void)m; zwlr_foreign_toplevel_handle_v1_add_listener(h, &handle_listener, NULL); }
static void finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) { (void)d; (void)m; }
static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {.toplevel = new_handle, .finished = finished};
static void global(void *d, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
	(void)d;
	if (!strcmp(interface, "wl_compositor")) compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	else if (!strcmp(interface, "wl_shm")) shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	else if (!strcmp(interface, "wl_seat")) seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
	else if (!strcmp(interface, "xdg_wm_base")) { wm = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1); xdg_wm_base_add_listener(wm, &wm_listener, NULL); }
	else if (!strcmp(interface, "zwlr_foreign_toplevel_manager_v1")) {
		struct zwlr_foreign_toplevel_manager_v1 *manager = wl_registry_bind(registry, name, &zwlr_foreign_toplevel_manager_v1_interface, 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(manager, &manager_listener, NULL);
	}
}
static void global_remove(void *d, struct wl_registry *registry, uint32_t name) { (void)d; (void)registry; (void)name; }
static const struct wl_registry_listener registry_listener = {.global = global, .global_remove = global_remove};
int main(void) {
	const char *id = getenv("WFDE_TEST_APP_ID"), *color = getenv("WFDE_TEST_COLOR");
	if (id) client_app_id = id;
	if (color) {
		char *end; unsigned long value = strtoul(color, &end, 16);
		assert(!*end && value <= 0xffffff);
		custom_color = 0xff000000 | value;
	}
	display = wl_display_connect(NULL); assert(display);
	struct wl_registry *registry = wl_display_get_registry(display); wl_registry_add_listener(registry, &registry_listener, NULL);
	assert(wl_display_roundtrip(display) >= 0 && compositor && shm && wm && seat);
	surface = wl_compositor_create_surface(compositor);
	xdg = xdg_wm_base_get_xdg_surface(wm, surface); xdg_surface_add_listener(xdg, &surface_listener, NULL);
	toplevel = xdg_surface_get_toplevel(xdg); xdg_toplevel_add_listener(toplevel, &top_listener, NULL);
	xdg_toplevel_set_app_id(toplevel, client_app_id); xdg_toplevel_set_title(toplevel, "Motion smoke"); wl_surface_commit(surface);
	struct pollfd fds[] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
	for (;;) {
		while (wl_display_prepare_read(display) != 0) if (wl_display_dispatch_pending(display) < 0) return 1;
		if (wl_display_flush(display) < 0) { wl_display_cancel_read(display); return 1; }
		if (poll(fds, 2, -1) < 0) { wl_display_cancel_read(display); return 1; }
		if (fds[0].revents & POLLIN) { if (wl_display_read_events(display) < 0) return 1; }
		else wl_display_cancel_read(display);
		if (wl_display_dispatch_pending(display) < 0) return 1;
		if (fds[1].revents & (POLLHUP | POLLERR)) break;
		if (fds[1].revents & POLLIN) {
			char command; if (read(STDIN_FILENO, &command, 1) != 1) break;
			switch (command) {
			case 'v': constrain = !constrain; break;
			case 'k': blue = !blue; paint(); break;
			case 'm': xdg_toplevel_set_maximized(toplevel); break;
			case 'u': xdg_toplevel_unset_maximized(toplevel); break;
			case 'n': xdg_toplevel_set_minimized(toplevel); break;
			case 'r': if (handle) zwlr_foreign_toplevel_handle_v1_activate(handle, seat); break;
			case 'd': delay = true; break;
			case 'c': delay = false; paint(); break;
			case 'b': wl_surface_attach(surface, NULL, 0, 0); wl_surface_commit(surface); mapped = false; break;
			case 'o': if (!mapped) wl_surface_commit(surface); break;
			case 'q': goto finish;
			default: break;
			}
		}
	}
 finish:
	xdg_toplevel_destroy(toplevel); xdg_surface_destroy(xdg); wl_surface_destroy(surface);
	assert(wl_display_roundtrip(display) >= 0); wl_display_disconnect(display); return 0;
}
