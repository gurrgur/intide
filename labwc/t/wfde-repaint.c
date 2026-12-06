/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "common/repaint.h"
#include "common/repaint-budget.h"
#include "common/repaint-diagnostics.h"

struct fake {
	char calls[64];
	int count, delay, callback_delay, scene, committed;
	bool timer, fail, callback_fail;
};

static void call(struct fake *fake, char c) { fake->calls[fake->count++] = c; }
static bool arm(void *data, int delay)
{
	struct fake *fake = data;
	call(fake, 'A');
	fake->delay = delay;
	fake->timer = !fake->fail;
	return fake->timer;
}
static bool arm_callback(void *data, int delay)
{
	struct fake *fake = data;
	call(fake, 'B');
	fake->callback_delay = delay;
	return !fake->callback_fail;
}
static void commit(void *data)
{
	struct fake *fake = data;
	call(fake, 'C');
	fake->committed = fake->scene;
}
static void done(void *data) { call(data, 'D'); }
static const struct repaint_ops ops = {
	.arm = arm, .arm_callback = arm_callback,
	.commit = commit, .frame_done = done,
};

static void test_diagnostics(void)
{
	struct repaint_guards good = { .usable = true, .active = true };
	assert(repaint_classify(good, true, 1) == REPAINT_READY);
	assert(repaint_classify(good, false, 1) == REPAINT_PHASE);
	assert(repaint_classify(good, true, 0) == REPAINT_DEADLINE);
	struct repaint_guards guards = good;
	guards.usable = false;
	assert(repaint_classify(guards, false, 0) == REPAINT_UNUSABLE);
	guards = good; guards.active = false;
	assert(repaint_classify(guards, true, 1) == REPAINT_SESSION);
	guards = good; guards.flip = true;
	assert(repaint_classify(guards, true, 1) == REPAINT_FLIP);
	guards = good; guards.vrr = true;
	assert(repaint_classify(guards, true, 1) == REPAINT_VRR);
	guards = good; guards.tearing = true;
	assert(repaint_classify(guards, true, 1) == REPAINT_TEARING);
	guards = good; guards.config = true;
	assert(repaint_classify(guards, true, 1) == REPAINT_CONFIG);
	guards.flip = true;
	assert(repaint_classify(guards, true, 1) == REPAINT_FLIP); /* first failure */

	struct repaint repaint = { .presented = { 10, 995000000 },
		.refresh_ns = 10000000, .valid = true };
	assert(repaint_diag_phase_valid(&repaint, (struct timespec){11, 0}));
	assert(repaint_diag_phase_valid(&repaint, (struct timespec){10, 994999999}));
	repaint.valid = false;
	assert(!repaint_diag_phase_valid(&repaint, (struct timespec){11, 0}));
	repaint.valid = true;
	struct repaint_diagnostics d = {0};
	repaint_diag_armed(&d, &repaint, (struct timespec){11, 0});
	assert(d.deferred == 1 && d.target.tv_sec == 11 && d.target.tv_nsec == 5000000);
	repaint_diag_commit(&d, 41, true); /* immediate output commit: never correlate */
	assert(d.commits == 1 && d.buffers == 1 && !d.awaiting);
	d.capturing = true;
	repaint_diag_commit(&d, 42, false); /* no buffer: not a rendered submission */
	assert(d.commits == 2 && d.buffers == 1 && !d.awaiting);
	repaint_diag_commit(&d, 43, true);
	d.capturing = false;
	assert(d.awaiting && d.deferredbuffers == 1 && d.submitted_seq == 43);
	/* Later phase updates cannot move this submission's stored target. */
	repaint.presented.tv_sec = 100;
	repaint_diag_armed(&d, &repaint, (struct timespec){101, 0});
	repaint_diag_present(&d, 42, true, (struct timespec){11, 20000000});
	assert(d.awaiting && !d.matched && !d.missed);
	repaint_diag_present(&d, 43, true, (struct timespec){11, 9999999});
	assert(!d.awaiting && d.matched == 1 && !d.missed); /* half-refresh minus 1ns */
	repaint_diag_present(&d, 43, true, (struct timespec){11, 20000000});
	assert(d.matched == 1); /* duplicate cannot double-count */

	repaint.presented.tv_sec = 10;
	repaint_diag_armed(&d, &repaint, (struct timespec){11, 0});
	d.capturing = true;
	repaint_diag_commit(&d, UINT32_MAX, true);
	repaint_diag_present(&d, UINT32_MAX, true, (struct timespec){11, 10000000});
	assert(d.matched == 2 && d.missed == 1); /* exact half-refresh boundary */
	repaint_diag_commit(&d, 0, true); /* sequence wrap is equality, not ordering */
	repaint_diag_present(&d, UINT32_MAX, false, (struct timespec){0});
	assert(d.awaiting);
	repaint_diag_present(&d, 0, false, (struct timespec){0});
	assert(!d.awaiting && d.discarded == 1 && d.matched == 2);
	repaint_diag_commit(&d, 1, true);
	repaint_diag_commit(&d, 2, true);
	assert(d.untracked == 1 && d.awaiting); /* bounded one-submission slot */
	repaint_diag_present(&d, 2, true, (struct timespec){11, -1});
	assert(d.untracked == 2 && !d.awaiting);
	d = (struct repaint_diagnostics){0}; /* report resets interval and correlation */
	repaint_diag_present(&d, 2, true, (struct timespec){11, 20000000});
	assert(!d.matched && !d.missed && !d.commits && !d.awaiting);
}

static void test_future_phase(void)
{
	struct {
		struct timespec presented, now;
		int64_t elapsed;
		int delay;
		bool phase;
	} cases[] = {
		{ {10, 899553576}, {10, 900000000}, 446424, 5, true },
		{ {10, 900446424}, {10, 900000000}, -446424, 6, true },
		{ {11, 200000}, {10, 999753576}, -446424, 6, true },
		{ {10, 900000000}, {10, 900000000}, 0, 6, true },
		{ {10, 908333332}, {10, 900000000}, -8333332, 6, true },
		{ {10, 908333333}, {10, 900000000}, -8333333, 0, false },
		{ {10, 908333334}, {10, 900000000}, -8333334, 0, false },
		{ {10, 891666667}, {10, 900000000}, 8333333, 0, true },
		{ {10, 891666668}, {10, 900000000}, 8333332, 0, true },
		{ {0, 0}, {1000000, 0}, INT64_C(1000000000000000), 0, true },
		{ {INT64_MAX, 999999999}, {0, 0}, INT64_MIN, 0, false },
		{ {0, 0}, {INT64_MAX, 999999999}, INT64_MAX, 0, true },
		{ {INT64_MAX - 1, 999800000}, {INT64_MAX, 200000}, 400000, 5, true },
		{ {INT64_MAX, 200000}, {INT64_MAX - 1, 999800000}, -400000, 6, true },
	};
	struct repaint_guards good = { .usable = true, .active = true };
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		struct repaint r = { .presented = cases[i].presented,
			.refresh_ns = 8333333, .valid = true };
		int64_t elapsed;
		assert(repaint_elapsed(&r.presented, &cases[i].now, &elapsed));
		assert(elapsed == cases[i].elapsed);
		assert(repaint_delay(&r, 2, &cases[i].now) == cases[i].delay);
		assert(repaint_delay(&r, 0, &cases[i].now) == 0);
		assert(repaint_diag_phase_valid(&r, cases[i].now) == cases[i].phase);
		enum repaint_reason reason = repaint_classify(good,
			repaint_diag_phase_valid(&r, cases[i].now), repaint_delay(&r, 2, &cases[i].now));
		assert(reason == (cases[i].delay ? REPAINT_READY
			: cases[i].phase ? REPAINT_DEADLINE : REPAINT_PHASE));
		struct fake f = {0};
		repaint_frame(&r, 2, 0, &cases[i].now, true, &ops, &f);
		assert(!strcmp(f.calls, cases[i].delay ? "AD" : "CD"));
	}
	struct timespec bad[] = { {-1, 0}, {0, -1}, {0, 1000000000} };
	struct timespec now = {10, 900000000};
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
		int64_t elapsed;
		assert(!repaint_elapsed(&bad[i], &now, &elapsed));
		assert(!repaint_elapsed(&now, &bad[i], &elapsed));
		struct repaint r = { .presented = bad[i], .refresh_ns = 8333333, .valid = true };
		assert(!repaint_delay(&r, 2, &now) && !repaint_diag_phase_valid(&r, now));
		r.presented = now;
		assert(!repaint_delay(&r, 2, &bad[i]) && !repaint_diag_phase_valid(&r, bad[i]));
	}

	struct repaint r = { .presented = {10, 900446424}, .refresh_ns = 8333333, .valid = true };
	struct fake f = {0};
	struct repaint_diagnostics d = {0};
	repaint_frame(&r, 2, 0, &now, true, &ops, &f);
	assert(r.deferred && !strcmp(f.calls, "AD"));
	repaint_diag_armed(&d, &r, now); /* same post-success seam as output frame */
	assert(d.deferred == 1 && d.future == 1 && d.maxahead_ns == 446424);
	assert(d.target.tv_sec == 10 && d.target.tv_nsec == 908333333);
	d.capturing = true;
	repaint_diag_commit(&d, 7, true);
	d.capturing = false;
	/* Chosen clamped target misses here; original presented+refresh would not. */
	repaint_diag_present(&d, 7, true, (struct timespec){10, 912500000});
	assert(d.matched == 1 && d.missed == 1);
	r.presented.tv_nsec = 900000100;
	repaint_diag_armed(&d, &r, now);
	assert(d.future == 2 && d.maxahead_ns == 446424);

	/* Zero budget, failed guard, failed arm and coalescing must not count future. */
	for (int path = 0; path < 4; ++path) {
		r.deferred = path == 3;
		bool coalesced = r.deferred;
		f = (struct fake){ .fail = path == 2 };
		d = (struct repaint_diagnostics){0};
		repaint_frame(&r, path == 0 ? 0 : 2, 0, &now, path != 1, &ops, &f);
		if (!coalesced && r.deferred) {
			repaint_diag_armed(&d, &r, now);
		}
		assert(!d.deferred && !d.future && !d.maxahead_ns);
	}

	/* An unrepresentable diagnostic target is counted, never signed overflow. */
	r = (struct repaint){ .presented = {INT64_MAX, 999999999},
		.refresh_ns = 8333333, .valid = true };
	d = (struct repaint_diagnostics){0};
	repaint_diag_armed(&d, &r, r.presented);
	assert(d.deferred == 1 && !d.refresh_ns);
	d.capturing = true;
	repaint_diag_commit(&d, 8, true);
	assert(d.untracked == 1 && !d.awaiting);
	/* Also guard half-refresh threshold overflow after a representable target. */
	r.presented.tv_nsec = 990000000;
	repaint_diag_armed(&d, &r, r.presented);
	assert(d.refresh_ns == 8333333);
	repaint_diag_commit(&d, 9, true);
	repaint_diag_present(&d, 9, true, (struct timespec){INT64_MAX, 999999999});
	assert(d.untracked == 2 && !d.matched && !d.awaiting);
}

/* Client budget: callbacks go out client_budget ms before the composite. */
static void test_client_budget(void)
{
	assert(repaint_callback_delay(12, 0) == 0);
	assert(repaint_callback_delay(12, 4) == 8);
	assert(repaint_callback_delay(12, 11) == 1);
	assert(repaint_callback_delay(12, 12) == 0); /* does not fit: send now */
	assert(repaint_callback_delay(12, 1000) == 0);

	struct repaint base = { .presented = { 10, 900000000 },
		.refresh_ns = 16666666, .valid = true };
	struct timespec now = { 10, 901000000 };

	/* Held callback: arm composite at 12, callbacks at 12 - 4. */
	struct repaint r = base;
	struct fake f = {0};
	repaint_frame(&r, 3, 4, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AB") && f.delay == 12 && f.callback_delay == 8);
	assert(r.deferred && r.callback_deferred);
	repaint_frame(&r, 3, 4, &now, true, &ops, &f); /* coalesced */
	assert(!strcmp(f.calls, "AB"));
	repaint_callback(&r, &ops, &f);
	assert(!strcmp(f.calls, "ABD") && !r.callback_deferred);
	repaint_callback(&r, &ops, &f); /* stale timer: no duplicate */
	repaint_fire(&r, true, 4, &ops, &f);
	/* After the composite: callbacks for the next one, 4 ms before it. */
	assert(!strcmp(f.calls, "ABDCB") && !r.deferred && r.callback_deferred);
	assert(f.callback_delay == 12); /* floor(16.67 - 4) */

	/* Client budget too large to fit, or disabled compositor budget. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 12, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD") && r.deferred && !r.callback_deferred);
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 0, 4, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "CD") && !r.deferred && !r.callback_deferred);

	/* Callback timer failed to arm: send callbacks now. */
	r = base;
	f = (struct fake){ .callback_fail = true };
	repaint_frame(&r, 3, 4, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ABD") && r.deferred && !r.callback_deferred);

	/* Composite timer wins the race: the held callbacks merge into the
	 * next ones (a callback now would only reach the next composite too). */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 4, &now, true, &ops, &f);
	repaint_fire(&r, true, 4, &ops, &f);
	assert(!strcmp(f.calls, "ABCB") && r.callback_deferred);
	/* Same when execution-time guards block the commit. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 4, &now, true, &ops, &f);
	repaint_fire(&r, false, 4, &ops, &f);
	assert(!strcmp(f.calls, "ABD") && !r.deferred && !r.callback_deferred);

	/* Invalidation releases held callbacks immediately. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 4, &now, true, &ops, &f);
	assert(repaint_invalidate(&r, &ops, &f));
	assert(!strcmp(f.calls, "ABD") && !r.callback_deferred && !r.valid);

	/* An immediate composite releases callbacks planned for a deferred one. */
	r = base;
	f = (struct fake){0};
	r.callback_deferred = true;
	repaint_frame(&r, 0, 4, &now, false, &ops, &f);
	assert(!strcmp(f.calls, "CD") && !r.callback_deferred && r.callbacks_sent);
	repaint_callback(&r, &ops, &f); /* its timer fires late: no duplicate */
	assert(!strcmp(f.calls, "CD"));
}

/*
 * Budgets up to a refresh each: with compositor 5 + client 14 > 16.67 ms the
 * callbacks for a frame go out before the vblank preceding its composite.
 */
static void test_pipelined_callbacks(void)
{
	assert(repaint_next_callback_delay(16666666, 0) == 0);
	assert(repaint_next_callback_delay(16666666, 4) == 12);
	assert(repaint_next_callback_delay(16666666, 14) == 2);
	assert(repaint_next_callback_delay(16666666, 16) == 0); /* 0.67: now */
	assert(repaint_next_callback_delay(16666666, 1000) == 0);
	assert(repaint_next_callback_delay(0, 4) == 0);

	struct repaint r = { .presented = { 10, 900000000 },
		.refresh_ns = 16666666, .valid = true };
	struct timespec now = { 10, 901000000 };
	struct fake f = {0};
	/* First frame: no earlier composite planned callbacks; 10 - 14 < 0: now. */
	repaint_frame(&r, 5, 14, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD") && f.delay == 10 && r.callbacks_sent);
	/* Composite at vblank - 5: the next callbacks 2 ms later, i.e. 19 ms
	 * before the next composite's vblank and before the coming vblank. */
	repaint_fire(&r, true, 14, &ops, &f);
	assert(!strcmp(f.calls, "ADCB") && f.callback_delay == 2 && r.callback_deferred);
	repaint_callback(&r, &ops, &f);
	assert(!strcmp(f.calls, "ADCBD") && r.callbacks_sent);
	/* The vblank: arm the composite, callbacks already went out. */
	r.presented = (struct timespec){ 10, 916666666 };
	now = (struct timespec){ 10, 917000000 };
	repaint_frame(&r, 5, 14, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ADCBDA") && r.deferred);
	repaint_fire(&r, true, 14, &ops, &f);
	assert(!strcmp(f.calls, "ADCBDACB"));

	/* Client budget 0: callbacks right after each composite (a full
	 * refresh to render), none at the following frame event. */
	r = (struct repaint){ .presented = { 10, 900000000 },
		.refresh_ns = 16666666, .valid = true };
	now = (struct timespec){ 10, 901000000 };
	f = (struct fake){0};
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	repaint_fire(&r, true, 0, &ops, &f);
	assert(!strcmp(f.calls, "ADCD"));
	r.presented = (struct timespec){ 10, 916666666 };
	now = (struct timespec){ 10, 917000000 };
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ADCDA"));
	/* Invalid timing after a composite: callbacks now, nothing is predicted. */
	r.valid = false;
	repaint_fire(&r, true, 14, &ops, &f);
	assert(!strcmp(f.calls, "ADCDACD") && !r.callback_deferred);
}

static void test_auto_budget(void)
{
	int budget = 0;
	assert(repaint_parse_compositor_budget("auto", &budget) && budget == REPAINT_BUDGET_AUTO);
	assert(repaint_parse_compositor_budget("AUTO", &budget) && budget == REPAINT_BUDGET_AUTO);
	assert(repaint_parse_compositor_budget("5", &budget) && budget == 5);
	assert(!repaint_parse_compositor_budget("autox", &budget) && budget == 5);

	const int refresh = 16666666;
	struct repaint_estimator e = {0};
	/* Warm-up: a whole refresh, i.e. immediate rendering. */
	assert(repaint_estimator_budget_ns(&e, refresh) == refresh);
	for (int i = 0; i < REPAINT_AUTO_WARMUP - 1; i++) {
		repaint_estimator_sample(&e, 2000000);
	}
	assert(repaint_estimator_budget_ns(&e, refresh) == refresh);
	repaint_estimator_sample(&e, 2000000);
	assert(repaint_estimator_budget_ns(&e, refresh) == 3000000); /* + margin */
	repaint_estimator_sample(&e, 0); /* ignored */
	assert(repaint_estimator_budget_ns(&e, refresh) == 3000000);
	/* Single spikes are ignored, recurring ones count ... */
	repaint_estimator_sample(&e, 9000000);
	repaint_estimator_sample(&e, 3400000);
	assert(repaint_estimator_budget_ns(&e, refresh) == 3000000);
	repaint_estimator_sample(&e, 3400000);
	assert(repaint_estimator_budget_ns(&e, refresh) == 4400000);
	/* ... until it leaves the window. */
	for (int i = 0; i < REPAINT_AUTO_WINDOW; i++) {
		repaint_estimator_sample(&e, 2000000);
	}
	assert(repaint_estimator_budget_ns(&e, refresh) == 3000000);
	/* Misses add a step each, capped; on-time frames shed it slowly. */
	repaint_estimator_outcome(&e, true, refresh);
	repaint_estimator_outcome(&e, true, refresh);
	assert(repaint_estimator_budget_ns(&e, refresh) == 5000000);
	for (int i = 0; i < REPAINT_AUTO_DECAY_FRAMES; i++) {
		repaint_estimator_outcome(&e, false, refresh);
	}
	assert(repaint_estimator_budget_ns(&e, refresh) > 3990000
		&& repaint_estimator_budget_ns(&e, refresh) < 4010000);
	for (int i = 0; i < 40; i++) {
		repaint_estimator_outcome(&e, true, refresh);
	}
	assert(e.penalty_ns == refresh);
	assert(repaint_estimator_budget_ns(&e, refresh) == refresh); /* immediate */
	/* Floor: a tiny latency still leaves the minimum. */
	repaint_estimator_reset(&e);
	for (int i = 0; i < REPAINT_AUTO_WARMUP; i++) {
		repaint_estimator_sample(&e, 1);
	}
	assert(repaint_estimator_budget_ns(&e, refresh) == REPAINT_AUTO_MARGIN_NS + 1);
	assert(repaint_budget_ms(3000000) == 3 && repaint_budget_ms(3000001) == 4);
	assert(repaint_budget_ms(refresh) == 17); /* >= the remaining time: immediate */
}

int main(void)
{
	test_diagnostics();
	test_future_phase();
	test_client_budget();
	test_pipelined_callbacks();
	test_auto_budget();
	int budget = 7;
	const char *bad[] = { "", "-1", "1001", "1ms", "1.5", "1 ",
		"99999999999999999999999999999999" };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
		assert(!repaint_parse_budget(bad[i], &budget));
		assert(budget == 7);
	}
	assert(repaint_parse_budget("0", &budget) && budget == 0);
	assert(repaint_parse_budget("1000", &budget) && budget == 1000);

	struct repaint base = { .presented = { 10, 900000000 },
		.refresh_ns = 16666666, .valid = true };
	struct timespec now = { 10, 901000000 };
	assert(repaint_delay(&base, 3, &now) == 12); /* floor, not round */
	assert(repaint_delay(&base, 16, &now) == 0);
	assert(repaint_delay(&base, 0, &now) == 0);
	struct timespec times[] = { {10, 883333334}, {10, 916666666},
		{11, 0}, {1000000, 0}, {-1, 0}, {10, -1}, {10, 1000000000} };
	for (unsigned i = 0; i < sizeof(times) / sizeof(times[0]); ++i) {
		assert(repaint_delay(&base, 3, &times[i]) == 0);
	}
	struct repaint r = base;
	r.refresh_ns = 0;
	assert(repaint_delay(&r, 3, &now) == 0);
	r.refresh_ns = -1;
	assert(repaint_delay(&r, 3, &now) == 0);
	r = base;
	r.valid = false;
	assert(repaint_delay(&r, 3, &now) == 0);
	r = base;
	r.presented = (struct timespec){-1, 0};
	assert(repaint_delay(&r, 3, &now) == 0);
	r.presented = (struct timespec){10, 1000000000};
	assert(repaint_delay(&r, 3, &now) == 0);
	r = base;
	r.presented = (struct timespec){10, 999000000};
	now = (struct timespec){11, 1000000};
	assert(repaint_delay(&r, 3, &now) == 11); /* second boundary */
	now = (struct timespec){10, 901000000};

	/* Zero budget and every failed guard keep old commit-then-callback path. */
	for (int enabled = 0; enabled < 2; ++enabled) {
		r = base;
		struct fake f = {0};
		repaint_frame(&r, enabled ? 3 : 0, 0, &now, !enabled, &ops, &f);
		assert(!strcmp(f.calls, "CD") && !r.deferred);
	}
	r = base;
	struct fake f = { .scene = 1 };
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD") && f.delay == 12 && r.deferred);
	/* Cursor-only demand and scanout/scene changes must not rearm or callback. */
	f.scene = 2;
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD"));
	repaint_fire(&r, true, 0, &ops, &f);
	/* Client budget 0: the next callbacks right after the composite. */
	assert(!strcmp(f.calls, "ADCD") && f.committed == 2 && !r.deferred);
	repaint_fire(&r, true, 0, &ops, &f);
	assert(!strcmp(f.calls, "ADCD"));

	/* Allocation/arm failure is represented by arm returning false. */
	r = base;
	f = (struct fake){ .fail = true };
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ACD") && !r.deferred);

	/* Mode/disable/reload/destroy cancellation invalidates phase and demand. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(repaint_invalidate(&r, &ops, &f)); /* caller disarms timer and reschedules */
	assert(!r.valid && !r.deferred && !repaint_invalidate(&r, &ops, &f));
	repaint_fire(&r, true, 0, &ops, &f);
	assert(!strcmp(f.calls, "AD"));
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ADCD"));

	/* Changed execution-time guards suppress commit, leaving caller to reschedule. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, 0, &now, true, &ops, &f);
	repaint_fire(&r, false, 0, &ops, &f);
	assert(!strcmp(f.calls, "AD") && !r.deferred);
	return 0;
}
