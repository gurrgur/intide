// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "window-rules.h"
#include <assert.h>
#include <stdbool.h>
#include <strings.h>
#include "action.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "view.h"

static bool
other_instances_exist(struct view *self, struct view_query *query)
{
	struct wl_list *views = &server.views;
	struct view *view;

	wl_list_for_each(view, views, link) {
		if (view != self && view_matches_query(view, query)) {
			return true;
		}
	}
	return false;
}

static bool
view_matches_rule(struct window_rule *rule, struct view *view)
{
	struct view_query query = {
		.identifier = rule->identifier,
		.title = rule->title,
		.window_type = rule->window_type,
		.sandbox_engine = rule->sandbox_engine,
		.sandbox_app_id = rule->sandbox_app_id,
		/* Must be synced with view_query_create() */
		.maximized = VIEW_AXIS_INVALID,
		.decoration = LAB_SSD_MODE_INVALID,
	};

	if (rule->match_once && other_instances_exist(view, &query)) {
		return false;
	}

	return view_matches_query(view, &query);
}

void
window_rules_apply(struct view *view, enum window_rule_event event)
{
	struct window_rule *rule;
	wl_list_for_each(rule, &rc.window_rules, link) {
		if (rule->event != event) {
			continue;
		}
		if (view_matches_rule(rule, view)) {
			actions_run(view, &rule->actions, NULL);
		}
	}
}

enum theme_variant
window_rules_get_titlebar_theme(struct view *view)
{
	struct window_rule *rule;
	wl_list_for_each_reverse(rule, &rc.window_rules, link) {
		if (rule->titlebar_theme && view_matches_rule(rule, view)) {
			return rule->titlebar_theme;
		}
	}
	return THEME_VARIANT_DEFAULT;
}

double
window_rules_get_touchpad_scroll_factor(struct view *view)
{
	struct window_rule *rule;
	wl_list_for_each_reverse(rule, &rc.window_rules, link) {
		if (rule->touchpad_scroll_factor > 0 && view_matches_rule(rule, view)) {
			return rule->touchpad_scroll_factor;
		}
	}
	return 1.0;
}

enum window_rule_tearing
window_rules_get_tearing(struct view *view)
{
	struct window_rule *rule;
	wl_list_for_each_reverse(rule, &rc.window_rules, link) {
		if (rule->allow_tearing && view_matches_rule(rule, view)) {
			return rule->allow_tearing;
		}
	}
	return LAB_RULE_TEARING_UNSPECIFIED;
}

int
window_rules_get_outline_radius(struct view *view)
{
	struct window_rule *rule;
	wl_list_for_each_reverse(rule, &rc.window_rules, link) {
		if (rule->outline_radius >= 0 && view_matches_rule(rule, view)) {
			return rule->outline_radius;
		}
	}
	return -1;
}

enum property
window_rules_get_property(struct view *view, const char *property)
{
	assert(property);

	/*
	 * We iterate in reverse here because later items in list have higher
	 * priority. For example, in the config below we want the return value
	 * for foot's "serverDecoration" property to be "default".
	 *
	 *     <windowRules>
	 *       <windowRule identifier="*" serverDecoration="no" />
	 *       <windowRule identifier="foot" serverDecoration="default" />
	 *     </windowRules>
	 */
	struct window_rule *rule;
	wl_list_for_each_reverse(rule, &rc.window_rules, link) {
		/*
		 * Only return if property != LAB_PROP_UNSPECIFIED otherwise a
		 * <windowRule> which does not set a particular property
		 * attribute would still return here if that property was asked
		 * for.
		 */
		if (view_matches_rule(rule, view)) {
			if (rule->outline_frame && !strcasecmp(property, "outlineFrame")) {
				return rule->outline_frame;
			}
			if (rule->server_decoration
					&& !strcasecmp(property, "serverDecoration")) {
				return rule->server_decoration;
			}
			if (rule->skip_taskbar
					&& !strcasecmp(property, "skipTaskbar")) {
				return rule->skip_taskbar;
			}
			if (rule->skip_window_switcher
					&& !strcasecmp(property, "skipWindowSwitcher")) {
				return rule->skip_window_switcher;
			}
			if (rule->ignore_focus_request
					&& !strcasecmp(property, "ignoreFocusRequest")) {
				return rule->ignore_focus_request;
			}
			if (rule->ignore_configure_request
					&& !strcasecmp(property, "ignoreConfigureRequest")) {
				return rule->ignore_configure_request;
			}
			if (rule->fixed_position
					&& !strcasecmp(property, "fixedPosition")) {
				return rule->fixed_position;
			}
			if (rule->icon_prefer_client
					&& !strcasecmp(property, "iconPreferClient")) {
				return rule->icon_prefer_client;
			}
			if (rule->allow_always_on_top
					&& !strcasecmp(property, "allowAlwaysOnTop")) {
				return rule->allow_always_on_top;
			}
			if (rule->adaptive_sync
					&& !strcasecmp(property, "adaptiveSync")) {
				return rule->adaptive_sync;
			}
		}
	}
	return LAB_PROP_UNSPECIFIED;
}
