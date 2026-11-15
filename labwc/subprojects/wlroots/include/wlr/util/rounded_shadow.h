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
/* The kernel is separable: alpha(dx, dy) = axis(dx) * axis(dy). */
static inline double wlr_rounded_shadow_kernel(double v, double total) {
	return exp(-pow(v / total, 2) / .09);
}
static inline double wlr_rounded_shadow_axis(const struct wlr_rounded_shadow *s, double d) {
	double v = fmax(floor(s->inset - d), 0);
	double total = s->size + s->inset;
	return total > 0 && v < total ? wlr_rounded_shadow_kernel(v, total) : 0;
}
static inline void wlr_rounded_shadow_color(const struct wlr_rounded_shadow *s,
		double alpha, uint8_t out[4]) {
	for (int i = 0; i < 4; i++) out[i] = s->color[i] * alpha * 255;
}
static inline void wlr_rounded_shadow_pixel(const struct wlr_rounded_shadow *s,
		double dx, double dy, uint8_t out[4]) {
	wlr_rounded_shadow_color(s, wlr_rounded_shadow_axis(s, dx) * wlr_rounded_shadow_axis(s, dy), out);
}
#endif
