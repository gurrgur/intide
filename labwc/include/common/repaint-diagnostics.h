/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_REPAINT_DIAGNOSTICS_H
#define LABWC_REPAINT_DIAGNOSTICS_H

#include "common/repaint.h"

enum repaint_reason {
	REPAINT_READY,
	REPAINT_UNUSABLE,
	REPAINT_SESSION,
	REPAINT_FLIP,
	REPAINT_VRR,
	REPAINT_TEARING,
	REPAINT_CONFIG,
	REPAINT_PHASE,
	REPAINT_DEADLINE,
	REPAINT_REASON_COUNT,
};

struct repaint_guards {
	bool usable, active, flip, vrr, tearing, config;
};

/* First failing guard wins; phase/deadline classify only otherwise eligible work. */
static inline enum repaint_reason
repaint_classify(struct repaint_guards guards, bool phase, int delay)
{
	if (!guards.usable) { return REPAINT_UNUSABLE; }
	if (!guards.active) { return REPAINT_SESSION; }
	if (guards.flip) { return REPAINT_FLIP; }
	if (guards.vrr) { return REPAINT_VRR; }
	if (guards.tearing) { return REPAINT_TEARING; }
	if (guards.config) { return REPAINT_CONFIG; }
	if (!phase) { return REPAINT_PHASE; }
	return delay > 0 ? REPAINT_READY : REPAINT_DEADLINE;
}

static inline bool
repaint_diag_phase_valid(const struct repaint *repaint, struct timespec now)
{
	int64_t elapsed;
	return repaint->valid && repaint->refresh_ns > 0
		&& repaint_elapsed(&repaint->presented, &now, &elapsed)
		&& elapsed > -(int64_t)repaint->refresh_ns;
}

struct repaint_diagnostics {
	uint64_t frames, coalesced, deferred, immediate, armfail, heldcallbacks;
	uint64_t future, maxahead_ns;
	uint64_t fallback[REPAINT_REASON_COUNT];
	uint64_t timerfired, timerblocked, commits, buffers, deferredbuffers;
	uint64_t matched, missed, discarded, untracked;
	struct timespec target, submitted_target;
	int refresh_ns, submitted_refresh_ns;
	uint32_t submitted_seq;
	bool capturing, awaiting;
};

static inline bool
repaint_diag_add_ns(struct timespec when, int ns, struct timespec *result)
{
	int64_t nsec = (int64_t)when.tv_nsec + ns;
	result->tv_nsec = nsec % 1000000000L;
	return !__builtin_add_overflow(when.tv_sec,
		(time_t)(nsec / 1000000000L), &result->tv_sec);
}

/* Account only a successful, non-coalesced arm, using its original frame clock. */
static inline void
repaint_diag_armed(struct repaint_diagnostics *diag, const struct repaint *repaint,
		struct timespec now)
{
	int64_t elapsed;
	if (!repaint->valid || repaint->refresh_ns <= 0
			|| !repaint_elapsed(&repaint->presented, &now, &elapsed)
			|| elapsed <= -(int64_t)repaint->refresh_ns
			|| elapsed >= repaint->refresh_ns) {
		return;
	}
	++diag->deferred;
	if (elapsed < 0) {
		++diag->future;
		uint64_t ahead = -elapsed;
		if (ahead > diag->maxahead_ns) {
			diag->maxahead_ns = ahead;
		}
	}
	/* Negative elapsed was clamped to zero: its deadline is now + refresh. */
	struct timespec base = elapsed < 0 ? now : repaint->presented;
	diag->refresh_ns = repaint_diag_add_ns(base, repaint->refresh_ns, &diag->target)
		? repaint->refresh_ns : 0;
}

/* Called by the successful output-commit listener, not by scene build attempts. */
static inline void
repaint_diag_commit(struct repaint_diagnostics *diag, uint32_t seq, bool buffer)
{
	++diag->commits;
	if (!buffer) {
		return;
	}
	++diag->buffers;
	if (diag->capturing) {
		++diag->deferredbuffers;
		if (diag->refresh_ns <= 0) {
			++diag->untracked;
			return;
		}
		if (diag->awaiting) {
			++diag->untracked;
		}
		diag->awaiting = true;
		diag->submitted_seq = seq;
		diag->submitted_target = diag->target;
		diag->submitted_refresh_ns = diag->refresh_ns;
	}
}

/* Outcome of a tracked deferred frame: 1 on time, -1 missed, 0 not tracked. */
static inline int
repaint_diag_present(struct repaint_diagnostics *diag, uint32_t seq,
		bool presented, struct timespec when)
{
	if (!diag->awaiting || seq != diag->submitted_seq) {
		return 0;
	}
	diag->awaiting = false;
	if (!presented) {
		++diag->discarded;
		return 0;
	}
	if (when.tv_sec < 0 || when.tv_nsec < 0 || when.tv_nsec >= 1000000000L) {
		++diag->untracked;
		return 0;
	}
	struct timespec threshold;
	if (!repaint_diag_add_ns(diag->submitted_target,
			diag->submitted_refresh_ns / 2 + diag->submitted_refresh_ns % 2, &threshold)) {
		++diag->untracked;
		return 0;
	}
	++diag->matched;
	if (when.tv_sec > threshold.tv_sec
			|| (when.tv_sec == threshold.tv_sec && when.tv_nsec >= threshold.tv_nsec)) {
		++diag->missed;
		return -1;
	}
	return 1;
}

#endif
