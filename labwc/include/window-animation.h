/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WINDOW_ANIMATION_H
#define LABWC_WINDOW_ANIMATION_H
#include <stdbool.h>
struct view;
struct window_animation;
void window_animation_open(struct view *view);
void window_animation_close(struct view *view, bool unmap);
void window_animation_maximize(struct view *view, bool unmaximize);
void window_animation_geometry(struct view *view);
void window_animation_finish(struct view *view);
/* rc windowAnimations and the desktop enable-animations preference. */
bool window_animation_enabled(void);
#endif
