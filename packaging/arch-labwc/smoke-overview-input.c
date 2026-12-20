/* Native input/lock driver for smoke-overview.py. Private Wayland socket only. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-pointer.h"
#include "virtual-keyboard.h"
#include "session-lock.h"
#include "overview-control.h"

static struct wl_display *display;
static struct wl_seat *seat;
static struct zwlr_virtual_pointer_manager_v1 *pm;
static struct zwp_virtual_keyboard_manager_v1 *km;
static struct ext_session_lock_manager_v1 *lm;
static struct ext_session_lock_v1 *lock;
static int locked;
static struct intide_overview_manager_v1 *overview;
static struct { struct wl_output *output; char name[128]; } outputs[16];
static unsigned noutputs;
static void capabilities(void *d, struct intide_overview_manager_v1 *m, uint32_t flags) { printf("capabilities %u\n", flags); }
static void result(void *d, struct intide_overview_manager_v1 *m, uint32_t token, uint32_t status) { printf("result %u %u\n", token, status); }
static const struct intide_overview_manager_v1_listener ol = {capabilities, result};
static void geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *make, const char *model, int32_t t) {}
static void mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void output_done(void *d, struct wl_output *o) {}
static void scale(void *d, struct wl_output *o, int32_t s) {}
static void output_name(void *d, struct wl_output *o, const char *name) { snprintf(d, 128, "%s", name); }
static void description(void *d, struct wl_output *o, const char *desc) {}
static const struct wl_output_listener outputl = {geometry, mode, output_done, scale, output_name, description};
static void lock_locked(void *d, struct ext_session_lock_v1 *l) { locked = 1; }
static void lock_finished(void *d, struct ext_session_lock_v1 *l) { locked = -1; }
static const struct ext_session_lock_v1_listener ll = {lock_locked, lock_finished};
static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
#define BIND(n, t, v) if (!strcmp(iface, #t)) n = wl_registry_bind(r, name, &t##_interface, v)
	BIND(seat, wl_seat, 1);
	else BIND(pm, zwlr_virtual_pointer_manager_v1, 1);
	else BIND(km, zwp_virtual_keyboard_manager_v1, 1);
	else BIND(lm, ext_session_lock_manager_v1, 1);
	else if (!strcmp(iface, "intide_overview_manager_v1")) {
		overview = wl_registry_bind(r, name, &intide_overview_manager_v1_interface, 1);
		intide_overview_manager_v1_add_listener(overview, &ol, NULL);
	} else if (!strcmp(iface, "wl_output")) {
		assert(noutputs < 16 && ver >= 4);
		outputs[noutputs].output = wl_registry_bind(r, name, &wl_output_interface, 4);
		wl_output_add_listener(outputs[noutputs].output, &outputl, outputs[noutputs].name);
		++noutputs;
	}
#undef BIND
}
static void removed(void *d, struct wl_registry *r, uint32_t name) {}
int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	display = wl_display_connect(NULL); assert(display);
	struct wl_registry *registry = wl_display_get_registry(display);
	const struct wl_registry_listener listener = {global, removed};
	wl_registry_add_listener(registry, &listener, NULL);
	assert(wl_display_roundtrip(display) >= 0);
	assert(seat && pm && km && lm);
	struct zwlr_virtual_pointer_v1 *pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pm, seat);
	struct zwp_virtual_keyboard_v1 *keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(km, seat);
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = {.layout = "us"};
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	assert(keymap);
	char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	size_t size = strlen(text) + 1;
	int fd = memfd_create("overview-keymap", MFD_CLOEXEC); assert(fd >= 0);
	assert(write(fd, text, size) == (ssize_t)size);
	zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
	close(fd); free(text); xkb_keymap_unref(keymap); xkb_context_unref(context);
	assert(wl_display_roundtrip(display) >= 0); puts("ready");
	char command[128]; unsigned tick = 1;
	while (fgets(command, sizeof(command), stdin)) {
		unsigned x, y, w, h, key, state, button, token; int delta; char target[128];
		if (sscanf(command, "move %u %u %u %u", &x, &y, &w, &h) == 4) {
			assert(w && h); zwlr_virtual_pointer_v1_motion_absolute(pointer, tick, x, y, w, h);
		} else if (sscanf(command, "button %u %u", &button, &state) == 2) {
			zwlr_virtual_pointer_v1_button(pointer, tick, button, state);
		} else if (sscanf(command, "key %u %u", &key, &state) == 2) {
			zwp_virtual_keyboard_v1_key(keyboard, tick, key, state);
		} else if (sscanf(command, "axis %d", &delta) == 1) {
			zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
			zwlr_virtual_pointer_v1_axis_discrete(pointer, tick, WL_POINTER_AXIS_VERTICAL_SCROLL,
				wl_fixed_from_int(delta * 15), delta);
		} else if (sscanf(command, "toggle %u %127s", &token, target) == 2) {
			assert(overview); struct wl_output *output = NULL;
			if (strcmp(target, "null")) {
				for (unsigned i = 0; i < noutputs; ++i) if (!strcmp(outputs[i].name, target)) output = outputs[i].output;
				assert(output);
			}
			intide_overview_manager_v1_toggle(overview, token, output);
		} else if (!strcmp(command, "sync\n")) {
			/* Roundtrip below also dispatches pending capability/output updates. */
		} else if (!strcmp(command, "lock\n")) {
			assert(!lock); locked = 0; lock = ext_session_lock_manager_v1_lock(lm);
			ext_session_lock_v1_add_listener(lock, &ll, NULL);
			while (!locked) assert(wl_display_dispatch(display) >= 0);
			assert(locked == 1);
		} else if (!strcmp(command, "unlock\n")) {
			assert(lock && locked == 1); ext_session_lock_v1_unlock_and_destroy(lock); lock = NULL;
		} else if (!strcmp(command, "quit\n")) break;
		else { fprintf(stderr, "bad command: %s", command); return 2; }
		zwlr_virtual_pointer_v1_frame(pointer);
		assert(wl_display_roundtrip(display) >= 0);
		printf("ok %u\n", tick++);
	}
	if (lock) ext_session_lock_v1_unlock_and_destroy(lock);
	zwp_virtual_keyboard_v1_destroy(keyboard); zwlr_virtual_pointer_v1_destroy(pointer);
	assert(wl_display_roundtrip(display) >= 0); wl_display_disconnect(display);
	return 0;
}
