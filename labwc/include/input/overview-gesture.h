/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_OVERVIEW_GESTURE_H
#define LABWC_OVERVIEW_GESTURE_H

/* Pure swipe math with Wayfire/GNOME-style activation thresholds. No compositor or clock dependencies. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define OVERVIEW_VELOCITY_WINDOW_MS 150
#define OVERVIEW_DRAG_THRESHOLD 16.0
#define OVERVIEW_ACTIVE_DRAG_THRESHOLD 4.0
#define OVERVIEW_MIN_RELEASE_MS 100
#define OVERVIEW_MAX_RELEASE_MS 400
#define OVERVIEW_DURATION_MULTIPLIER 3.0
#define OVERVIEW_BASE_VELOCITY 0.002
#define OVERVIEW_SWIPE_DISTANCE 300.0
#define OVERVIEW_WORKSPACE_DISTANCE 400.0
#define OVERVIEW_RELEASE_THRESHOLD 0.5
#define OVERVIEW_DECELERATION 0.997
#define OVERVIEW_SOFT_ZONE 0.15
#define OVERVIEW_OVERSHOOT 0.04

struct overview_gesture_sample {
	uint32_t time;
	double x, y;
};

struct overview_gesture_tracker {
	bool tracking, claimed, horizontal, open, invert, reachable;
	int direction;
	double sum_x, sum_y, offset, raw_start, progress;
	/* At most 151 distinct millisecond timestamps fit in the window.
	 * Store the first cumulative position at each timestamp: this keeps
	 * every delta (including coalesced events), excluding only the first.
	 */
	struct overview_gesture_sample history[OVERVIEW_VELOCITY_WINDOW_MS + 1];
	unsigned head, count;
	double total_x, total_y;
	uint32_t last_time;
};

static inline double
overview_gesture_clamp(double x, double low, double high)
{
	return fmin(high, fmax(low, x));
}

static inline double
overview_gesture_rubber(double x, double width)
{
	return width * -expm1(-x / width);
}

static inline double
overview_gesture_soften(double raw, bool reachable)
{
	if (!reachable) {
		return copysign(overview_gesture_rubber(fabs(raw), OVERVIEW_OVERSHOOT), raw);
	}
	const double knee = 1.0 - OVERVIEW_SOFT_ZONE;
	if (raw > knee) {
		return knee + overview_gesture_rubber(raw - knee,
			OVERVIEW_SOFT_ZONE + OVERVIEW_OVERSHOOT);
	}
	return raw < 0 ? -overview_gesture_rubber(-raw, OVERVIEW_OVERSHOOT) : raw;
}

static inline double
overview_gesture_unsoften(double p, bool reachable)
{
	double width = OVERVIEW_OVERSHOOT, base = 0;
	if (reachable && p >= 0 && p <= 1.0 - OVERVIEW_SOFT_ZONE) {
		return p;
	}
	if (reachable && p > 0) {
		base = 1.0 - OVERVIEW_SOFT_ZONE;
		width += OVERVIEW_SOFT_ZONE;
	}
	double raw = -width * log(fmax(1e-6, 1.0 - (fabs(p) - base) / width));
	return copysign(base + raw, p);
}

static inline void
overview_gesture_trim(struct overview_gesture_tracker *g, uint32_t now)
{
	while (g->count && (uint32_t)(now - g->history[g->head].time) >
			OVERVIEW_VELOCITY_WINDOW_MS) {
		g->head = (g->head + 1) % (OVERVIEW_VELOCITY_WINDOW_MS + 1);
		--g->count;
	}
}

static inline void
overview_gesture_start(struct overview_gesture_tracker *g, bool open, bool invert)
{
	memset(g, 0, sizeof(*g));
	g->tracking = true;
	g->open = open;
	g->invert = invert;
}

/* Returns true once an axis is selected; caller must accept or reject it.
 * Rejected sequences must continue to the client without modification. */
static inline bool
overview_gesture_motion(struct overview_gesture_tracker *g,
		uint32_t time, double dx, double dy)
{
	if (!g->tracking || !isfinite(dx) || !isfinite(dy)) {
		return false;
	}
	dy = g->invert ? dy : -dy;
	g->total_x += dx;
	g->total_y += dy;
	overview_gesture_trim(g, time);
	if (!g->count || time != g->last_time) {
		unsigned i = (g->head + g->count++) % (OVERVIEW_VELOCITY_WINDOW_MS + 1);
		g->history[i] = (struct overview_gesture_sample){time, g->total_x, g->total_y};
	}
	g->last_time = time;
	if (g->claimed) {
		g->offset += g->horizontal ? -dx * g->direction : dy * g->direction;
		double distance = g->horizontal ? OVERVIEW_WORKSPACE_DISTANCE : OVERVIEW_SWIPE_DISTANCE;
		g->progress = overview_gesture_soften(g->raw_start + g->offset / distance,
			g->reachable);
		return false;
	}
	g->sum_x += dx;
	g->sum_y += dy;
	double moved = hypot(g->sum_x, g->sum_y);
	double threshold = g->open ? OVERVIEW_ACTIVE_DRAG_THRESHOLD : OVERVIEW_DRAG_THRESHOLD;
	if (moved < threshold) {
		return false;
	}
	g->horizontal = fabs(g->sum_x) > fabs(g->sum_y);
	g->direction = (g->horizontal ? -g->sum_x : g->sum_y) > 0 ? 1 : -1;
	g->offset = (g->horizontal ? -g->sum_x : g->sum_y) * g->direction *
		(1.0 - threshold / moved);
	return true;
}

/* progress is in swipe-direction coordinates: 0=start, 1=destination. */
static inline void
overview_gesture_claim(struct overview_gesture_tracker *g, double progress, bool reachable)
{
	g->claimed = true;
	g->reachable = reachable;
	g->raw_start = overview_gesture_unsoften(progress, reachable);
	double distance = g->horizontal ? OVERVIEW_WORKSPACE_DISTANCE : OVERVIEW_SWIPE_DISTANCE;
	g->progress = overview_gesture_soften(g->raw_start + g->offset / distance, reachable);
}

static inline double
overview_gesture_velocity(struct overview_gesture_tracker *g, uint32_t now)
{
	overview_gesture_trim(g, now);
	if (!g->count) {
		return 0;
	}
	struct overview_gesture_sample *first = &g->history[g->head];
	uint32_t period = g->last_time - first->time;
	if (!period) {
		return 0;
	}
	double delta = g->horizontal ? -(g->total_x - first->x) : g->total_y - first->y;
	double distance = g->horizontal ? OVERVIEW_WORKSPACE_DISTANCE : OVERVIEW_SWIPE_DISTANCE;
	return delta * g->direction / period / distance;
}

static inline bool
overview_gesture_release(struct overview_gesture_tracker *g, uint32_t now,
		bool cancelled, unsigned *duration)
{
	double f = g->progress, v = overview_gesture_velocity(g, now);
	double projected = overview_gesture_clamp(f, 0, 1) +
		v * OVERVIEW_DECELERATION / (1.0 - OVERVIEW_DECELERATION);
	bool complete = g->reachable && !cancelled && projected >= OVERVIEW_RELEASE_THRESHOLD;
	double end = complete ? 1 : 0;
	if ((end - f) * v <= 0) {
		v = OVERVIEW_BASE_VELOCITY;
	}
	*duration = (unsigned)overview_gesture_clamp(fabs((end - f) / v) *
		OVERVIEW_DURATION_MULTIPLIER, OVERVIEW_MIN_RELEASE_MS, OVERVIEW_MAX_RELEASE_MS);
	g->tracking = false;
	return complete;
}
#endif
