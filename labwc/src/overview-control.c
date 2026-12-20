// SPDX-License-Identifier: GPL-2.0-only
#include <stdbool.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output.h>
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "overview.h"
#include "overview-control.h"
#include "intide-overview-v1-protocol.h"

struct overview_client {
	struct wl_list link;
	struct wl_resource *resource;
};

static struct wl_global *control_global;
static struct wl_list clients;

static unsigned int
capabilities(void)
{
	return (overview_available() ? INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_OVERVIEW : 0)
		| (rc.overview_enabled && overview_available()
			? INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_ENABLED : 0);
}

static void
destroy_resource(struct wl_resource *resource)
{
	struct overview_client *client = wl_resource_get_user_data(resource);
	wl_list_remove(&client->link);
	free(client);
}

static void
handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	(void)client;
	wl_resource_destroy(resource);
}

static void
handle_toggle(struct wl_client *client, struct wl_resource *resource,
		uint32_t token, struct wl_resource *output_resource)
{
	(void)client;
	uint32_t status;
	struct output *output = output_resource
		? output_from_wlr_output(wlr_output_from_resource(output_resource))
		: output_nearest_to_cursor();

	/* Keep protocol requests subject to the same policy as local input. */
	if (!rc.overview_enabled || !overview_available()) {
		status = INTIDE_OVERVIEW_MANAGER_V1_STATUS_UNAVAILABLE;
	} else if (!overview_input_allowed()) {
		status = INTIDE_OVERVIEW_MANAGER_V1_STATUS_INHIBITED;
	} else if (!output || !output_is_usable(output)) {
		status = INTIDE_OVERVIEW_MANAGER_V1_STATUS_INVALID_OUTPUT;
	} else {
		status = overview_toggle(output) ? INTIDE_OVERVIEW_MANAGER_V1_STATUS_SUCCESS
			: INTIDE_OVERVIEW_MANAGER_V1_STATUS_FAILED;
	}
	intide_overview_manager_v1_send_result(resource, token, status);
}

static const struct intide_overview_manager_v1_interface implementation = {
	.destroy = handle_destroy,
	.toggle = handle_toggle,
};

static void
bind_control(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	(void)data;
	struct overview_client *entry = calloc(1, sizeof(*entry));
	if (!entry) {
		wl_client_post_no_memory(client);
		return;
	}
	entry->resource = wl_resource_create(client,
		&intide_overview_manager_v1_interface, version, id);
	if (!entry->resource) {
		free(entry);
		wl_client_post_no_memory(client);
		return;
	}
	wl_list_insert(&clients, &entry->link);
	wl_resource_set_implementation(entry->resource, &implementation, entry,
		destroy_resource);
	intide_overview_manager_v1_send_capabilities(entry->resource, capabilities());
}

void
overview_control_init(void)
{
	wl_list_init(&clients);
	control_global = wl_global_create(server.wl_display,
		&intide_overview_manager_v1_interface, 1, NULL, bind_control);
	if (!control_global) {
		wlr_log(WLR_ERROR, "failed to advertise overview control");
	}
}

void
overview_control_update(void)
{
	if (!control_global) {
		return;
	}
	struct overview_client *client;
	wl_list_for_each(client, &clients, link) {
		intide_overview_manager_v1_send_capabilities(client->resource, capabilities());
	}
}

void
overview_control_finish(void)
{
	if (!control_global) {
		return;
	}
	wl_global_destroy(control_global);
	control_global = NULL;
	struct overview_client *client, *tmp;
	wl_list_for_each_safe(client, tmp, &clients, link) {
		intide_overview_manager_v1_send_capabilities(client->resource, 0);
		wl_resource_destroy(client->resource);
	}
}
