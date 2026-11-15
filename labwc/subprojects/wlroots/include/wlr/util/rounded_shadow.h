/* SPDX-License-Identifier: MIT
 * Private WFDE shape/material shared by SSD bitmaps and scene corner accumulation. */
#ifndef WLR_UTIL_ROUNDED_SHADOW_H
#define WLR_UTIL_ROUNDED_SHADOW_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
struct wlr_rounded_shape {
	int width, height, radius, border;
	bool four;
};
struct wlr_rounded_shadow {
	int size, inset;
	float color[4];
};
static inline bool wlr_rounded_inside(double x, double y, double width, double height,
		double radius, bool four) {
	if (x < 0 || y < 0 || x >= width || y >= height) return false;
	double r = fmin(radius, fmin(width / 2, four ? height / 2 : height));
	if (r <= 0) return true;
	double dx = x < r ? r - x : (x > width - r ? x - width + r : 0);
	double dy = y > height - r ? y - height + r : (four && y < r ? r - y : 0);
	return dx * dx + dy * dy <= (double)r * r;
}
static inline bool wlr_rounded_client(const struct wlr_rounded_shape *s, double x, double y) {
	return wlr_rounded_inside(x, y, s->width, s->height,
		s->radius > s->border ? s->radius - s->border : 0, s->four);
}
/* Retain the original logical 1px nearest-sampled kernel and normalization. */
static inline void wlr_rounded_shadow_pixel(const struct wlr_rounded_shadow *s,
		double dx, double dy, uint8_t out[4]) {
	double x = fmax(floor(s->inset - dx), 0);
	double y = fmax(floor(s->inset - dy), 0);
	double total = s->size + s->inset;
	double alpha = total > 0 && x < total && y < total ?
		exp(-pow(x / total, 2) / .09) * exp(-pow(y / total, 2) / .09) : 0;
	for (int i = 0; i < 4; i++) out[i] = s->color[i] * alpha * 255;
}
#endif
