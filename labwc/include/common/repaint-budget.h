/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_REPAINT_BUDGET_H
#define LABWC_REPAINT_BUDGET_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "common/repaint.h"

/*
 * Automatic compositor render budget (<compositorRenderBudget>auto).
 *
 * Each composite yields a render latency: from compositing start until the
 * frame is ready for scanout, i.e. the longer of the CPU work (scene build,
 * render, commit) and the renderer's timer (render pass start until the GPU
 * is done). The budget is the REPAINT_AUTO_OUTLIERS + 1-th longest latency of
 * the recent window (single spikes, e.g. shader compiles or a snapshot, do not
 * turn late repaint off for the whole window) plus a margin for the KMS
 * deadline, and grows by a step for every deferred frame that still missed
 * its vblank; that penalty decays while frames are on time.
 * Until enough samples exist the budget is a whole refresh, i.e. immediate
 * rendering.
 */
#define REPAINT_BUDGET_AUTO (-1)
#define REPAINT_AUTO_WINDOW 128      /* about 2 s at 60 Hz */
#define REPAINT_AUTO_WARMUP 8        /* samples before deferring at all */
#define REPAINT_AUTO_OUTLIERS 2      /* longest samples ignored (~p98 of 128) */
#define REPAINT_AUTO_MARGIN_NS 1000000
#define REPAINT_AUTO_MIN_NS 1000000
#define REPAINT_AUTO_MISS_NS 1000000 /* added per missed deferred frame */
#define REPAINT_AUTO_DECAY_FRAMES 120 /* on-time frames to shed one step */

struct repaint_estimator {
	int64_t samples[REPAINT_AUTO_WINDOW];
	int count, next;
	int64_t penalty_ns;
};

/* "auto" or an integer budget in ms (0 disables late repaint). */
static inline bool
repaint_parse_compositor_budget(const char *text, int *budget)
{
	if (!strcasecmp(text, "auto")) {
		*budget = REPAINT_BUDGET_AUTO;
		return true;
	}
	return repaint_parse_budget(text, budget);
}

static inline void
repaint_estimator_sample(struct repaint_estimator *e, int64_t latency_ns)
{
	if (latency_ns <= 0) {
		return;
	}
	e->samples[e->next] = latency_ns;
	e->next = (e->next + 1) % REPAINT_AUTO_WINDOW;
	if (e->count < REPAINT_AUTO_WINDOW) {
		++e->count;
	}
}

/* A deferred frame missed (@missed) or made its vblank. */
static inline void
repaint_estimator_outcome(struct repaint_estimator *e, bool missed, int refresh_ns)
{
	if (missed) {
		e->penalty_ns += REPAINT_AUTO_MISS_NS;
		if (refresh_ns > 0 && e->penalty_ns > refresh_ns) {
			e->penalty_ns = refresh_ns;
		}
	} else if (e->penalty_ns > 0) {
		e->penalty_ns -= REPAINT_AUTO_MISS_NS / REPAINT_AUTO_DECAY_FRAMES;
		if (e->penalty_ns < 0) {
			e->penalty_ns = 0;
		}
	}
}

/* Budget in ns for an output refreshing every @refresh_ns (> 0). */
static inline int64_t
repaint_estimator_budget_ns(const struct repaint_estimator *e, int refresh_ns)
{
	if (e->count < REPAINT_AUTO_WARMUP) {
		return refresh_ns;
	}
	/* top[0] >= top[1] >= ...: the longest samples */
	int64_t top[REPAINT_AUTO_OUTLIERS + 1] = {0};
	for (int i = 0; i < e->count; i++) {
		int64_t v = e->samples[i];
		for (int k = 0; k <= REPAINT_AUTO_OUTLIERS; k++) {
			if (v > top[k]) {
				int64_t t = top[k];
				top[k] = v;
				v = t;
			}
		}
	}
	int64_t budget = top[REPAINT_AUTO_OUTLIERS] + REPAINT_AUTO_MARGIN_NS + e->penalty_ns;
	if (budget < REPAINT_AUTO_MIN_NS) {
		budget = REPAINT_AUTO_MIN_NS;
	}
	return budget < refresh_ns ? budget : refresh_ns;
}

/* Whole milliseconds, rounded up: the repaint timer has ms resolution and an
 * earlier composite is the safe side. */
static inline int
repaint_budget_ms(int64_t budget_ns)
{
	return (int)((budget_ns + 999999) / 1000000);
}

static inline void
repaint_estimator_reset(struct repaint_estimator *e)
{
	memset(e, 0, sizeof(*e));
}

#endif
