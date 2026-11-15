/* SPDX-License-Identifier: GPL-2.0-only
 * cc -std=c11 -Wall -Wextra -Werror -Ilabwc/include \
 *   packaging/arch-labwc/test-overview-gesture.c -lm -o /tmp/test-overview-gesture
 *
 * Fake dispatch (requires configured build-labwc-fork headers, not a compositor):
 * cc -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror \
 *   -D_POSIX_C_SOURCE=200809L -DTEST_OVERVIEW_DISPATCH -DWLR_USE_UNSTABLE \
 *   -Ibuild-labwc-fork/include -Ilabwc/include \
 *   -Ibuild-labwc-fork/subprojects/wlroots/include -Ilabwc/subprojects/wlroots/include \
 *   $(pkg-config --cflags libxml-2.0 glib-2.0 pangocairo pixman-1 libdrm) \
 *   packaging/arch-labwc/test-overview-gesture.c \
 *   $(pkg-config --libs wayland-server) -lm -o /tmp/test-overview-dispatch
 */
#include <assert.h>
#include <stdio.h>
#include "input/overview-gesture.h"

static void near(double a, double b) { assert(fabs(a - b) < 1e-9); }

static void test_softening(void)
{
	for (int i = -40; i < 200; ++i) {
		double raw = i / 100.0;
		near(overview_gesture_unsoften(overview_gesture_soften(raw, true), true), raw);
		/* Unreachable edges asymptote; inversion intentionally capped. */
		if (fabs(raw) < .4) {
			near(overview_gesture_unsoften(overview_gesture_soften(raw, false), false), raw);
		}
	}
	near(overview_gesture_soften(.85, true), .85);
	assert(overview_gesture_soften(100, true) <= 1.04);
	assert(overview_gesture_soften(-100, true) >= -.04);
	assert(overview_gesture_soften(100, false) <= .04);
}

static void test_threshold_and_axis(void)
{
	struct overview_gesture_tracker g;
	overview_gesture_start(&g, false, false);
	assert(!overview_gesture_motion(&g, 0, 0, -15));
	assert(overview_gesture_motion(&g, 1, 0, -1));
	assert(!g.horizontal && g.direction == 1);
	overview_gesture_claim(&g, 0, true);
	near(g.progress, 0); /* no threshold jump */
	assert(!overview_gesture_motion(&g, 2, -1000, -30));
	assert(!g.horizontal); /* locked even with huge perpendicular motion */
	near(g.progress, .1);
	overview_gesture_start(&g, true, false);
	assert(!overview_gesture_motion(&g, 0, 3, 0));
	assert(overview_gesture_motion(&g, 1, 1, 0));
	assert(g.horizontal && g.direction == -1);
	overview_gesture_claim(&g, 0, true);
	overview_gesture_motion(&g, 2, 40, 0);
	near(g.progress, .1);
	overview_gesture_motion(&g, 3, -80, 0);
	assert(g.progress < 0 && g.progress >= -.04);
	/* Taking over a partially open animation preserves its picture. */
	overview_gesture_claim(&g, .6, true);
	g.offset = 0;
	overview_gesture_motion(&g, 4, 0, 0);
	near(g.progress, .6);
	overview_gesture_start(&g, false, true);
	assert(overview_gesture_motion(&g, 1, 0, 46));
	assert(g.direction == 1);
	overview_gesture_claim(&g, 0, true);
	near(g.progress, .1);
}

static void test_release(void)
{
	struct overview_gesture_tracker g;
	unsigned ms;
	overview_gesture_start(&g, false, false);
	assert(overview_gesture_motion(&g, 0, 0, -16));
	overview_gesture_claim(&g, 0, true);
	overview_gesture_motion(&g, 10, 0, -30);
	near(overview_gesture_velocity(&g, 10), .01);
	assert(overview_gesture_release(&g, 10, false, &ms)); /* fast short flick */
	assert(ms >= 100 && ms <= 400);
	overview_gesture_start(&g, false, false);
	overview_gesture_motion(&g, 0, 0, -16);
	overview_gesture_claim(&g, .8, true);
	overview_gesture_motion(&g, 10, 0, 30);
	assert(g.progress > .5);
	assert(!overview_gesture_release(&g, 10, false, &ms)); /* reversal velocity wins */
	overview_gesture_start(&g, false, false);
	overview_gesture_motion(&g, 0, 0, -16);
	overview_gesture_claim(&g, 0, true);
	overview_gesture_motion(&g, 10, 0, -240);
	overview_gesture_motion(&g, 100, 0, 240); /* reverse before release */
	assert(!overview_gesture_release(&g, 251, false, &ms));
	near(overview_gesture_velocity(&g, 251), 0);
	assert(ms == 100);
	g.progress = .8;
	g.reachable = true;
	assert(!overview_gesture_release(&g, 500, true, &ms));
	assert(ms == 400);
	g.reachable = false;
	assert(!overview_gesture_release(&g, 500, false, &ms));
	g.reachable = true;
	g.progress = .5;
	assert(overview_gesture_release(&g, 500, false, &ms));
	g.progress = .499999;
	assert(!overview_gesture_release(&g, 500, false, &ms));
}

static void test_history(void)
{
	struct overview_gesture_tracker g;
	overview_gesture_start(&g, false, false);
	overview_gesture_motion(&g, UINT32_MAX - 10, 0, -16);
	overview_gesture_claim(&g, 0, true);
	overview_gesture_motion(&g, UINT32_MAX - 10, 0, -3);
	overview_gesture_motion(&g, 9, 0, -3);
	near(overview_gesture_velocity(&g, 9), 6.0 / 20 / 300);
	for (uint32_t t = 10; t < 10000; ++t) {
		overview_gesture_motion(&g, t, 0, -1);
		assert(g.count <= 151);
	}
	near(overview_gesture_velocity(&g, 9999), 1.0 / 300);
	assert(g.count == 151);
	overview_gesture_trim(&g, 10149);
	assert(g.count == 1); /* exactly 150 ms retained */
	overview_gesture_trim(&g, 10150);
	assert(g.count == 0);
	double before = g.progress;
	assert(!overview_gesture_motion(&g, 10151, NAN, 0));
	near(g.progress, before);
}

#ifdef TEST_OVERVIEW_DISPATCH
#include "test-overview-dispatch.h"
#include "test-overview-touch-dispatch.h"
#endif

int main(void)
{
	test_softening();
	test_threshold_and_axis();
	test_release();
	test_history();
#ifdef TEST_OVERVIEW_DISPATCH
	test_dispatch();
	test_touch_dispatch();
#endif
	puts("overview gesture tracker: OK");
	return 0;
}
