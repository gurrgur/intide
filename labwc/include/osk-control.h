/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_OSK_CONTROL_H
#define LABWC_OSK_CONTROL_H

#include <stdbool.h>

struct wlr_surface;
struct wlr_text_input_v3;

/* intide-osk-v1: tells the touch keyboard when a tap focused a text field. */
void osk_control_init(void);
void osk_control_finish(void);
/* Whether a touch keyboard is listening: text-inputs get focus then */
bool osk_control_active(void);
/* A touch or pen-tip press at layout coordinates, over surface (or NULL) */
void osk_control_press(struct wlr_surface *surface, double lx, double ly);
/* A text input was enabled or committed (enabled), or disabled or destroyed */
void osk_control_text_input(struct wlr_text_input_v3 *input, bool enabled);

#endif /* LABWC_OSK_CONTROL_H */
