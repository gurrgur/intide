/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_MENU_ANIMATION_H
#define LABWC_MENU_ANIMATION_H

#include <stdbool.h>

struct wlr_output;
struct wlr_scene_tree;

/* Fade in @tree, a menu just shown. */
void menu_animation_open(struct wlr_scene_tree *tree);
/* Fade out what server.menu_tree shows; call right before closing it. */
void menu_animation_close(void);

/* Advance the fades shown on @output; call right before its composite. */
void menu_animations_before_composite(struct wlr_output *output);
/* Keep fading when a composite produced no commit (no visible change). */
void menu_animations_after_composite(struct wlr_output *output, bool committed);

#endif /* LABWC_MENU_ANIMATION_H */
