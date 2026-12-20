/* Exact-point waits are pass-local; failed waits must never suppress a retry. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/gles2.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include "render/egl.h"
#include "render/gles2.h"
#include "render/wlr_renderer.h"

static PFNEGLCREATESYNCKHRPROC real_create;
static PFNEGLWAITSYNCKHRPROC real_wait;
static PFNEGLDESTROYSYNCKHRPROC real_destroy;
static size_t creates, waits, destroys;
static bool fail_create, fail_wait;

static EGLSyncKHR counted_create(EGLDisplay display, EGLenum type, const EGLint *attribs) {
	creates++;
	if (fail_create) {
		fail_create = false;
		return EGL_NO_SYNC_KHR;
	}
	return real_create(display, type, attribs);
}

static EGLint counted_wait(EGLDisplay display, EGLSyncKHR sync, EGLint flags) {
	waits++;
	if (fail_wait) {
		fail_wait = false;
		return EGL_FALSE;
	}
	return real_wait(display, sync, flags);
}

static EGLBoolean counted_destroy(EGLDisplay display, EGLSyncKHR sync) {
	destroys++;
	return real_destroy(display, sync);
}

static void counts(size_t create, size_t wait, size_t destroy) {
	assert(creates == create && waits == wait && destroys == destroy);
}

static void draw(struct wlr_render_pass *pass, struct wlr_texture *texture,
		struct wlr_drm_syncobj_timeline *timeline, uint64_t point, int x) {
	wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
		.texture = texture, .dst_box = {x, 0, 1, 1},
		.wait_timeline = timeline, .wait_point = point,
	});
}

int main(void) {
	if (!getenv("INTIDE_TEST_RENDERER")) return 77;
	struct wl_display *display = wl_display_create();
	assert(display);
	struct wlr_backend *backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
	assert(backend);
	struct wlr_renderer *renderer = wlr_renderer_autocreate(backend);
	assert(renderer);
	if (!wlr_renderer_is_gles2(renderer) || !renderer->features.timeline) {
		wlr_renderer_destroy(renderer);
		wlr_backend_destroy(backend);
		wl_display_destroy(display);
		return 77;
	}
	struct wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
	assert(allocator);
	const struct wlr_drm_format *format = wlr_drm_format_set_get(
		wlr_renderer_get_render_formats(renderer), DRM_FORMAT_ARGB8888);
	assert(format);
	struct wlr_buffer *target = wlr_allocator_create_buffer(allocator, 16, 1, format);
	assert(target);
	uint32_t red = 0xffff0000;
	struct wlr_texture *texture = wlr_texture_from_pixels(renderer, DRM_FORMAT_ARGB8888, 4, 1, 1, &red);
	assert(texture);
	int drm_fd = wlr_renderer_get_drm_fd(renderer);
	struct wlr_drm_syncobj_timeline *a = wlr_drm_syncobj_timeline_create(drm_fd);
	struct wlr_drm_syncobj_timeline *b = wlr_drm_syncobj_timeline_create(drm_fd);
	struct wlr_drm_syncobj_timeline *c = wlr_drm_syncobj_timeline_create(drm_fd);
	assert(a && b && c);
	assert(wlr_drm_syncobj_timeline_signal(a, 3));
	assert(wlr_drm_syncobj_timeline_signal(b, 2));
	struct wlr_egl *egl = gles2_get_renderer(renderer)->egl;
	real_create = egl->procs.eglCreateSyncKHR;
	real_wait = egl->procs.eglWaitSyncKHR;
	real_destroy = egl->procs.eglDestroySyncKHR;
	assert(real_create && real_wait && real_destroy);
	egl->procs.eglCreateSyncKHR = counted_create;
	egl->procs.eglWaitSyncKHR = counted_wait;
	egl->procs.eglDestroySyncKHR = counted_destroy;

	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, target, NULL);
	assert(pass);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.color = {0, 0, 1, 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});
	for (int bin = 0; bin < 64; bin++) {
		draw(pass, texture, a, 1, 0);
		/* Border-bin rects between client bins must not invalidate the wait. */
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, 1, 1}, .color = {0},
		});
	}
	counts(1, 1, 1);
	assert(a->n_refs == 2);
	draw(pass, texture, a, 2, 1);
	counts(2, 2, 2);
	draw(pass, texture, a, 1, 2); /* Lower points are not inferred satisfied. */
	counts(3, 3, 3);
	draw(pass, texture, b, 1, 3); /* Same point, different timeline. */
	counts(4, 4, 4);
	assert(a->n_refs == 1 && b->n_refs == 2);
	draw(pass, texture, NULL, 0, 10);
	draw(pass, texture, b, 1, 11);
	counts(4, 4, 4);
	fail_wait = true;
	draw(pass, texture, b, 2, 4);
	counts(5, 5, 5);
	draw(pass, texture, b, 1, 11); /* Failure retains the last successful key. */
	counts(5, 5, 5);
	draw(pass, texture, b, 2, 5);
	counts(6, 6, 6);
	fail_create = true;
	draw(pass, texture, a, 3, 6);
	counts(7, 6, 6);
	assert(a->n_refs == 1 && b->n_refs == 2);
	draw(pass, texture, a, 3, 7);
	counts(8, 7, 7);
	assert(a->n_refs == 2 && b->n_refs == 1);
	draw(pass, texture, c, 1, 8); /* Unmaterialized fence: export fails. */
	counts(8, 7, 7);
	assert(a->n_refs == 2 && c->n_refs == 1);
	assert(wlr_drm_syncobj_timeline_signal(c, 1));
	draw(pass, texture, c, 1, 9);
	counts(9, 8, 8);
	assert(a->n_refs == 1 && c->n_refs == 2);
	assert(wlr_render_pass_submit(pass));
	assert(a->n_refs == 1 && b->n_refs == 1 && c->n_refs == 1);

	struct wlr_texture *result = wlr_texture_from_buffer(renderer, target);
	assert(result);
	uint32_t pixels[16];
	assert(wlr_texture_read_pixels(result, &(struct wlr_texture_read_pixels_options){
		.data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = sizeof(pixels),
	}));
	wlr_texture_destroy(result);
	for (int x = 0; x < 16; x++) {
		bool drawn = x < 4 || x == 5 || x == 7 || x == 9 || x == 10 || x == 11;
		assert(pixels[x] == (drawn ? red : 0xff0000ff));
	}

	/* No cross-pass caching; both successful and failed submit release refs. */
	pass = wlr_renderer_begin_buffer_pass(renderer, target,
		&(struct wlr_buffer_pass_options){.signal_timeline = a, .signal_point = 4});
	assert(pass);
	draw(pass, texture, c, 1, 12);
	counts(10, 9, 9);
	assert(a->n_refs == 2 && c->n_refs == 2);
	fail_create = true;
	assert(!wlr_render_pass_submit(pass));
	counts(11, 9, 9);
	assert(a->n_refs == 1 && c->n_refs == 1);
	pass = wlr_renderer_begin_buffer_pass(renderer, target,
		&(struct wlr_buffer_pass_options){.signal_timeline = a, .signal_point = 4});
	assert(pass);
	draw(pass, texture, c, 1, 13);
	counts(12, 10, 10);
	assert(wlr_render_pass_submit(pass));
	counts(13, 10, 11);
	assert(a->n_refs == 1 && b->n_refs == 1 && c->n_refs == 1);

	egl->procs.eglCreateSyncKHR = real_create;
	egl->procs.eglWaitSyncKHR = real_wait;
	egl->procs.eglDestroySyncKHR = real_destroy;
	wlr_drm_syncobj_timeline_unref(a);
	wlr_drm_syncobj_timeline_unref(b);
	wlr_drm_syncobj_timeline_unref(c);
	wlr_texture_destroy(texture);
	wlr_buffer_drop(target);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(display);
	puts("GLES2 waits: 64 repeated bins -> 1 wait; exact keys, retries, pixels and pass refs OK");
	return 0;
}
