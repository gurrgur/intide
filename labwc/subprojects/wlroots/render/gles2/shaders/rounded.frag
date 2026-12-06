// Rounded-rectangle coverage for quads and textures. The source is chosen by
// a definition prepended at compile time; without one this is the quad variant.
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
varying vec2 v_pos;

#if defined(SOURCE_TEXTURE_RGBA) || defined(SOURCE_TEXTURE_RGBX)
uniform sampler2D tex;
uniform float alpha;
#elif defined(SOURCE_TEXTURE_EXTERNAL)
uniform samplerExternalOES texture0;
uniform float alpha;
#else
uniform vec4 color;
#endif

// Shapes: center.xy and half size.zw in pixels; a negative radius disables.
uniform vec4 clip_box;
uniform float clip_radius;
uniform vec4 hole_box;
uniform float hole_radius;
uniform vec4 shadow_box;
uniform float shadow_radius;
uniform float shadow_sigma; // > 0 enables the shadow

// Signed distance to a rounded rectangle, negative inside
float rounded_distance(vec4 box, float radius) {
	vec2 q = abs(v_pos - box.xy) - box.zw + radius;
	return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
}

// erf, Abramowitz & Stegun 7.1.27 (max error 5e-4)
float erf_approx(float x) {
	float a = abs(x);
	float t = 1.0 + (0.278393 + (0.230389 + (0.000972 + 0.078108 * a) * a) * a) * a;
	t *= t;
	return sign(x) * (1.0 - 1.0 / (t * t));
}

void main() {
	float coverage = 1.0;
	if (clip_radius >= 0.0) {
		coverage *= clamp(0.5 - rounded_distance(clip_box, clip_radius), 0.0, 1.0);
	}
	if (hole_radius >= 0.0) {
		coverage *= clamp(0.5 + rounded_distance(hole_box, hole_radius), 0.0, 1.0);
	}
	if (shadow_sigma > 0.0) {
		float d = rounded_distance(shadow_box, shadow_radius);
		coverage *= 0.5 - 0.5 * erf_approx(d / (shadow_sigma * 1.41421356));
	}
#if defined(SOURCE_TEXTURE_RGBA)
	gl_FragColor = texture2D(tex, v_texcoord) * (alpha * coverage);
#elif defined(SOURCE_TEXTURE_RGBX)
	gl_FragColor = vec4(texture2D(tex, v_texcoord).rgb, 1.0) * (alpha * coverage);
#elif defined(SOURCE_TEXTURE_EXTERNAL)
	gl_FragColor = texture2D(texture0, v_texcoord) * (alpha * coverage);
#else
	gl_FragColor = color * coverage;
#endif
}
