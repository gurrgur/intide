// SPDX-License-Identifier: GPL-2.0-only
#ifndef LABWC_ROUNDED_BOTTOM_H
#define LABWC_ROUNDED_BOTTOM_H

#include <math.h>
#include <stdbool.h>
#include <pixman.h>

/* Pixel-centre coverage; only the bottom corners are rounded. */
static inline void
rounded_bottom_region(pixman_region32_t *region,
		int x, int y, int width, int height, int radius)
{
	pixman_region32_clear(region);
	if (width <= 0 || height <= 0) {
		return;
	}
	int r = radius;
	if (r > width / 2) {
		r = width / 2;
	}
	if (r > height) {
		r = height;
	}
	if (r <= 0) {
		pixman_region32_union_rect(region, region, x, y, width, height);
		return;
	}
	pixman_region32_union_rect(region, region, x, y, width, height - r);
	for (int row = 0; row < r; ++row) {
		double dy = row + 0.5;
		int inset = (int)ceil(r - sqrt((double)r * r - dy * dy) - 0.5);
		pixman_region32_union_rect(region, region,
			x + inset, y + height - r + row, width - 2 * inset, 1);
	}
}

/* Full-frame variant for outline-only CSD and caption hover clipping. */
static inline void
rounded_frame_region(pixman_region32_t *region,
		int x, int y, int width, int height, int radius)
{
	int r = radius;
	if (r > width / 2) {
		r = width / 2;
	}
	if (r > height / 2) {
		r = height / 2;
	}
	rounded_bottom_region(region, x, y, width, height, r);
	if (r <= 0) {
		return;
	}
	pixman_region32_t cut;
	pixman_region32_init(&cut);
	for (int row = 0; row < r; ++row) {
		double dy = row + 0.5;
		int inset = (int)ceil(r - sqrt((double)r * r - dy * dy) - 0.5);
		pixman_region32_union_rect(&cut, &cut, x, y + r - row - 1, inset, 1);
		pixman_region32_union_rect(&cut, &cut,
			x + width - inset, y + r - row - 1, inset, 1);
	}
	pixman_region32_subtract(region, region, &cut);
	pixman_region32_fini(&cut);
}

#endif
