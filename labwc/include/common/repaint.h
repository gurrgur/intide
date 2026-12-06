/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_REPAINT_H
#define LABWC_REPAINT_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

struct repaint {
	struct timespec presented;
	int refresh_ns;
	bool valid;
	bool deferred;
	bool callback_deferred;
	/* Frame callbacks for the next composite already went out */
	bool callbacks_sent;
};

struct repaint_ops {
	bool (*arm)(void *data, int delay_ms);
	bool (*arm_callback)(void *data, int delay_ms);
	void (*commit)(void *data);
	void (*frame_done)(void *data);
};

static inline bool
repaint_parse_budget(const char *text, int *budget)
{
	char *end;
	errno = 0;
	long value = strtol(text, &end, 10);
	if (errno || end == text || *end || value < 0 || value > 1000) {
		return false;
	}
	*budget = value;
	return true;
}

/* Saturate extreme differences: either bound is outside any refresh. */
static inline bool
repaint_elapsed(const struct timespec *presented, const struct timespec *now,
		int64_t *elapsed)
{
	if (presented->tv_sec < 0 || now->tv_sec < 0
			|| presented->tv_nsec < 0 || presented->tv_nsec >= 1000000000L
			|| now->tv_nsec < 0 || now->tv_nsec >= 1000000000L) {
		return false;
	}
	bool future = now->tv_sec < presented->tv_sec;
	uintmax_t seconds = future
		? (uintmax_t)presented->tv_sec - (uintmax_t)now->tv_sec
		: (uintmax_t)now->tv_sec - (uintmax_t)presented->tv_sec;
	/* Reserve a second for the nanosecond difference before multiplying. */
	if (seconds > INT64_MAX / INT64_C(1000000000) - 1) {
		*elapsed = future ? INT64_MIN : INT64_MAX;
	} else {
		int64_t signed_seconds = future ? -(int64_t)seconds : (int64_t)seconds;
		*elapsed = signed_seconds * INT64_C(1000000000)
			+ now->tv_nsec - presented->tv_nsec;
	}
	return true;
}

static inline int
repaint_delay(const struct repaint *repaint, int budget,
		const struct timespec *now)
{
	int64_t elapsed;
	if (!budget || !repaint->valid || repaint->refresh_ns <= 0
			|| !repaint_elapsed(&repaint->presented, now, &elapsed)
			|| elapsed <= -(int64_t)repaint->refresh_ns
			|| elapsed >= repaint->refresh_ns) {
		return 0;
	}
	/* DRM timestamps may lead now during vblank; never grant over one period. */
	int64_t remaining = repaint->refresh_ns - (elapsed > 0 ? elapsed : 0);
	int delay = remaining / 1000000 - budget;
	return delay > 0 ? delay : 0;
}

/*
 * Milliseconds from now until frame callbacks are due: client_budget before
 * the composite planned in delay ms. Zero sends them now (disabled, or the
 * client budget does not fit before the composite).
 */
static inline int
repaint_callback_delay(int delay, int client_budget)
{
	int callback = client_budget > 0 ? delay - client_budget : 0;
	return callback > 0 ? callback : 0;
}

/*
 * Milliseconds after a deferred composite until the frame callbacks for the
 * next one are due: client_budget before it, one refresh later. They may thus
 * go out before the next vblank, so clients render while that frame is
 * scanned out. Zero sends them now (disabled, or a budget of a refresh or
 * more): never before the composite that takes the client's previous frame
 * has started, so a client has at most one frame pending per composite.
 */
static inline int
repaint_next_callback_delay(int refresh_ns, int client_budget)
{
	if (client_budget <= 0 || refresh_ns <= 0) {
		return 0;
	}
	int64_t delay = ((int64_t)refresh_ns - (int64_t)client_budget * 1000000) / 1000000;
	return delay > 0 ? (int)delay : 0;
}

static inline void
repaint_send_callbacks(struct repaint *repaint, const struct repaint_ops *ops, void *data)
{
	repaint->callback_deferred = false;
	repaint->callbacks_sent = true;
	ops->frame_done(data);
}

/* The immediate path deliberately keeps commit-before-callback ordering. */
static inline void
repaint_frame(struct repaint *repaint, int budget, int client_budget,
		const struct timespec *now, bool can_defer,
		const struct repaint_ops *ops, void *data)
{
	if (repaint->deferred) {
		return;
	}
	int delay = can_defer ? repaint_delay(repaint, budget, now) : 0;
	if (!delay || !ops->arm(data, delay)) {
		ops->commit(data);
		/* Callbacks planned for a deferred composite go out now instead. */
		repaint_send_callbacks(repaint, ops, data);
		return;
	}
	repaint->deferred = true;
	if (repaint->callback_deferred || repaint->callbacks_sent) {
		/* Planned after the previous composite */
		return;
	}
	int callback = repaint_callback_delay(delay, client_budget);
	if (callback && ops->arm_callback(data, callback)) {
		repaint->callback_deferred = true;
		return;
	}
	repaint_send_callbacks(repaint, ops, data);
}

/* Callback timer: release frame callbacks held for the client budget. */
static inline void
repaint_callback(struct repaint *repaint, const struct repaint_ops *ops, void *data)
{
	if (repaint->callback_deferred) {
		repaint_send_callbacks(repaint, ops, data);
	}
}

/* After a deferred composite: plan the callbacks for the next one. Held
 * callbacks that lost the race to this composite are merged into them. */
static inline void
repaint_after_composite(struct repaint *repaint, int client_budget,
		const struct repaint_ops *ops, void *data)
{
	repaint->callbacks_sent = false;
	int callback = repaint->valid
		? repaint_next_callback_delay(repaint->refresh_ns, client_budget) : 0;
	if (callback && ops->arm_callback(data, callback)) {
		repaint->callback_deferred = true;
		return;
	}
	repaint_send_callbacks(repaint, ops, data);
}

/*
 * Drops the planned composite. Held callbacks are released at once so no
 * client waits for a frame that will not come. Returns whether a composite
 * was pending; the caller disarms both timers and reschedules.
 */
static inline bool
repaint_invalidate(struct repaint *repaint, const struct repaint_ops *ops, void *data)
{
	bool pending = repaint->deferred;
	repaint->deferred = false;
	repaint->valid = false;
	repaint_callback(repaint, ops, data);
	repaint->callbacks_sent = false;
	return pending;
}

static inline void
repaint_fire(struct repaint *repaint, bool allowed, int client_budget,
		const struct repaint_ops *ops, void *data)
{
	bool pending = repaint->deferred;
	repaint->deferred = false;
	if (pending && allowed) {
		ops->commit(data);
		repaint_after_composite(repaint, client_budget, ops, data);
		return;
	}
	/* No composite: release held callbacks, nobody waits for nothing. */
	repaint_callback(repaint, ops, data);
}

#endif
