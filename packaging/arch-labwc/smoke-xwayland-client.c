/* Isolated regression client: paints its own blue caption; Motif says no SSD. */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/xcb.h>

static xcb_atom_t atom(xcb_connection_t *c, const char *name)
{
	xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(c,
		xcb_intern_atom(c, 0, strlen(name), name), NULL);
	if (!reply) exit(2);
	xcb_atom_t value = reply->atom;
	free(reply);
	return value;
}

static void draw(xcb_connection_t *c, xcb_window_t window, xcb_gcontext_t gc,
		uint16_t width, uint16_t height)
{
	xcb_clear_area(c, 0, window, 0, 0, width, height);
	xcb_rectangle_t caption = {0, 0, width, height < 24 ? height : 24};
	xcb_poly_fill_rectangle(c, window, gc, 1, &caption);
	xcb_flush(c);
	free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));
}

int main(void)
{
	int screen_number;
	xcb_connection_t *c = xcb_connect(NULL, &screen_number);
	if (xcb_connection_has_error(c)) return 1;
	xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(c));
	for (int i = 0; i < screen_number; ++i) xcb_screen_next(&it);
	xcb_screen_t *screen = it.data;
	xcb_gcontext_t gc = xcb_generate_id(c);
	xcb_window_t window = xcb_generate_id(c);
	uint32_t values[] = {0x00ff00, XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY};
	xcb_create_window(c, XCB_COPY_FROM_PARENT, window, screen->root,
		200, 200, 600, 300, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
		XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
	const char class[] = "outline-xcb\0OutlineXcb\0";
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS,
		XCB_ATOM_STRING, 8, sizeof(class) - 1, class);
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME,
		XCB_ATOM_STRING, 8, 10, "OutlineXcb");
	uint32_t wm_hints[9] = {1, 1}; /* InputHint */
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_HINTS,
		XCB_ATOM_WM_HINTS, 32, 9, wm_hints);
	uint32_t size_hints[18] = {8, 0, 0, 600, 300}; /* PSize */
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NORMAL_HINTS,
		XCB_ATOM_WM_SIZE_HINTS, 32, 18, size_hints);
	xcb_atom_t type = atom(c, "_NET_WM_WINDOW_TYPE");
	xcb_atom_t normal = atom(c, "_NET_WM_WINDOW_TYPE_NORMAL");
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, type, XCB_ATOM_ATOM, 32, 1, &normal);
	xcb_atom_t motif = atom(c, "_MOTIF_WM_HINTS");
	uint32_t hints[] = {2, 0, 0, 0, 0};
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, motif, motif, 32, 5, hints);
	uint32_t blue = 0x0000ff;
	xcb_create_gc(c, gc, window, XCB_GC_FOREGROUND, &blue);
	xcb_atom_t state = atom(c, "_NET_WM_STATE");
	xcb_atom_t fullscreen = atom(c, "_NET_WM_STATE_FULLSCREEN");
	xcb_map_window(c, window);
	xcb_flush(c);
	printf("window %u\n", window);
	fflush(stdout);
	uint16_t width = 600, height = 300;
	struct pollfd fds[] = {{0, POLLIN, 0}, {xcb_get_file_descriptor(c), POLLIN, 0}};
	for (;;) {
		xcb_generic_event_t *event;
		while ((event = xcb_poll_for_event(c))) {
			switch (event->response_type & 0x7f) {
			case XCB_CONFIGURE_NOTIFY: {
				xcb_configure_notify_event_t *configure = (void *)event;
				width = configure->width;
				height = configure->height;
				fprintf(stderr, "configure %ux%u\n", width, height);
				draw(c, window, gc, width, height);
				break;
			}
			case XCB_EXPOSE:
				draw(c, window, gc, width, height);
				break;
			}
			free(event);
		}
		if (xcb_connection_has_error(c) || poll(fds, 2, -1) < 0) break;
		if (fds[0].revents & (POLLIN | POLLHUP)) {
			char command[80];
			if (!fgets(command, sizeof(command), stdin)) break;
			fprintf(stderr, "command %s", command);
			if (!strncmp(command, "fullscreen ", 11)) {
				xcb_client_message_event_t message = {
					.response_type = XCB_CLIENT_MESSAGE, .format = 32,
					.window = window, .type = state,
					.data.data32 = {!strcmp(command, "fullscreen on\n"), fullscreen, 0, 1, 0},
				};
				xcb_send_event(c, 0, screen->root,
					XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
					(const char *)&message);
			} else if (!strncmp(command, "decorations ", 12)) {
				hints[2] = !strcmp(command, "decorations on\n");
				xcb_change_property(c, XCB_PROP_MODE_REPLACE, window,
					motif, motif, 32, 5, hints);
			} else return 3;
			xcb_flush(c);
			free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));
			puts("ok");
			fflush(stdout);
		}
	}
	xcb_disconnect(c);
	return 0;
}
