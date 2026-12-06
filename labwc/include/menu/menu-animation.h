/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_MENU_ANIMATION_H
#define LABWC_MENU_ANIMATION_H

#include <stdbool.h>

struct wlr_output;
struct wlr_scene_tree;

/* Fade in @tree, a menu just shown. */
void menu_animation_open(struct wlr_scene_tree *tree);
/* Fade @tree in from the start again if it still fades in, e.g. as its
 * content arrives only after it is shown. */
void menu_animation_restart(struct wlr_scene_tree *tree);
/* Fade out what server.menu_tree shows; call right before closing it. */
void menu_animation_close(void);
/* Fade out @tree, e.g. a popup; call right before it is hidden. */
void menu_animation_close_tree(struct wlr_scene_tree *tree);
/*
 * Fade a client popup's @surface in when mapped and out when unmapped;
 * its scene tree must be surface->data. Call before its scene nodes
 * listen to the surface.
 */
struct wlr_surface;
void menu_animation_track_popup(struct wlr_surface *surface);

/* Advance the fades shown on @output; call right before its composite. */
void menu_animations_before_composite(struct wlr_output *output);
/* Keep fading when a composite produced no commit (no visible change). */
void menu_animations_after_composite(struct wlr_output *output, bool committed);

#endif /* LABWC_MENU_ANIMATION_H */
