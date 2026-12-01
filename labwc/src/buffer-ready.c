// SPDX-License-Identifier: GPL-2.0-only
/*
 * Apply a surface commit only once its dmabuf has finished rendering.
 *
 * Without this, a commit is latched as soon as the client submits it and the
 * next composite queues behind the client's GPU work. A client that renders
 * late then delays the whole output past vblank. Holding the commit instead
 * keeps showing the previous buffer, so only that client misses a frame.
 *
 * Explicit-sync commits are held by wlr_linux_drm_syncobj_v1 until their
 * acquire point signals (patched in the vendored wlroots). This file covers
 * implicit sync: the buffer's write fences are exported as a sync_file and
 * polled on the event loop. Buffers without pending write fences, including
 * most explicit-sync buffers, are not held.
 */
#define _POSIX_C_SOURCE 200809L
#include <linux/dma-buf.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/log.h>
#include "buffer-ready.h"
#include "labwc.h"

struct ready_surface {
	struct wlr_surface *surface;
	struct wl_list waits; /* struct ready_wait.link */
	struct wl_listener client_commit;
	struct wl_listener destroy;
};

struct ready_wait {
	struct ready_surface *owner;
	struct wl_list link;
	struct wl_event_source *source;
	int fd;
	uint32_t seq;
	struct timespec since;
};

static struct wl_listener new_surface;
static uint64_t held_commits, held_ns_total, held_ns_max;

static void
wait_destroy(struct ready_wait *wait)
{
	wl_list_remove(&wait->link);
	wl_event_source_remove(wait->source);
	close(wait->fd);
	free(wait);
}

static int
handle_fence(int fd, uint32_t mask, void *data)
{
	struct ready_wait *wait = data;
	struct wlr_surface *surface = wait->owner->surface;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	int64_t ns = (now.tv_sec - wait->since.tv_sec) * INT64_C(1000000000)
		+ now.tv_nsec - wait->since.tv_nsec;
	if (ns > 0) {
		held_ns_total += ns;
		held_ns_max = (uint64_t)ns > held_ns_max ? (uint64_t)ns : held_ns_max;
	}
	uint32_t seq = wait->seq;
	wait_destroy(wait);
	wlr_surface_unlock_cached(surface, seq);
	return 0;
}

/* Returns an fd for the plane's unsignaled write fences, or -1 if none. */
static int
pending_write_fence(int dmabuf_fd)
{
	struct dma_buf_export_sync_file data = { .flags = DMA_BUF_SYNC_READ, .fd = -1 };
	if (ioctl(dmabuf_fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &data) != 0) {
		return -1; /* old kernel or exporter: keep latching immediately */
	}
	struct pollfd pfd = { .fd = data.fd, .events = POLLIN };
	if (poll(&pfd, 1, 0) != 0) {
		close(data.fd); /* already signaled (or error): nothing to wait for */
		return -1;
	}
	return data.fd;
}

static void
handle_client_commit(struct wl_listener *listener, void *data)
{
	struct ready_surface *ready = wl_container_of(listener, ready, client_commit);
	struct wlr_surface *surface = ready->surface;
	if (!(surface->pending.committed & WLR_SURFACE_STATE_BUFFER)
			|| !surface->pending.buffer) {
		return;
	}
	struct wlr_dmabuf_attributes dmabuf;
	if (!wlr_buffer_get_dmabuf(surface->pending.buffer, &dmabuf)) {
		return; /* shm and other CPU buffers are complete when committed */
	}
	struct wl_event_loop *loop = wl_display_get_event_loop(server.wl_display);
	for (int i = 0; i < dmabuf.n_planes; i++) {
		if (i > 0 && dmabuf.fd[i] == dmabuf.fd[i - 1]) {
			continue;
		}
		int fd = pending_write_fence(dmabuf.fd[i]);
		if (fd < 0) {
			continue;
		}
		struct ready_wait *wait = calloc(1, sizeof(*wait));
		if (!wait) {
			close(fd);
			continue;
		}
		wait->source = wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE,
			handle_fence, wait);
		if (!wait->source) {
			close(fd);
			free(wait);
			continue;
		}
		wait->owner = ready;
		wait->fd = fd;
		wait->seq = wlr_surface_lock_pending(surface);
		clock_gettime(CLOCK_MONOTONIC, &wait->since);
		++held_commits;
		wl_list_insert(&ready->waits, &wait->link);
	}
}

static void
handle_surface_destroy(struct wl_listener *listener, void *data)
{
	struct ready_surface *ready = wl_container_of(listener, ready, destroy);
	struct ready_wait *wait, *tmp;
	wl_list_for_each_safe(wait, tmp, &ready->waits, link) {
		wait_destroy(wait); /* cached state dies with the surface */
	}
	wl_list_remove(&ready->client_commit.link);
	wl_list_remove(&ready->destroy.link);
	free(ready);
}

static void
handle_new_surface(struct wl_listener *listener, void *data)
{
	struct wlr_surface *surface = data;
	struct ready_surface *ready = calloc(1, sizeof(*ready));
	if (!ready) {
		return;
	}
	ready->surface = surface;
	wl_list_init(&ready->waits);
	ready->client_commit.notify = handle_client_commit;
	wl_signal_add(&surface->events.client_commit, &ready->client_commit);
	ready->destroy.notify = handle_surface_destroy;
	wl_signal_add(&surface->events.destroy, &ready->destroy);
}

void
buffer_ready_init(struct wlr_compositor *compositor)
{
	new_surface.notify = handle_new_surface;
	wl_signal_add(&compositor->events.new_surface, &new_surface);
}

void
buffer_ready_finish(void)
{
	if (new_surface.link.next) {
		wl_list_remove(&new_surface.link);
	}
}

void
buffer_ready_report(void)
{
	if (held_commits) {
		fprintf(stderr, "labwc-buffer-ready held=%"PRIu64" avg_us=%"PRIu64
			" max_us=%"PRIu64"\n", held_commits,
			held_ns_total / held_commits / 1000, held_ns_max / 1000);
	}
	held_commits = held_ns_total = held_ns_max = 0;
}
