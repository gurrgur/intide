/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WINDOW_ANIMATION_H
#define LABWC_WINDOW_ANIMATION_H
#include <stdbool.h>
struct view;
struct window_animation;
void window_animation_open(struct view *view);
void window_animation_close(struct view *view, bool unmap);
void window_animation_maximize(struct view *view, bool unmaximize);
/* Crossfade from the snapped look; call before un-snapping a dragged view. */
void window_animation_unsnap(struct view *view);
void window_animation_geometry(struct view *view);
void window_animation_finish(struct view *view);
struct wlr_output;
/* Advance the animations shown on @output; call right before its composite. */
void window_animations_before_composite(struct wlr_output *output);
/* Keep animating when a composite produced no commit (no visible change). */
void window_animations_after_composite(struct wlr_output *output, bool committed);
/* rc windowAnimations and the desktop enable-animations preference. */
bool window_animation_enabled(void);
#endif
