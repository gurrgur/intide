/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WINDOW_RULES_H
#define LABWC_WINDOW_RULES_H

#include <stdbool.h>
#include <wayland-util.h>
#include "config/types.h"
#include "theme.h"

enum window_rule_event {
	LAB_WINDOW_RULE_EVENT_ON_FIRST_MAP = 0,
};

enum property {
	LAB_PROP_UNSPECIFIED = 0,
	LAB_PROP_UNSET,
	LAB_PROP_FALSE,
	LAB_PROP_TRUE,
};

/*
 * 'identifier' represents:
 *   - 'app_id' for native Wayland windows
 *   - 'WM_CLASS' for XWayland clients
 */
/* <windowRule allowTearing="">: when the app's window may tear */
enum window_rule_tearing {
	LAB_RULE_TEARING_UNSPECIFIED = 0, /* "default": <core><allowTearing> */
	LAB_RULE_TEARING_NO,
	LAB_RULE_TEARING_FULLSCREEN, /* active and fullscreen, asked or not */
	LAB_RULE_TEARING_ALWAYS, /* active, fullscreen or not */
};

struct window_rule {
	char *identifier;
	char *title;
	enum lab_window_type window_type;
	char *sandbox_engine;
	char *sandbox_app_id;
	bool match_once;

	enum window_rule_event event;
	struct wl_list actions;

	enum property server_decoration;
	enum property outline_frame;
	enum property skip_taskbar;
	enum property skip_window_switcher;
	enum property ignore_focus_request;
	enum property ignore_configure_request;
	enum property fixed_position;
	enum property icon_prefer_client;
	enum property allow_always_on_top;
	enum property adaptive_sync;
	enum window_rule_tearing allow_tearing;
	enum theme_variant titlebar_theme; /* DEFAULT: unspecified */
	double touchpad_scroll_factor; /* 0: unspecified */
	int outline_radius; /* -1: unspecified */

	struct wl_list link; /* struct rcxml.window_rules */
};

struct view;

void window_rules_apply(struct view *view, enum window_rule_event event);
enum property window_rules_get_property(struct view *view, const char *property);
/* The titlebarTheme of the last matching rule that sets one */
enum theme_variant window_rules_get_titlebar_theme(struct view *view);
/* The touchpadScrollFactor of the last matching rule that sets one, else 1 */
double window_rules_get_touchpad_scroll_factor(struct view *view);
/* The outlineRadius of the last matching rule that sets one, else -1 */
int window_rules_get_outline_radius(struct view *view);
enum window_rule_tearing window_rules_get_tearing(struct view *view);

#endif /* LABWC_WINDOW_RULES_H */
