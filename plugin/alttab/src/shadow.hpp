#pragma once

#include <cairo.h>

namespace alttab
{
/** Adds a rounded rectangle to the current path (radius clamped to half the shorter side). */
void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r);

/** Horizontal + vertical box blur of an A8 surface, @passes times (approximates a gaussian). */
void blur_alpha(cairo_surface_t *s, int radius, int passes);

/**
 * A8 shadow mask of pw x ph device pixels for a w x h (logical) rounded panel drawn at
 * (s, 1.25 s) with corner @radius, blurred by about @s. Caller owns the surface.
 */
cairo_surface_t *shadow_mask(int pw, int ph, float scale, double s, double w, double h, double radius);
}
