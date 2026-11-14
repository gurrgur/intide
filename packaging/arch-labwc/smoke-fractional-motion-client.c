/* Private SHM/screencopy/virtual-keyboard probe; never chooses a host socket. */
#define _GNU_SOURCE
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "layer-shell.h"
#include "screencopy.h"
#include "virtual-keyboard.h"
#include "viewporter.h"
#include "xdg-shell.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_output *output;
static struct wl_seat *seat;
static struct zwlr_layer_shell_v1 *layers;
static struct zwlr_screencopy_manager_v1 *copies;
static struct zwp_virtual_keyboard_manager_v1 *keyboards;
static struct wp_viewporter *viewporter;
static struct zwp_virtual_keyboard_v1 *keyboard;
static struct wl_surface *overlay;
static struct zwlr_screencopy_frame_v1 *frame;
static struct wl_buffer *capture_buffer;
static uint32_t *pixels;
static uint32_t width, height, stride, format, flags;
static char path[4096];
static int layer_count, damage_count;

static void global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
#define BIND(iface, var, ver) if (!strcmp(i, iface##_interface.name)) var = wl_registry_bind(r, n, &iface##_interface, ver)
    BIND(wl_compositor, compositor, 4);
    else BIND(wl_shm, shm, 1);
    else BIND(wl_output, output, 1);
    else BIND(wl_seat, seat, 1);
    else BIND(zwlr_layer_shell_v1, layers, 1);
    else BIND(zwlr_screencopy_manager_v1, copies, 3);
    else BIND(zwp_virtual_keyboard_manager_v1, keyboards, 1);
    else BIND(wp_viewporter, viewporter, 1);
#undef BIND
}
static void removed(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener registry_listener = {global, removed};
static struct wl_buffer *make_buffer(uint32_t w, uint32_t h, uint32_t s, uint32_t f, uint32_t **map) {
    size_t size = (size_t)s * h;
    int fd = memfd_create("motion-shm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size)) { perror("shm"); exit(2); }
    *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*map == MAP_FAILED) { perror("mmap"); exit(2); }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, s, f);
    wl_shm_pool_destroy(pool); close(fd);
    return b;
}
struct layer { struct wl_surface *surface; struct wp_viewport *viewport; int blue; uint32_t width, height; };
static void layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    struct layer *data = d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    if (data->width == w && data->height == h) return;
    data->width = w; data->height = h;
    wp_viewport_set_destination(data->viewport, w, h);
    uint32_t *map;
    struct wl_buffer *b = make_buffer(1, 1, 4, WL_SHM_FORMAT_ARGB8888, &map);
    *map = data->blue ? 0xff0000ff : 0;
    munmap(map, 4);
    wl_surface_attach(data->surface, b, 0, 0);
    wl_surface_damage(data->surface, 0, 0, INT_MAX, INT_MAX);
    wl_surface_commit(data->surface);
    ++layer_count;
    printf("layer %s %u %u\n", data->blue ? "background" : "transparent", w, h); fflush(stdout);
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) { fputs("layer closed\n", stderr); exit(2); }
static const struct zwlr_layer_surface_v1_listener layer_listener = {layer_configure, layer_closed};
static void make_layer(struct layer *data, int blue) {
    data->blue = blue; data->width = data->height = 0;
    data->surface = wl_compositor_create_surface(compositor);
    data->viewport = wp_viewporter_get_viewport(viewporter, data->surface);
    struct wl_region *empty = wl_compositor_create_region(compositor);
    wl_surface_set_input_region(data->surface, empty); wl_region_destroy(empty);
    struct zwlr_layer_surface_v1 *l = zwlr_layer_shell_v1_get_layer_surface(layers, data->surface, output,
        blue ? ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND : ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "fractional-motion-probe");
    zwlr_layer_surface_v1_set_anchor(l, 15);
    zwlr_layer_surface_v1_set_size(l, 0, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(l, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(l, 0);
    zwlr_layer_surface_v1_add_listener(l, &layer_listener, data);
    wl_surface_commit(data->surface);
    if (!blue) overlay = data->surface;
}
static void frame_buffer(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h, uint32_t s) {
    format = fmt; width = w; height = h; stride = s;
}
static void frame_flags(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t value) { flags = value; }
static void frame_ready(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) {
    int bgr = format == WL_SHM_FORMAT_XBGR8888 || format == WL_SHM_FORMAT_ABGR8888;
    if (!bgr && format != WL_SHM_FORMAT_XRGB8888 && format != WL_SHM_FORMAT_ARGB8888) {
        fprintf(stderr, "unsupported capture format %u\n", format); exit(2);
    }
    FILE *file = fopen(path, "wb");
    if (!file) { perror(path); exit(2); }
    fprintf(file, "P6\n%u %u\n255\n", width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t sy = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT ? height - y - 1 : y;
        uint32_t *row = (uint32_t *)((char *)pixels + sy * stride);
        for (uint32_t x = 0; x < width; ++x) {
            unsigned char rgb[] = {bgr ? row[x] : row[x] >> 16, row[x] >> 8,
                bgr ? row[x] >> 16 : row[x]};
            if (fwrite(rgb, 1, 3, file) != 3) { perror("capture write"); exit(2); }
        }
    }
    if (fclose(file)) { perror("capture close"); exit(2); }
    printf("ready %s %u %u %u %u %u %u\n", path, width, height, flags, lo, ns, damage_count); fflush(stdout);
    zwlr_screencopy_frame_v1_destroy(f); frame = NULL;
    wl_buffer_destroy(capture_buffer); munmap(pixels, (size_t)stride * height);
}
static void frame_failed(void *d, struct zwlr_screencopy_frame_v1 *f) { fputs("screencopy failed\n", stderr); exit(2); }
static void frame_damage(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    ++damage_count;
    printf("damage %u %u %u %u\n", x, y, w, h); fflush(stdout);
}
static void frame_dmabuf(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {}
static void frame_buffer_done(void *d, struct zwlr_screencopy_frame_v1 *f) {
    if (!stride || !width || !height) { fputs("no SHM capture format\n", stderr); exit(2); }
    capture_buffer = make_buffer(width, height, stride, format, &pixels);
    zwlr_screencopy_frame_v1_copy_with_damage(f, capture_buffer);
    puts("armed"); fflush(stdout);
}
static const struct zwlr_screencopy_frame_v1_listener frame_listener = {
    frame_buffer, frame_flags, frame_ready, frame_failed, frame_damage, frame_dmabuf, frame_buffer_done
};
static void tick_done(void *d, struct wl_callback *callback, uint32_t time) {
    wl_callback_destroy(callback);
    printf("tick %u\n", time); fflush(stdout);
}
static const struct wl_callback_listener tick_listener = {tick_done};
int main(void) {
    setvbuf(stdin, NULL, _IONBF, 0);
    display = wl_display_connect(NULL);
    if (!display) return 2;
    struct wl_registry *r = wl_display_get_registry(display);
    wl_registry_add_listener(r, &registry_listener, NULL); wl_display_roundtrip(display);
    if (!compositor || !shm || !output || !seat || !layers || !copies || !keyboards || !viewporter) return 2;
    keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(keyboards, seat);
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_rule_names names = {.layout = "us"};
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) return 2;
    char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    size_t size = strlen(text) + 1;
    int fd = memfd_create("motion-keymap", MFD_CLOEXEC);
    if (fd < 0 || write(fd, text, size) != (ssize_t)size) return 2;
    zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
    close(fd); free(text); xkb_keymap_unref(keymap); xkb_context_unref(ctx);
    struct layer background, transparent;
    make_layer(&background, 1); make_layer(&transparent, 0);
    while (layer_count < 2 && wl_display_dispatch(display) >= 0) {}
    puts("initialized"); fflush(stdout);
    struct pollfd fds[] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    while (wl_display_dispatch_pending(display) >= 0) {
        wl_display_flush(display);
        if (poll(fds, 2, -1) < 0) { perror("poll"); return 2; }
        if (fds[0].revents & POLLIN) if (wl_display_dispatch(display) < 0) return 2;
        if (fds[1].revents & POLLIN) {
            char command[4200]; unsigned key;
            if (!fgets(command, sizeof(command), stdin)) break;
            if (sscanf(command, "arm %4095s", path) == 1) {
                if (frame) { fputs("capture already armed\n", stderr); return 2; }
                stride = flags = damage_count = 0;
                frame = zwlr_screencopy_manager_v1_capture_output(copies, 0, output);
                zwlr_screencopy_frame_v1_add_listener(frame, &frame_listener, NULL);
            } else if (sscanf(command, "key-frame %u", &key) == 1 || sscanf(command, "key %u", &key) == 1) {
                zwp_virtual_keyboard_v1_key(keyboard, 1, key, WL_KEYBOARD_KEY_STATE_PRESSED);
                zwp_virtual_keyboard_v1_key(keyboard, 2, key, WL_KEYBOARD_KEY_STATE_RELEASED);
                if (!strncmp(command, "key-frame ", 10)) {
                    struct wl_callback *callback = wl_surface_frame(overlay);
                    wl_callback_add_listener(callback, &tick_listener, NULL);
                    wl_surface_commit(overlay); /* callback only, queued after input */
                }
                puts("key-sent"); fflush(stdout);
            } else if (!strcmp(command, "full\n")) {
                /* Same transparent pixels and geometry; damage only. */
                wl_surface_damage(overlay, 0, 0, INT_MAX, INT_MAX);
                wl_surface_commit(overlay);
                puts("full-sent"); fflush(stdout);
            } else return 2;
        }
        if (fds[1].revents & POLLHUP) break;
    }
    wl_display_disconnect(display);
    return 0;
}
