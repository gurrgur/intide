/* Protocol checkerboard client for fractional-scale sharpness checks. */
#define _GNU_SOURCE
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "fractional-scale-v1.h"
#include "viewporter.h"
#include "xdg-decoration.h"

static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *fsm;
static struct zxdg_decoration_manager_v1 *decorations;
static struct wl_surface *surface, *content;
static struct wp_viewport *viewport;
static struct xdg_surface *xsurface;
static int width, height, configured, subsurface, ml, mt, mr, mb;
static uint32_t scale120 = 120;
static unsigned generation;

static void global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    if (!strcmp(i, "wl_compositor")) compositor = wl_registry_bind(r, n, &wl_compositor_interface, 4);
    else if (!strcmp(i, "wl_subcompositor")) subcompositor = wl_registry_bind(r, n, &wl_subcompositor_interface, 1);
    else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
    else if (!strcmp(i, "wp_viewporter")) viewporter = wl_registry_bind(r, n, &wp_viewporter_interface, 1);
    else if (!strcmp(i, "wp_fractional_scale_manager_v1")) fsm = wl_registry_bind(r, n, &wp_fractional_scale_manager_v1_interface, 1);
    else if (!strcmp(i, "zxdg_decoration_manager_v1")) decorations = wl_registry_bind(r, n, &zxdg_decoration_manager_v1_interface, 1);
}
static void removed(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener registry_listener = {global, removed};
static void release(void *d, struct wl_buffer *b) { wl_buffer_destroy(b); }
static const struct wl_buffer_listener buffer_listener = {release};

static struct wl_buffer *buffer(int w, int h, uint32_t **pixels) {
    size_t size = (size_t)w * h * 4;
    int fd = memfd_create("fractional-smoke", 0);
    if (fd < 0 || ftruncate(fd, size)) { perror("shm"); exit(2); }
    *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*pixels == MAP_FAILED) { perror("mmap"); exit(2); }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b, &buffer_listener, NULL);
    return b;
}
static void attach(struct wl_surface *s, struct wl_buffer *b, int w, int h, uint32_t *px) {
    munmap(px, (size_t)w * h * 4);
    wl_surface_attach(s, b, 0, 0);
    wl_surface_damage_buffer(s, 0, 0, w, h);
    wl_surface_commit(s);
}
static void draw(void) {
    double scale = scale120 / 120.0;
    int sw = width + ml + mr, sh = height + mt + mb;
    int bw = lround((subsurface ? width : sw) * scale);
    int bh = lround((subsurface ? height : sh) * scale);
    int x0 = subsurface ? 0 : lround(ml * scale);
    int y0 = subsurface ? 0 : lround(mt * scale);
    int cw = lround(width * scale), ch = lround(height * scale);
    if (x0 + cw > bw) cw = bw - x0;
    if (y0 + ch > bh) ch = bh - y0;
    uint32_t *px;
    struct wl_buffer *b = buffer(bw, bh, &px);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x)
            px[y * bw + x] = x < x0 || y < y0 || x >= x0 + cw || y >= y0 + ch ? 0 :
                (((x + y + generation) & 1) ? 0xfff0f0f0 : 0xff101010);
    wp_viewport_set_destination(viewport, subsurface ? width : sw, subsurface ? height : sh);
    xdg_surface_set_window_geometry(xsurface, ml, mt, width, height);
    attach(content, b, bw, bh, px);
    if (subsurface) {
        b = buffer(sw * 2, sh * 2, &px);
        for (int y = 0; y < sh * 2; ++y)
            for (int x = 0; x < sw * 2; ++x) {
                int lx = x / 2, ly = y / 2;
                int outer = lx >= ml - 1 && ly >= mt - 1 && lx < ml + width + 1 && ly < mt + height + 1;
                int inner = lx >= ml && ly >= mt && lx < ml + width && ly < mt + height;
                px[y * sw * 2 + x] = outer && !inner ? 0xff00ff00 : 0;
            }
        wl_surface_set_buffer_scale(surface, 2);
        attach(surface, b, sw * 2, sh * 2, px);
    }
    printf("{\"scale120\":%u,\"logical\":[%d,%d],\"surface\":[%d,%d],\"buffer\":[%d,%d],\"source\":[%d,%d,%d,%d],\"margins\":[%d,%d,%d,%d],\"subsurface\":%d,\"generation\":%u}\n",
        scale120, width, height, sw, sh, bw, bh, x0, y0, cw, ch, ml, mt, mr, mb, subsurface, generation);
    fflush(stdout);
}
static void preferred(void *d, struct wp_fractional_scale_v1 *f, uint32_t s) {
    scale120 = s;
    printf("{\"preferred_scale120\":%u}\n", s);
    fflush(stdout);
    if (configured) draw();
}
static const struct wp_fractional_scale_v1_listener scale_listener = {preferred};
static void ping(void *d, struct xdg_wm_base *b, uint32_t s) { xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wm_listener = {ping};
static void configure(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    configured = 1;
    draw();
}
static const struct xdg_surface_listener surface_listener = {configure};
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *a) {
    if (w > 0) width = w;
    if (h > 0) height = h;
}
static void close_window(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener top_listener = {top_configure, close_window};
static void decoration_configure(void *d, struct zxdg_toplevel_decoration_v1 *o, uint32_t mode) {}
static const struct zxdg_toplevel_decoration_v1_listener decoration_listener = {decoration_configure};

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
    wl_callback_destroy(callback);
    printf("{\"frame_generation\":%u,\"time_ms\":%u}\n", (unsigned)(uintptr_t)data, time);
    fflush(stdout);
}
static const struct wl_callback_listener frame_listener = {frame_done};

int main(int argc, char **argv) {
    if (argc != 5) return 2;
    width = atoi(argv[2]); height = atoi(argv[3]);
    if (width < 32 || height < 32 || width > 1000 || height > 1000) return 2;
    subsurface = !strcmp(argv[4], "subsurface");
    if (subsurface || !strcmp(argv[4], "margin") || !strcmp(argv[4], "outline")) {
        ml = 13; mt = 11; mr = 17; mb = 19;
    }
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return 2;
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !subcompositor || !shm || !wm || !viewporter || !fsm || !decorations) return 3;
    xdg_wm_base_add_listener(wm, &wm_listener, NULL);
    surface = wl_compositor_create_surface(compositor);
    content = surface;
    if (subsurface) {
        content = wl_compositor_create_surface(compositor);
        struct wl_subsurface *sub = wl_subcompositor_get_subsurface(subcompositor, content, surface);
        wl_subsurface_set_position(sub, ml, mt);
    }
    viewport = wp_viewporter_get_viewport(viewporter, content);
    struct wp_fractional_scale_v1 *fs = wp_fractional_scale_manager_v1_get_fractional_scale(fsm, content);
    wp_fractional_scale_v1_add_listener(fs, &scale_listener, NULL);
    xsurface = xdg_wm_base_get_xdg_surface(wm, surface);
    xdg_surface_add_listener(xsurface, &surface_listener, NULL);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(xsurface);
    xdg_toplevel_add_listener(top, &top_listener, NULL);
    xdg_toplevel_set_app_id(top, argv[1]);
    struct zxdg_toplevel_decoration_v1 *dec = zxdg_decoration_manager_v1_get_toplevel_decoration(decorations, top);
    zxdg_toplevel_decoration_v1_add_listener(dec, &decoration_listener, NULL);
    zxdg_toplevel_decoration_v1_set_mode(dec, !strcmp(argv[4], "ssd") ?
        ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    wl_surface_commit(surface);
    if (!getenv("CHECKER_COMMANDS")) {
        while (wl_display_dispatch(display) >= 0) {}
        return 1;
    }
    setvbuf(stdin, NULL, _IONBF, 0);
    struct pollfd fds[] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    while (wl_display_dispatch_pending(display) >= 0) {
        wl_display_flush(display);
        if (poll(fds, 2, -1) < 0) return 2;
        if (fds[0].revents & POLLIN) if (wl_display_dispatch(display) < 0) return 2;
        if (fds[1].revents & POLLIN) {
            char command[32];
            if (!fgets(command, sizeof(command), stdin)) break;
            if (strcmp(command, "redraw\n")) return 2;
            ++generation;
            struct wl_callback *callback = wl_surface_frame(surface);
            wl_callback_add_listener(callback, &frame_listener, (void *)(uintptr_t)generation);
            draw();
        }
        if (fds[1].revents & POLLHUP) break;
    }
    return 0;
}
