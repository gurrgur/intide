/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "common/repaint.h"
#include "common/repaint-diagnostics.h"

struct fake {
	char calls[64];
	int count, delay, scene, committed;
	bool timer, fail;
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
static void commit(void *data)
{
	struct fake *fake = data;
	call(fake, 'C');
	fake->committed = fake->scene;
}
static void done(void *data) { call(data, 'D'); }
static const struct repaint_ops ops = { arm, commit, done };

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
	assert(!repaint_diag_phase_valid(&repaint, (struct timespec){10, 994999999}));
	repaint.valid = false;
	assert(!repaint_diag_phase_valid(&repaint, (struct timespec){11, 0}));
	repaint.valid = true;
	struct repaint_diagnostics d = {0};
	repaint_diag_armed(&d, &repaint);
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
	repaint_diag_armed(&d, &repaint);
	repaint_diag_present(&d, 42, true, (struct timespec){11, 20000000});
	assert(d.awaiting && !d.matched && !d.missed);
	repaint_diag_present(&d, 43, true, (struct timespec){11, 9999999});
	assert(!d.awaiting && d.matched == 1 && !d.missed); /* half-refresh minus 1ns */
	repaint_diag_present(&d, 43, true, (struct timespec){11, 20000000});
	assert(d.matched == 1); /* duplicate cannot double-count */

	repaint.presented.tv_sec = 10;
	repaint_diag_armed(&d, &repaint);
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

int main(void)
{
	test_diagnostics();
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
	struct timespec times[] = { {10, 899999999}, {10, 916666666},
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
		repaint_frame(&r, enabled ? 3 : 0, &now, !enabled, &ops, &f);
		assert(!strcmp(f.calls, "CD") && !r.deferred);
	}
	r = base;
	struct fake f = { .scene = 1 };
	repaint_frame(&r, 3, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD") && f.delay == 12 && r.deferred);
	/* Cursor-only demand and scanout/scene changes must not rearm or callback. */
	f.scene = 2;
	repaint_frame(&r, 3, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "AD"));
	repaint_fire(&r, true, &ops, &f);
	assert(!strcmp(f.calls, "ADC") && f.committed == 2 && !r.deferred);
	repaint_fire(&r, true, &ops, &f);
	assert(!strcmp(f.calls, "ADC"));

	/* Allocation/arm failure is represented by arm returning false. */
	r = base;
	f = (struct fake){ .fail = true };
	repaint_frame(&r, 3, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ACD") && !r.deferred);

	/* Mode/disable/reload/destroy cancellation invalidates phase and demand. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, &now, true, &ops, &f);
	assert(repaint_invalidate(&r)); /* caller disarms timer and reschedules */
	assert(!r.valid && !r.deferred && !repaint_invalidate(&r));
	repaint_fire(&r, true, &ops, &f);
	assert(!strcmp(f.calls, "AD"));
	repaint_frame(&r, 3, &now, true, &ops, &f);
	assert(!strcmp(f.calls, "ADCD"));

	/* Changed execution-time guards suppress commit, leaving caller to reschedule. */
	r = base;
	f = (struct fake){0};
	repaint_frame(&r, 3, &now, true, &ops, &f);
	repaint_fire(&r, false, &ops, &f);
	assert(!strcmp(f.calls, "AD") && !r.deferred);
	return 0;
}
