/* SPDX-License-Identifier: GPL-2.0-only */
/* Real libwayland wire regression: no backend, renderer, threads or test IPC. */
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <wayland-client.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include <wlr/types/wlr_seat.h>
#include "pointer-gestures-unstable-v1-client-protocol.h"

struct peer {
	struct wl_display *display;
	struct wl_client *server_client;
	struct wl_compositor *compositor;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct zwp_pointer_gestures_v1 *gestures;
	struct zwp_pointer_gesture_swipe_v1 *swipe;
	struct wl_surface *surface;
	struct wlr_surface *server_surface;
	struct wl_listener surface_destroy;
	unsigned begins, updates, ends, cancels;
	uint32_t last_time, fingers;
	double dx, dy;
};

struct fixture {
	struct wl_display *display;
	struct wlr_seat *seat;
	struct wlr_pointer_gestures_v1 *gestures;
	struct wl_listener new_surface;
	struct peer peers[2];
};

static void
sync_done(void *data, struct wl_callback *callback, uint32_t serial)
{
	(void)serial;
	*(bool *)data = true;
	wl_callback_destroy(callback);
}

static const struct wl_callback_listener sync_listener = { .done = sync_done };

/* A client roundtrip while servicing the real server event loop in this thread.
 * poll bounds failures instead of hanging the test on a missing wire event. */
static void
roundtrip(struct fixture *fixture, struct peer *peer)
{
	bool done = false;
	struct wl_callback *callback = wl_display_sync(peer->display);
	assert(callback);
	assert(wl_callback_add_listener(callback, &sync_listener, &done) == 0);
	assert(wl_display_flush(peer->display) >= 0);
	for (unsigned i = 0; !done && i < 500; ++i) {
		assert(wl_event_loop_dispatch(wl_display_get_event_loop(fixture->display), 0) >= 0);
		wl_display_flush_clients(fixture->display);
		assert(wl_display_dispatch_pending(peer->display) >= 0);
		if (done) {
			break;
		}
		struct pollfd fd = { .fd = wl_display_get_fd(peer->display), .events = POLLIN };
		int ret;
		do {
			ret = poll(&fd, 1, 10);
		} while (ret < 0 && errno == EINTR);
		assert(ret >= 0 && !(fd.revents & (POLLERR | POLLHUP | POLLNVAL)));
		if (fd.revents & POLLIN) {
			assert(wl_display_dispatch(peer->display) >= 0);
		}
	}
	assert(done);
	assert(wl_display_get_error(peer->display) == 0);
}

static void
seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities)
{
	(void)data; (void)seat;
	assert(capabilities & WL_SEAT_CAPABILITY_POINTER);
}

static void
seat_name(void *data, struct wl_seat *seat, const char *name)
{
	(void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

static void
registry_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version)
{
	(void)version;
	struct peer *peer = data;
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		peer->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_seat_interface.name) == 0) {
		peer->seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
		assert(wl_seat_add_listener(peer->seat, &seat_listener, peer) == 0);
	} else if (strcmp(interface, zwp_pointer_gestures_v1_interface.name) == 0) {
		peer->gestures = wl_registry_bind(registry, name, &zwp_pointer_gestures_v1_interface, 3);
	}
}

static void
registry_remove(void *data, struct wl_registry *registry, uint32_t name)
{
	(void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

static void
pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
		struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)data; (void)pointer; (void)serial; (void)surface; (void)sx; (void)sy;
}

static void
pointer_leave(void *data, struct wl_pointer *pointer,
		uint32_t serial, struct wl_surface *surface)
{
	(void)data; (void)pointer; (void)serial; (void)surface;
}

static void
pointer_frame(void *data, struct wl_pointer *pointer)
{
	(void)data; (void)pointer;
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.frame = pointer_frame,
};

static void
swipe_begin(void *data, struct zwp_pointer_gesture_swipe_v1 *swipe,
		uint32_t serial, uint32_t time, struct wl_surface *surface, uint32_t fingers)
{
	(void)swipe; (void)serial;
	struct peer *peer = data;
	assert(surface == peer->surface);
	++peer->begins;
	peer->last_time = time;
	peer->fingers = fingers;
}

static void
swipe_update(void *data, struct zwp_pointer_gesture_swipe_v1 *swipe,
		uint32_t time, wl_fixed_t dx, wl_fixed_t dy)
{
	(void)swipe;
	struct peer *peer = data;
	++peer->updates;
	peer->last_time = time;
	peer->dx = wl_fixed_to_double(dx);
	peer->dy = wl_fixed_to_double(dy);
}

static void
swipe_end(void *data, struct zwp_pointer_gesture_swipe_v1 *swipe,
		uint32_t serial, uint32_t time, int32_t cancelled)
{
	(void)swipe; (void)serial;
	struct peer *peer = data;
	++peer->ends;
	peer->cancels += cancelled != 0;
	peer->last_time = time;
}

static const struct zwp_pointer_gesture_swipe_v1_listener swipe_listener = {
	.begin = swipe_begin,
	.update = swipe_update,
	.end = swipe_end,
};

static void
handle_surface_destroy(struct wl_listener *listener, void *data)
{
	(void)data;
	struct peer *peer = wl_container_of(listener, peer, surface_destroy);
	wl_list_remove(&peer->surface_destroy.link);
	peer->server_surface = NULL;
}

static void
handle_new_surface(struct wl_listener *listener, void *data)
{
	struct fixture *fixture = wl_container_of(listener, fixture, new_surface);
	struct wlr_surface *surface = data;
	for (unsigned i = 0; i < 2; ++i) {
		struct peer *peer = &fixture->peers[i];
		if (wl_resource_get_client(surface->resource) == peer->server_client) {
			assert(!peer->server_surface);
			peer->server_surface = surface;
			peer->surface_destroy.notify = handle_surface_destroy;
			wl_signal_add(&surface->events.destroy, &peer->surface_destroy);
			return;
		}
	}
	assert(!"surface belongs to neither test client");
}

static void
peer_init(struct fixture *fixture, struct peer *peer)
{
	int sockets[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
	peer->server_client = wl_client_create(fixture->display, sockets[0]);
	assert(peer->server_client);
	peer->display = wl_display_connect_to_fd(sockets[1]);
	assert(peer->display);
	struct wl_registry *registry = wl_display_get_registry(peer->display);
	assert(wl_registry_add_listener(registry, &registry_listener, peer) == 0);
	roundtrip(fixture, peer);
	assert(peer->compositor && peer->seat && peer->gestures);
	peer->pointer = wl_seat_get_pointer(peer->seat);
	assert(wl_pointer_add_listener(peer->pointer, &pointer_listener, peer) == 0);
	peer->swipe = zwp_pointer_gestures_v1_get_swipe_gesture(peer->gestures, peer->pointer);
	assert(zwp_pointer_gesture_swipe_v1_add_listener(peer->swipe, &swipe_listener, peer) == 0);
	peer->surface = wl_compositor_create_surface(peer->compositor);
	wl_surface_commit(peer->surface);
	roundtrip(fixture, peer);
	assert(peer->server_surface);
	wl_registry_destroy(registry);
}

static void
flush_both(struct fixture *fixture)
{
	roundtrip(fixture, &fixture->peers[0]);
	roundtrip(fixture, &fixture->peers[1]);
}

int
main(void)
{
	struct fixture fixture = {0};
	fixture.display = wl_display_create();
	assert(fixture.display);
	struct wlr_compositor *compositor = wlr_compositor_create(fixture.display, 4, NULL);
	assert(compositor);
	fixture.new_surface.notify = handle_new_surface;
	wl_signal_add(&compositor->events.new_surface, &fixture.new_surface);
	fixture.seat = wlr_seat_create(fixture.display, "overview-test");
	assert(fixture.seat);
	wlr_seat_set_capabilities(fixture.seat, WL_SEAT_CAPABILITY_POINTER);
	fixture.gestures = wlr_pointer_gestures_v1_create(fixture.display);
	assert(fixture.gestures);
	peer_init(&fixture, &fixture.peers[0]);
	peer_init(&fixture, &fixture.peers[1]);
	struct peer *a = &fixture.peers[0], *b = &fixture.peers[1];

	/* Begin on A, focus B before axis decision. All later wire delivery
	 * must still target A, with B's actual pointer focus left untouched. */
	wlr_seat_pointer_notify_enter(fixture.seat, a->server_surface, 0, 0);
	wlr_pointer_gestures_v1_send_swipe_begin_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 10, 3);
	wlr_seat_pointer_notify_enter(fixture.seat, b->server_surface, 0, 0);
	wlr_pointer_gestures_v1_send_swipe_update_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 20, 1.25, -2.5);
	wlr_pointer_gestures_v1_send_swipe_end_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 30, false);
	assert(fixture.seat->pointer_state.focused_surface == b->server_surface);
	flush_both(&fixture);
	assert(a->begins == 1 && a->updates == 1 && a->ends == 1 && a->cancels == 0);
	assert(a->last_time == 30 && a->fingers == 3 && a->dx == 1.25 && a->dy == -2.5);
	assert(b->begins == 0 && b->updates == 0 && b->ends == 0);

	/* Claim cancellation also targets the original client after focus moves. */
	wlr_pointer_gestures_v1_send_swipe_begin_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 40, 4);
	wlr_pointer_gestures_v1_send_swipe_end_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 50, true);
	flush_both(&fixture);
	assert(a->begins == 2 && a->ends == 2 && a->cancels == 1 && a->last_time == 50);
	assert(b->begins == 0 && b->updates == 0 && b->ends == 0);

	/* Existing wlroots wrappers retain their current-focus behavior. */
	wlr_pointer_gestures_v1_send_swipe_begin(fixture.gestures, fixture.seat, 60, 2);
	wlr_pointer_gestures_v1_send_swipe_update(fixture.gestures, fixture.seat, 61, 4, 8);
	wlr_pointer_gestures_v1_send_swipe_end(fixture.gestures, fixture.seat, 62, true);
	flush_both(&fixture);
	assert(b->begins == 1 && b->updates == 1 && b->ends == 1 && b->cancels == 1);
	assert(a->begins == 2 && a->updates == 1 && a->ends == 2);

	/* As in the tracker, a surface destroy listener clears the weak target.
	 * Helpers must tolerate that NULL target without redirecting to B. */
	wlr_pointer_gestures_v1_send_swipe_begin_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 70, 3);
	flush_both(&fixture);
	wl_surface_destroy(a->surface);
	a->surface = NULL;
	roundtrip(&fixture, a);
	assert(!a->server_surface);
	wlr_pointer_gestures_v1_send_swipe_update_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 80, 100, 100);
	wlr_pointer_gestures_v1_send_swipe_end_for_surface(fixture.gestures,
		fixture.seat, a->server_surface, 90, true);
	flush_both(&fixture);
	assert(a->begins == 3 && a->updates == 1 && a->ends == 2);
	assert(b->begins == 1 && b->updates == 1 && b->ends == 1);

	wl_display_disconnect(a->display);
	wl_display_disconnect(b->display);
	wl_display_destroy_clients(fixture.display);
	wl_list_remove(&fixture.new_surface.link);
	wl_display_destroy(fixture.display);
	puts("overview gesture real-wire routing: OK");
	return 0;
}
