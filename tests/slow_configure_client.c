// Chrome-like slow client for tests/restore_geometry.py: keeps committing frames at its
// old size and acks a resizing configure only DELAY_MS later. env: DELAY_MS, APP_ID
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"

static struct wl_compositor *comp; static struct wl_shm *shm; static struct xdg_wm_base *wm;
static struct wl_surface *surf; static struct xdg_surface *xs; static struct xdg_toplevel *top;
static int cur_w = 600, cur_h = 400, cfg_w, cfg_h, pend_w, pend_h, configured;
static uint32_t pend_serial; static int has_pend; static double pend_due; static int delay_ms = 250;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1e3+t.tv_nsec/1e6; }

static struct wl_buffer *buf_for(int w, int h) {
    static struct wl_buffer *b; static int bw, bh;
    if (b && bw == w && bh == h) return b;
    if (b) wl_buffer_destroy(b);
    int size = w * h * 4, fd = memfd_create("buf", 0); ftruncate(fd, size);
    uint32_t *px = mmap(0, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w*h; i++) px[i] = 0xff3366aa; munmap(px, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    b = wl_shm_pool_create_buffer(pool, 0, w, h, w*4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool); close(fd); bw = w; bh = h; return b;
}
static void draw(void) {
    wl_surface_attach(surf, buf_for(cur_w, cur_h), 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, cur_w, cur_h);
    wl_surface_commit(surf);
}
static void ping(void *d, struct xdg_wm_base *w, uint32_t s){ xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { ping };
static void top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st){ cfg_w = w; cfg_h = h; }
static void top_close(void *d, struct xdg_toplevel *t){ exit(0); }
static void top_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h){}
static void top_caps(void *d, struct xdg_toplevel *t, struct wl_array *c){}
static const struct xdg_toplevel_listener top_l = { top_cfg, top_close, top_bounds, top_caps };
static void xs_cfg(void *d, struct xdg_surface *s, uint32_t serial) {
    int w = cfg_w > 0 ? cfg_w : cur_w, h = cfg_h > 0 ? cfg_h : cur_h;
    if (!configured || (w == cur_w && h == cur_h)) {
        if (!has_pend) { xdg_surface_ack_configure(s, serial); cur_w = w; cur_h = h; configured = 1; draw(); return; }
    }
    pend_w = w; pend_h = h; pend_serial = serial;
    if (!has_pend) pend_due = now() + delay_ms;
    has_pend = 1;
    fprintf(stderr, "slow: configure %dx%d serial %u (deferred)\n", w, h, serial);
}
static const struct xdg_surface_listener xs_l = { xs_cfg };
static void reg(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
    else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    else if (!strcmp(i, "xdg_wm_base")) { wm = wl_registry_bind(r, n, &xdg_wm_base_interface, v < 6 ? v : 6); xdg_wm_base_add_listener(wm, &wm_l, 0); }
}
static void unreg(void *d, struct wl_registry *r, uint32_t n){}
static const struct wl_registry_listener reg_l = { reg, unreg };
int main(void) {
    if (getenv("DELAY_MS")) delay_ms = atoi(getenv("DELAY_MS"));
    struct wl_display *dpy = wl_display_connect(0);
    struct wl_registry *r = wl_display_get_registry(dpy); wl_registry_add_listener(r, &reg_l, 0);
    wl_display_roundtrip(dpy);
    surf = wl_compositor_create_surface(comp);
    xs = xdg_wm_base_get_xdg_surface(wm, surf); xdg_surface_add_listener(xs, &xs_l, 0);
    top = xdg_surface_get_toplevel(xs); xdg_toplevel_add_listener(top, &top_l, 0);
    xdg_toplevel_set_title(top, "Slow client"); xdg_toplevel_set_app_id(top, getenv("APP_ID") ? getenv("APP_ID") : "slow-client");
    wl_surface_commit(surf);
    struct pollfd p = { wl_display_get_fd(dpy), POLLIN };
    while (1) {
        wl_display_flush(dpy);
        if (poll(&p, 1, 16) > 0) { if (wl_display_dispatch(dpy) < 0) return 1; }
        else wl_display_dispatch_pending(dpy);
        if (!configured) continue;
        if (has_pend && now() >= pend_due) {
            xdg_surface_ack_configure(xs, pend_serial); cur_w = pend_w; cur_h = pend_h; has_pend = 0;
            fprintf(stderr, "slow: acked serial %u, drawing %dx%d\n", pend_serial, cur_w, cur_h);
        }
        draw();
    }
}
