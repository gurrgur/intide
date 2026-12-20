// SPDX-License-Identifier: GPL-2.0-only
/*
 * Synthetic input for scripted performance scenarios (intide-perf), through
 * the virtual keyboard and virtual pointer protocols:
 *
 *   labwc-intide-input key [MODIFIER...] KEY      press and release a combo
 *   labwc-intide-input switcher ROUNDS HOLD_MS     Alt+Tab, holding Alt HOLD_MS
 *   labwc-intide-input move X Y                   absolute pointer position
 *   labwc-intide-input click X Y                  left click at X Y
 *   labwc-intide-input drag X1 Y1 X2 Y2 MS [alt|alt-right]
 *                                               press, move in 4 ms steps, release;
 *                                               alt: hold Alt (move a window anywhere),
 *                                               alt-right: Alt + right button (resize)
 *   labwc-intide-input capture SECONDS            capture the output repeatedly into one
 *                                               reused shm buffer (wlr-screencopy), like
 *                                               a screencast; prints frames to stdout
 *
 * Coordinates are output-layout pixels of a single output whose size is
 * given by INTIDE_INPUT_SIZE=WxH (default 1920x1080). Keys are evdev names
 * without the KEY_ prefix in lower case, e.g. "tab", "up", "leftmeta".
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

static struct wl_display *display;
static struct wl_seat *seat;
static struct zwp_virtual_keyboard_manager_v1 *keyboard_manager;
static struct zwlr_virtual_pointer_manager_v1 *pointer_manager;
static struct zwlr_screencopy_manager_v1 *screencopy_manager;
static struct wl_shm *shm;
static struct wl_output *output;
static struct zwp_virtual_keyboard_v1 *keyboard;
static struct zwlr_virtual_pointer_v1 *pointer;
static struct xkb_keymap *keymap;
static int width = 1920, height = 1080;

static void
handle_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version)
{
	if (!strcmp(interface, wl_seat_interface.name)) {
		seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	} else if (!strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name)) {
		keyboard_manager = wl_registry_bind(registry, name,
			&zwp_virtual_keyboard_manager_v1_interface, 1);
	} else if (!strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name)) {
		pointer_manager = wl_registry_bind(registry, name,
			&zwlr_virtual_pointer_manager_v1_interface, 1);
	} else if (!strcmp(interface, zwlr_screencopy_manager_v1_interface.name)) {
		screencopy_manager = wl_registry_bind(registry, name,
			&zwlr_screencopy_manager_v1_interface, 1);
	} else if (!strcmp(interface, wl_shm_interface.name)) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (!strcmp(interface, wl_output_interface.name) && !output) {
		output = wl_registry_bind(registry, name, &wl_output_interface, 1);
	}
}

static void
handle_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
}

static const struct wl_registry_listener registry_listener = {
	.global = handle_global,
	.global_remove = handle_global_remove,
};

static uint32_t
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void
sleep_ms(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

static const struct { const char *name; int code; } keys[] = {
	{ "tab", KEY_TAB }, { "escape", KEY_ESC }, { "enter", KEY_ENTER },
	{ "space", KEY_SPACE }, { "up", KEY_UP }, { "down", KEY_DOWN },
	{ "left", KEY_LEFT }, { "right", KEY_RIGHT }, { "w", KEY_W },
	{ "f9", KEY_F9 }, { "f11", KEY_F11 }, { "leftmeta", KEY_LEFTMETA },
	{ "leftalt", KEY_LEFTALT }, { "leftctrl", KEY_LEFTCTRL },
	{ "leftshift", KEY_LEFTSHIFT },
};

static int
key_code(const char *name)
{
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (!strcasecmp(keys[i].name, name)) {
			return keys[i].code;
		}
	}
	fprintf(stderr, "unknown key: %s\n", name);
	exit(2);
}

/* xkb modifier mask of a modifier key code, 0 for other keys */
static uint32_t
modifier_mask(int code)
{
	const char *name = code == KEY_LEFTMETA ? XKB_MOD_NAME_LOGO
		: code == KEY_LEFTALT ? XKB_MOD_NAME_ALT
		: code == KEY_LEFTCTRL ? XKB_MOD_NAME_CTRL
		: code == KEY_LEFTSHIFT ? XKB_MOD_NAME_SHIFT : NULL;
	return name ? 1u << xkb_keymap_mod_get_index(keymap, name) : 0;
}

static void
setup_keyboard(void)
{
	keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
		keyboard_manager, seat);
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = { .layout = "us" };
	keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	size_t size = strlen(text) + 1;
	FILE *file = tmpfile();
	fwrite(text, 1, size, file);
	fflush(file);
	zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
		fileno(file), size);
	wl_display_roundtrip(display);
	free(text);
	sleep_ms(50);
}

static void
key(int code, bool pressed, uint32_t *mods)
{
	zwp_virtual_keyboard_v1_key(keyboard, now_ms(), code,
		pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
	uint32_t mask = modifier_mask(code);
	if (mask) {
		*mods = pressed ? *mods | mask : *mods & ~mask;
		zwp_virtual_keyboard_v1_modifiers(keyboard, *mods, 0, 0, 0);
	}
	wl_display_flush(display);
}

static void
pointer_move(int x, int y)
{
	zwlr_virtual_pointer_v1_motion_absolute(pointer, now_ms(), x, y, width, height);
	zwlr_virtual_pointer_v1_frame(pointer);
	wl_display_flush(display);
}

static int button = BTN_LEFT;

static void
pointer_button(bool pressed)
{
	zwlr_virtual_pointer_v1_button(pointer, now_ms(), button,
		pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
	zwlr_virtual_pointer_v1_frame(pointer);
	wl_display_flush(display);
}

/* One shm buffer, created on the first frame and reused like a screencast */
static struct {
	struct wl_buffer *buffer;
	uint32_t format, width, height, stride;
	int state; /* 0 pending, 1 ready, -1 failed */
} capture;

static void
handle_capture_buffer(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t format, uint32_t w, uint32_t h, uint32_t stride)
{
	if (capture.buffer && (format != capture.format || w != capture.width
			|| h != capture.height || stride != capture.stride)) {
		wl_buffer_destroy(capture.buffer);
		capture.buffer = NULL;
	}
	if (!capture.buffer) {
		size_t size = (size_t)stride * h;
		int fd = memfd_create("labwc-intide-capture", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, size) < 0) {
			perror("shm");
			exit(1);
		}
		struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
		capture.buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, format);
		wl_shm_pool_destroy(pool);
		close(fd);
		capture.format = format;
		capture.width = w;
		capture.height = h;
		capture.stride = stride;
	}
	zwlr_screencopy_frame_v1_copy(frame, capture.buffer);
}

static void
handle_capture_flags(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t flags)
{
}

static void
handle_capture_ready(void *data, struct zwlr_screencopy_frame_v1 *frame,
		uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec)
{
	capture.state = 1;
}

static void
handle_capture_failed(void *data, struct zwlr_screencopy_frame_v1 *frame)
{
	capture.state = -1;
}

static const struct zwlr_screencopy_frame_v1_listener capture_listener = {
	.buffer = handle_capture_buffer,
	.flags = handle_capture_flags,
	.ready = handle_capture_ready,
	.failed = handle_capture_failed,
};

static int
capture_output(int seconds)
{
	if (!screencopy_manager || !shm || !output) {
		fprintf(stderr, "compositor lacks wlr-screencopy\n");
		return 1;
	}
	uint32_t end = now_ms() + seconds * 1000;
	int frames = 0;
	while (now_ms() < end) {
		struct zwlr_screencopy_frame_v1 *frame =
			zwlr_screencopy_manager_v1_capture_output(screencopy_manager, 0, output);
		zwlr_screencopy_frame_v1_add_listener(frame, &capture_listener, NULL);
		capture.state = 0;
		while (capture.state == 0 && wl_display_dispatch(display) >= 0) {
		}
		zwlr_screencopy_frame_v1_destroy(frame);
		if (capture.state < 0) {
			fprintf(stderr, "capture failed\n");
			return 1;
		}
		frames++;
	}
	printf("%d\n", frames);
	return 0;
}

static int
usage(void)
{
	fprintf(stderr, "usage: labwc-intide-input key [MOD...] KEY | switcher ROUNDS HOLD_MS"
		" | move X Y | click X Y | drag X1 Y1 X2 Y2 MS [alt|alt-right]"
		" | capture SECONDS\n");
	return 2;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		return usage();
	}
	const char *size = getenv("INTIDE_INPUT_SIZE");
	if (size && sscanf(size, "%dx%d", &width, &height) != 2) {
		return usage();
	}
	display = wl_display_connect(NULL);
	if (!display) {
		fprintf(stderr, "cannot connect to the Wayland display\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!strcmp(argv[1], "capture") && argc == 3) {
		return capture_output(atoi(argv[2]));
	}
	if (!seat || !keyboard_manager || !pointer_manager) {
		fprintf(stderr, "compositor lacks virtual keyboard/pointer support\n");
		return 1;
	}
	const char *command = argv[1];
	uint32_t mods = 0;
	if (!strcmp(command, "key") && argc >= 3) {
		setup_keyboard();
		for (int i = 2; i < argc; i++) {
			key(key_code(argv[i]), true, &mods);
			sleep_ms(10);
		}
		for (int i = argc - 1; i >= 2; i--) {
			key(key_code(argv[i]), false, &mods);
			sleep_ms(10);
		}
	} else if (!strcmp(command, "switcher") && argc == 4) {
		setup_keyboard();
		int rounds = atoi(argv[2]), hold = atoi(argv[3]);
		for (int i = 0; i < rounds; i++) {
			key(KEY_LEFTALT, true, &mods);
			key(KEY_TAB, true, &mods);
			key(KEY_TAB, false, &mods);
			sleep_ms(hold);
			key(KEY_LEFTALT, false, &mods);
			sleep_ms(hold);
		}
	} else if (argc >= 4 && (!strcmp(command, "move") || !strcmp(command, "click")
			|| !strcmp(command, "drag"))) {
		pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
			pointer_manager, seat);
		int x = atoi(argv[2]), y = atoi(argv[3]);
		pointer_move(x, y);
		sleep_ms(30);
		if (!strcmp(command, "click")) {
			pointer_button(true);
			sleep_ms(40);
			pointer_button(false);
		} else if (!strcmp(command, "drag") && (argc == 7 || argc == 8)) {
			int x2 = atoi(argv[4]), y2 = atoi(argv[5]), ms = atoi(argv[6]);
			bool alt = argc == 8;
			if (alt) {
				if (strcmp(argv[7], "alt") && strcmp(argv[7], "alt-right")) {
					return usage();
				}
				button = strcmp(argv[7], "alt-right") ? BTN_LEFT : BTN_RIGHT;
				setup_keyboard();
				key(KEY_LEFTALT, true, &mods);
				sleep_ms(20);
			}
			pointer_button(true);
			int steps = ms / 4 > 0 ? ms / 4 : 1;
			for (int i = 1; i <= steps; i++) {
				pointer_move(x + (x2 - x) * i / steps, y + (y2 - y) * i / steps);
				sleep_ms(4);
			}
			pointer_button(false);
			if (alt) {
				sleep_ms(20);
				key(KEY_LEFTALT, false, &mods);
			}
		} else if (strcmp(command, "move")) {
			return usage();
		}
	} else {
		return usage();
	}
	wl_display_roundtrip(display);
	sleep_ms(30);
	wl_display_disconnect(display);
	return 0;
}
