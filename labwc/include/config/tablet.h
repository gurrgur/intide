/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_TABLET_CONFIG_H
#define LABWC_TABLET_CONFIG_H

#include <stdint.h>
#include "config/rcxml.h"
#include "config/types.h"

/*
 * Settings for one tablet, matched by its libinput device name. Fields not
 * given in the <device> element keep labwc's defaults, not the global
 * <tablet> values. Button mappings stay global.
 */
struct tablet_device_config {
	char *device_name;
	struct tablet_config tablet;
	struct tablet_tool_config tool;
	struct wl_list link; /* rcxml.tablet_devices */
};

double tablet_get_dbl_if_positive(const char *content, const char *name);
enum lab_rotation tablet_parse_rotation(int value);
uint32_t tablet_button_from_str(const char *button);
void tablet_button_mapping_add(uint32_t from, uint32_t to);
void tablet_load_default_button_mappings(void);
uint32_t tablet_get_mapped_button(uint32_t src_button);

void tablet_config_init(struct tablet_config *tablet);
void tablet_tool_config_init(struct tablet_tool_config *tool);
struct tablet_device_config *tablet_device_config_create(void);
void tablet_device_configs_free(void);
/* The per-device entry for device_name, otherwise the global <tablet> */
const struct tablet_config *tablet_config_for_device(const char *device_name);
const struct tablet_tool_config *tablet_tool_config_for_device(const char *device_name);

#endif /* LABWC_TABLET_CONFIG_H */
