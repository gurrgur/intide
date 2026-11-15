#undef main

uniform highp vec2 corner_size;
varying highp vec2 v_corner_pos;
uniform highp float corner_radius;

highp float corner_coverage() {
	// A highp varying avoids gl_FragCoord's GLES2 mediump precision floor.
	highp vec2 source_pixel = floor(v_corner_pos);
	highp vec2 pixel = min(source_pixel, corner_size - vec2(1.0) - source_pixel);
	highp vec2 near_delta = max(vec2(corner_radius) - pixel - vec2(0.9375), vec2(0.0));
	highp vec2 far_delta = max(vec2(corner_radius) - pixel - vec2(0.0625), vec2(0.0));
	highp float radius2 = corner_radius * corner_radius;
	if (dot(far_delta, far_delta) <= radius2) {
		return 1.0;
	}
	if (dot(near_delta, near_delta) > radius2) {
		return 0.0;
	}
	highp float covered = 0.0;
	for (int y = 0; y < 8; y++) {
		for (int x = 0; x < 8; x++) {
			highp vec2 sample_pos = source_pixel + (vec2(float(x), float(y)) + vec2(0.5)) / 8.0;
			// Odd-sized central pixels can straddle the mirroring midpoint.
			sample_pos = min(sample_pos, corner_size - sample_pos);
			highp vec2 delta = max(vec2(corner_radius) - sample_pos, vec2(0.0));
			covered += dot(delta, delta) <= radius2 ? 1.0 : 0.0;
		}
	}
	return covered / 64.0;
}

void main() {
	texture_main();
	gl_FragColor *= corner_coverage();
}
