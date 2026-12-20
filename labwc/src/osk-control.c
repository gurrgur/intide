// SPDX-License-Identifier: GPL-2.0-only
#include <stdlib.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/util/log.h>
#include "common/mem.h"
#include "input/ime.h"
#include "labwc.h"
#include "osk-control.h"
#include "intide-osk-v1-protocol.h"

/* A text field focused this long after the press still counts as tapped */
#define TAP_TIMEOUT_MS 1000

static struct wl_global *osk_global;
static struct wl_list resources;

static struct {
	struct wl_client *client; /* NULL: no press pending */
	char *output;
	int64_t time_ms;
} press;

/* The text input the keyboard was shown for; its end hides it */
static struct wlr_text_input_v3 *shown_input;

static int64_t
now_ms(void)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void
osk_control_press(struct wlr_surface *surface, double lx, double ly)
{
	struct wlr_output *output =
		wlr_output_layout_output_at(server.output_layout, lx, ly);
	free(press.output);
	press.output = NULL;
	press.client = NULL;
	if (!surface || !output || wl_list_empty(&resources)) {
		return;
	}
	press.client = wl_resource_get_client(surface->resource);
	press.output = xstrdup(output->name);
	press.time_ms = now_ms();
}

void
osk_control_text_input(struct wlr_text_input_v3 *input, bool enabled)
{
	struct wl_resource *resource;
	if (!enabled) {
		if (input == shown_input) {
			shown_input = NULL;
			wl_resource_for_each(resource, &resources) {
				intide_osk_v1_send_hide(resource);
			}
		}
		return;
	}
	if (!press.client || !press.output || !input->focused_surface
			|| wl_resource_get_client(input->resource) != press.client
			|| now_ms() - press.time_ms > TAP_TIMEOUT_MS) {
		return;
	}
	/* Once per press */
	press.client = NULL;
	shown_input = input;
	wl_resource_for_each(resource, &resources) {
		intide_osk_v1_send_show(resource, press.output);
	}
}

bool
osk_control_active(void)
{
	return osk_global && !wl_list_empty(&resources);
}

static void
handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static const struct intide_osk_v1_interface implementation = {
	.destroy = handle_destroy,
};

static void
unlink_resource(struct wl_resource *resource)
{
	wl_list_remove(wl_resource_get_link(resource));
	/* Not while shutting down: the seat goes too */
	if (osk_global) {
		input_method_relay_update_focus(server.seat.input_method_relay);
	}
}

static void
bind_osk(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource =
		wl_resource_create(client, &intide_osk_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &implementation, NULL, unlink_resource);
	wl_list_insert(&resources, wl_resource_get_link(resource));
	input_method_relay_update_focus(server.seat.input_method_relay);
}

void
osk_control_init(void)
{
	wl_list_init(&resources);
	osk_global = wl_global_create(server.wl_display, &intide_osk_v1_interface,
		1, NULL, bind_osk);
	if (!osk_global) {
		wlr_log(WLR_ERROR, "failed to advertise the touch keyboard protocol");
	}
}

void
osk_control_finish(void)
{
	if (osk_global) {
		wl_global_destroy(osk_global);
		osk_global = NULL;
	}
	free(press.output);
	press.output = NULL;
	press.client = NULL;
	shown_input = NULL;
}
