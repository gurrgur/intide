/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WINDOW_MOTION_H
#define LABWC_WINDOW_MOTION_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* Solve CSS cubic-bezier's x(t), then evaluate y(t), never y(progress). */
static inline double motion_curve(double progress, bool opening) {
	if (progress <= 0) return 0;
	if (progress >= 1) return 1;
	double x1 = opening ? .1 : 0, y1 = opening ? .9 : 0;
	double x2 = opening ? .2 : .58, y2 = 1;
	double low = 0, high = 1, t = progress;
	for (int i = 0; i < 32; i++) {
		t = (low + high) / 2;
		double s = 1 - t;
		double x = 3 * s * s * t * x1 + 3 * s * t * t * x2 + t * t * t;
		if (x < progress) low = t; else high = t;
	}
	double s = 1 - t;
	return 3 * s * s * t * y1 + 3 * s * t * t * y2 + t * t * t;
}
static inline double motion_elapsed_ms(const struct timespec *start, const struct timespec *now) {
	/* Subtract in floating point to avoid signed time_t overflow on malformed clocks. */
	double elapsed = ((double)now->tv_sec - (double)start->tv_sec) * 1000 +
		((double)now->tv_nsec - start->tv_nsec) / 1000000;
	return fmax(elapsed, 0);
}
static inline void motion_sample_clamped(double elapsed_ms, bool opening, bool upward,
		int max_distance, float *opacity, int *offset_y) {
	double value = motion_curve(elapsed_ms / (opening ? 250 : 120), opening);
	double p = fmin(fmax(elapsed_ms / 250, 0), 1);
	double travel = opening ? 20 : 6;
	if (max_distance >= 0 && max_distance < travel) {
		travel = max_distance;
	}
	*opacity = opening ? sqrt(p * (2 - p)) : 1 - value;
	*offset_y = lround(opening ? (upward ? -travel : travel) * (1 - value)
		: (upward ? -travel : travel) * value);
}
static inline void motion_sample(double elapsed_ms, bool opening, bool upward,
		float *opacity, int *offset_y) {
	motion_sample_clamped(elapsed_ms, opening, upward, -1, opacity, offset_y);
}
#endif
