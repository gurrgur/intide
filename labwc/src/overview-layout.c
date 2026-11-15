// SPDX-License-Identifier: GPL-2.0-only
/*
 * Pure overview window layout (port of the Wayfire overview plugin's
 * layout_workspace). No wlroots/server dependencies: unit tests compile this
 * file directly.
 *
 * Windows are arranged in r rows of (nearly) equal count, in the given order;
 * extra windows go to the top rows. All windows share one scale so relative
 * sizes stay intact. The row count giving the biggest scale wins (ties keep
 * the fewer rows). Never upscaled beyond @max_scale.
 *
 * Pathological inputs stay inside the area without overlap: spacing shrinks
 * to at most half the area per axis, and there is no minimum scale.
 */
#include <math.h>
#include <stdlib.h>
#include "overview.h"

static int
row_count(int n, int rows, int row)
{
	return n / rows + (row < n % rows ? 1 : 0);
}

/* Spacing for @slots items along an axis of @extent: never more than half. */
static double
fit_gap(double gap, double extent, int slots)
{
	return slots > 1 ? fmin(gap, 0.5 * extent / (slots - 1)) : gap;
}

void
overview_layout(const struct overview_layout_input *windows, int count,
		double area_x, double area_y, double area_width, double area_height,
		double spacing, double max_scale, struct overview_layout_slot *out)
{
	if (count <= 0 || !windows || !out) {
		return;
	}
	area_width = fmax(1.0, area_width);
	area_height = fmax(1.0, area_height);
	const double gap = isfinite(spacing) ? fmax(0.0, spacing) : 0.0;
	if (!isfinite(max_scale) || max_scale <= 0) {
		max_scale = 1e-9;
	}

	int best_rows = 1;
	double best_scale = -1, best_gx = 0, best_gy = 0;
	for (int r = 1; r <= count; r++) {
		int cols = row_count(count, r, 0);
		double gx = fit_gap(gap, area_width, cols);
		double gy = fit_gap(gap, area_height, r);
		double scale = max_scale;
		double total_h = 0;
		int idx = 0;
		for (int i = 0; i < r; i++) {
			int n = row_count(count, r, i);
			double w = 0, h = 0;
			for (int k = 0; k < n; k++, idx++) {
				w += fmax(1.0, windows[idx].width);
				h = fmax(h, fmax(1.0, windows[idx].height));
			}
			scale = fmin(scale, (area_width - gx * (n - 1)) / w);
			total_h += h;
		}
		scale = fmin(scale, (area_height - gy * (r - 1)) / total_h);
		/* Wayfire tie margin, relative for sub-1e-6 scales. */
		if (best_scale < 0 || scale > best_scale + fmin(1e-6, best_scale * 1e-6)) {
			best_scale = scale;
			best_rows = r;
			best_gx = gx;
			best_gy = gy;
		}
	}

	const double s = best_scale;
	double total_h = best_gy * (best_rows - 1);
	int idx = 0;
	for (int i = 0; i < best_rows; i++) {
		int n = row_count(count, best_rows, i);
		double h = 0;
		for (int k = 0; k < n; k++, idx++) {
			h = fmax(h, fmax(1.0, windows[idx].height));
		}
		total_h += h * s;
	}

	double y = area_y + (area_height - total_h) / 2.0;
	idx = 0;
	for (int i = 0; i < best_rows; i++) {
		int n = row_count(count, best_rows, i);
		double row_w = best_gx * (n - 1), row_h = 0;
		for (int k = 0; k < n; k++) {
			row_w += fmax(1.0, windows[idx + k].width) * s;
			row_h = fmax(row_h, fmax(1.0, windows[idx + k].height) * s);
		}
		double x = area_x + (area_width - row_w) / 2.0;
		for (int k = 0; k < n; k++, idx++) {
			double w = fmax(1.0, windows[idx].width) * s;
			double h = fmax(1.0, windows[idx].height) * s;
			out[idx].x = x;
			out[idx].y = y + (row_h - h) / 2.0;
			out[idx].scale = s;
			x += w + best_gx;
		}
		y += row_h + best_gy;
	}
}

/* Ease-out-cubic: initial slope 3, matching the gesture tracker's release
 * duration (DURATION_MULTIPLIER 3), so the settle continues the finger's
 * speed. Pure for unit tests. */
double
overview_ease_out_cubic(double t)
{
	t = fmin(1.0, fmax(0.0, t));
	double u = 1 - t;
	return 1 - u * u * u;
}
