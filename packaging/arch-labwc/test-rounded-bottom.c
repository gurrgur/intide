#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "common/rounded-bottom.h"

static bool contains(pixman_region32_t *r, int x, int y)
{
	return pixman_region32_contains_point(r, x, y, NULL);
}

int main(void)
{
	pixman_region32_t outer, inner, ring, overlap;
	pixman_region32_init(&outer);
	pixman_region32_init(&inner);
	pixman_region32_init(&ring);
	pixman_region32_init(&overlap);
	/* Same coordinates/radii as SSD with 1px border and an 8px corner. */
	rounded_bottom_region(&outer, 0, 0, 102, 81, 8);
	rounded_bottom_region(&inner, 1, 0, 100, 80, 7);
	pixman_region32_subtract(&ring, &outer, &inner);
	assert(!contains(&outer, 0, 80));
	assert(!contains(&outer, 101, 80));
	assert(!contains(&inner, 1, 79));
	assert(!contains(&inner, 100, 79));
	assert(contains(&inner, 50, 79));
	assert(contains(&ring, 50, 80));
	assert(contains(&ring, 1, 77)); /* Border follows the arc, not the old edge. */
	assert(!contains(&ring, 0, 77));
	assert(contains(&inner, 1, 0)); /* Top content remains square below titlebar. */
	assert(contains(&inner, 100, 0));
	pixman_region32_intersect(&overlap, &ring, &inner);
	assert(pixman_region32_empty(&overlap));
	for (int y = 0; y < 81; ++y) {
		for (int x = 0; x < 102; ++x) {
			assert(contains(&outer, x, y) == contains(&outer, 101 - x, y));
		}
	}
	/* Outline-only CSD: both inner content and outer frame round all four corners. */
	rounded_frame_region(&outer, -1, -1, 102, 82, 8);
	rounded_frame_region(&inner, 0, 0, 100, 80, 7);
	for (int y = 0; y <= 79; y += 79) {
		for (int x = 0; x <= 99; x += 99) {
			assert(!contains(&inner, x, y));
		}
	}
	assert(contains(&inner, 50, 0) && contains(&inner, 50, 79));
	pixman_region32_subtract(&ring, &outer, &inner);
	pixman_region32_intersect(&overlap, &ring, &inner);
	assert(pixman_region32_empty(&overlap));
	assert(contains(&ring, 50, -1) && contains(&ring, 50, 80));
	/* Zero radius/square-state reset; short/narrow clients; zero-sized clients. */
	rounded_bottom_region(&inner, 0, 0, 100, 80, 0);
	assert(contains(&inner, 0, 79) && contains(&inner, 99, 79));
	rounded_bottom_region(&inner, 0, 0, 2, 1, 100);
	assert(contains(&inner, 0, 0) && contains(&inner, 1, 0));
	rounded_bottom_region(&inner, 0, 0, 0, 0, 8);
	assert(pixman_region32_empty(&inner));
	pixman_region32_fini(&outer);
	pixman_region32_fini(&inner);
	pixman_region32_fini(&ring);
	pixman_region32_fini(&overlap);
	puts("PASS: bottom/all-four client clipping, curved outline, symmetry, square/tiny geometry");
	return 0;
}
