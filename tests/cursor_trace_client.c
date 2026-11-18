#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>
#include "virtual-pointer-client-protocol.h"

static struct zwlr_virtual_pointer_manager_v1 *manager;
static void global(void *data, struct wl_registry *registry, uint32_t id,
        const char *interface, uint32_t version) {
    (void)data; (void)version;
    if (!strcmp(interface, "zwlr_virtual_pointer_manager_v1"))
        manager = wl_registry_bind(registry, id, &zwlr_virtual_pointer_manager_v1_interface, 1);
}
static void removed(void *data, struct wl_registry *registry, uint32_t id) {
    (void)data; (void)registry; (void)id;
}
int main(void) {
    struct wl_display *display = wl_display_connect(NULL);
    assert(display);
    struct wl_registry *registry = wl_display_get_registry(display);
    static const struct wl_registry_listener listener = {global, removed};
    wl_registry_add_listener(registry, &listener, NULL);
    assert(wl_display_roundtrip(display) >= 0);
    assert(manager);
    struct zwlr_virtual_pointer_v1 *pointer =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, NULL);
    for (int i = 0; i < 20; ++i) {
        struct timespec stamp;
        clock_gettime(CLOCK_MONOTONIC, &stamp);
        uint32_t msec = (uint64_t)stamp.tv_sec * 1000 + stamp.tv_nsec / 1000000;
        zwlr_virtual_pointer_v1_motion_absolute(pointer, msec, 100 + i * 3, 100, 800, 600);
        zwlr_virtual_pointer_v1_motion(pointer, msec, wl_fixed_from_int(2), wl_fixed_from_int(1));
        zwlr_virtual_pointer_v1_frame(pointer);
        assert(wl_display_roundtrip(display) >= 0);
        struct timespec delay = {.tv_nsec = 5000000};
        nanosleep(&delay, NULL);
    }
    zwlr_virtual_pointer_v1_destroy(pointer);
    zwlr_virtual_pointer_manager_v1_destroy(manager);
    assert(wl_display_roundtrip(display) >= 0);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return 0;
}
