/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "common/repaint.h"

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

int main(void)
{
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
