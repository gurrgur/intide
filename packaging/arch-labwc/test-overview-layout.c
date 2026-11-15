/* Compile with src/overview-layout.c, -I include and -lm; no compositor/display. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "overview.h"

static unsigned failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #expr, name); ++failures; } } while (0)
static void check(const char *name, const struct overview_layout_input *in,
	int n, double x, double y, double w, double h, double gap, double max_scale)
{
	struct overview_layout_slot out[256], repeat[256];
	assert(n <= 256);
	memset(out, 0, sizeof(out)); memset(repeat, 0, sizeof(repeat));
	overview_layout(in, n, x, y, w, h, gap, max_scale, out);
	overview_layout(in, n, x, y, w, h, gap, max_scale, repeat);
	CHECK(!memcmp(out, repeat, sizeof(out)));
	const double eps = 1e-7;
	for (int i = 0; i < n; ++i) {
		double iw = fmax(1, in[i].width) * out[i].scale;
		double ih = fmax(1, in[i].height) * out[i].scale;
		CHECK(isfinite(out[i].x) && isfinite(out[i].y) && isfinite(out[i].scale));
		CHECK(out[i].scale > 0 && out[i].scale <= max_scale + eps);
		CHECK(fabs(out[i].scale - out[0].scale) < eps);
		CHECK(out[i].x >= x - eps && out[i].y >= y - eps);
		CHECK(out[i].x + iw <= x + fmax(1, w) + eps);
		CHECK(out[i].y + ih <= y + fmax(1, h) + eps);
		for (int j = 0; j < i; ++j) {
			double jw = fmax(1, in[j].width) * out[j].scale;
			double jh = fmax(1, in[j].height) * out[j].scale;
			CHECK(out[i].x + iw <= out[j].x + eps || out[j].x + jw <= out[i].x + eps
				|| out[i].y + ih <= out[j].y + eps || out[j].y + jh <= out[i].y + eps);
		}
	}
}
int main(void)
{
	assert(overview_ease_out_cubic(0) == 0);
	assert(overview_ease_out_cubic(1) == 1);
	const double dt = 1e-6;
	assert(fabs(overview_ease_out_cubic(dt) / dt - 3) < 1e-5);
	assert(fabs((1 - overview_ease_out_cubic(1 - dt)) / dt) < 1e-5);
	for (int i = 1; i <= 100; ++i) {
		assert(overview_ease_out_cubic(i / 100.0) >= overview_ease_out_cubic((i - 1) / 100.0));
	}
	struct overview_layout_slot guard = {17, 29, .5};
	overview_layout(NULL, 0, 0, 0, 0, 0, 32, 1, &guard);
	assert(guard.x == 17 && guard.y == 29 && guard.scale == .5);
	struct overview_layout_input single[] = {{300, 180}};
	struct overview_layout_slot slot;
	overview_layout(single, 1, 100, 200, 600, 400, 32, 1, &slot);
	assert(slot.x == 250 && slot.y == 310 && slot.scale == 1);
	struct overview_layout_input varied[100];
	for (int i = 0; i < 100; ++i) varied[i] = (struct overview_layout_input){200 + (i*137)%1200, 100 + (i*89)%900};
	for (int n = 1; n <= 30; ++n) check("normal variable windows", varied, n, -200, 73, 988, 516, 32, 1);
	check("many windows tiny area", varied, 100, 10, 20, 40, 30, 32, 1);
	check("one pixel effective area", varied, 10, 4, 7, 0, 0, 32, 1);
	struct overview_layout_input huge[] = {{100000, 70000}, {90000, 80000}};
	check("huge windows need scale below .01", huge, 2, 0, 0, 100, 70, 32, 1);
	check("small max scale respected", single, 1, 0, 0, 300, 200, 32, .001);
	struct overview_layout_input zero[] = {{0, -1}, {-4, 0}, {1, 1}};
	check("empty view geometry fallback", zero, 3, 0, 0, 100, 80, -8, 1);
	if (failures) { fprintf(stderr, "FAIL overview layout: %u invariant violations\n", failures); return 1; }
	puts("PASS overview layout: bounds, overlap, aspect/uniform scale, determinism, huge/tiny/degenerate inputs");
	return 0;
}
