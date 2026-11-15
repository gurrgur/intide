/* Private headless trace fixture: real SHM, XDG ACKs, subsurfaces and callbacks. */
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
#include "xdg-shell-client-protocol.h"
#include "presentation-client-protocol.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wp_presentation *presentation;
static struct wl_surface *surface, *child;
static struct xdg_surface *xdg;
static bool configured;
static unsigned frames, paints;
static void release(void *data, struct wl_buffer *buffer) { wl_buffer_destroy(buffer); }
static const struct wl_buffer_listener buffer_listener = {.release = release};
static void frame(void *data, struct wl_callback *callback, uint32_t time) {
	frames++;
	wl_callback_destroy(callback);
}
static const struct wl_callback_listener frame_listener = {.done = frame};
static void feedback_output(void *data, struct wp_presentation_feedback *feedback, struct wl_output *output) {}
static void feedback_presented(void *data, struct wp_presentation_feedback *feedback,
		uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec, uint32_t refresh,
		uint32_t seq_hi, uint32_t seq_lo, uint32_t flags) { wp_presentation_feedback_destroy(feedback); }
static void feedback_discarded(void *data, struct wp_presentation_feedback *feedback) { wp_presentation_feedback_destroy(feedback); }
static const struct wp_presentation_feedback_listener feedback_listener = {
	.sync_output = feedback_output, .presented = feedback_presented, .discarded = feedback_discarded};
static void request_feedback(struct wl_surface *target) {
	struct wp_presentation_feedback *feedback = wp_presentation_feedback(presentation, target);
	wp_presentation_feedback_add_listener(feedback, &feedback_listener, NULL);
}
static void paint_surface(struct wl_surface *target, int width, int height) {
	size_t size = (size_t)width * height * 4;
	int fd = memfd_create("wfde-trace-fixture", MFD_CLOEXEC);
	assert(fd >= 0 && !ftruncate(fd, size));
	uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(pixels != MAP_FAILED);
	for (size_t i = 0; i < size / 4; i++) { pixels[i] = 0x80402010 + paints % 16; }
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_ARGB8888);
	wl_buffer_add_listener(buffer, &buffer_listener, NULL);
	wl_shm_pool_destroy(pool); munmap(pixels, size); close(fd);
	request_feedback(target);
	wl_surface_attach(target, buffer, 0, 0);
	wl_surface_damage_buffer(target, 0, 0, width, height);
	struct wl_callback *callback = wl_surface_frame(target);
	wl_callback_add_listener(callback, &frame_listener, NULL);
	wl_surface_commit(target);
}
static void paint(void) {
	paint_surface(child, 48, 48);
	paint_surface(surface, 240, 160);
	paints++;
}
static void configure(void *data, struct xdg_surface *object, uint32_t serial) {
	xdg_surface_ack_configure(object, serial);
	configured = true;
	paint();
}
static const struct xdg_surface_listener surface_listener = {.configure = configure};
static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {}
static void top_close(void *data, struct xdg_toplevel *top) {}
static const struct xdg_toplevel_listener top_listener = {.configure = top_configure, .close = top_close};
static void ping(void *data, struct xdg_wm_base *base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
static const struct xdg_wm_base_listener wm_listener = {.ping = ping};
static void presentation_clock(void *data, struct wp_presentation *object, uint32_t clock) {}
static const struct wp_presentation_listener presentation_listener = {.clock_id = presentation_clock};
static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
	if (!strcmp(interface, "wl_compositor")) { compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4); }
	else if (!strcmp(interface, "wl_subcompositor")) { subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1); }
	else if (!strcmp(interface, "wl_shm")) { shm = wl_registry_bind(registry, name, &wl_shm_interface, 1); }
	else if (!strcmp(interface, "wp_presentation")) {
		presentation = wl_registry_bind(registry, name, &wp_presentation_interface, 1);
		wp_presentation_add_listener(presentation, &presentation_listener, NULL);
	}
	else if (!strcmp(interface, "xdg_wm_base")) {
		wm = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm, &wm_listener, NULL);
	}
}
static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {}
static const struct wl_registry_listener registry_listener = {.global = global, .global_remove = global_remove};
int main(int argc, char **argv) {
	assert(argc == 2);
	display = wl_display_connect(NULL); assert(display);
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	assert(wl_display_roundtrip(display) >= 0 && compositor && subcompositor && shm && wm && presentation);
	surface = wl_compositor_create_surface(compositor);
	child = wl_compositor_create_surface(compositor);
	struct wl_subsurface *sub = wl_subcompositor_get_subsurface(subcompositor, child, surface);
	wl_subsurface_set_position(sub, 10, 10);
	xdg = xdg_wm_base_get_xdg_surface(wm, surface);
	xdg_surface_add_listener(xdg, &surface_listener, NULL);
	struct xdg_toplevel *top = xdg_surface_get_toplevel(xdg);
	xdg_toplevel_add_listener(top, &top_listener, NULL);
	xdg_toplevel_set_app_id(top, argv[1]);
	wl_surface_commit(surface);
	while (!configured) { assert(wl_display_dispatch(display) >= 0); }
	assert(wl_display_roundtrip(display) >= 0);
	puts("READY"); fflush(stdout);
	for (;;) {
		while (wl_display_prepare_read(display) != 0) { assert(wl_display_dispatch_pending(display) >= 0); }
		assert(wl_display_flush(display) >= 0);
		struct pollfd fds[] = {{.fd = wl_display_get_fd(display), .events = POLLIN}, {.fd = STDIN_FILENO, .events = POLLIN}};
		int ready = poll(fds, 2, 50); assert(ready >= 0);
		if (fds[0].revents & POLLIN) {
			assert(wl_display_read_events(display) >= 0);
			assert(wl_display_dispatch_pending(display) >= 0);
		} else { wl_display_cancel_read(display); }
		if (fds[1].revents & (POLLIN | POLLHUP)) {
			char command; if (read(STDIN_FILENO, &command, 1) <= 0 || command == 'q') { break; }
			if (command == 'c') {
				struct wl_callback *callback = wl_surface_frame(surface);
				wl_callback_add_listener(callback, &frame_listener, NULL);
				wl_surface_commit(surface); /* Callback-only commit. */
			}
		}
		if (ready == 0) { paint(); } /* Fixed fixture rate, not release-driven traffic. */
	}
	/* Pending feedback discard and callback cancellation are observable on teardown. */
	request_feedback(surface);
	struct wl_callback *pending = wl_surface_frame(surface);
	wl_callback_add_listener(pending, &frame_listener, NULL);
	wl_subsurface_destroy(sub); wl_surface_destroy(child);
	xdg_toplevel_destroy(top); xdg_surface_destroy(xdg); wl_surface_destroy(surface);
	assert(wl_display_roundtrip(display) >= 0);
	wl_callback_destroy(pending);
	printf("DONE paints=%u callbacks=%u\n", paints, frames); fflush(stdout);
	wl_display_disconnect(display);
	return 0;
}
