// SPDX-License-Identifier: MIT
#include <sys/eventfd.h>
#include "backend/drm/drm.c"

static int move_error;
static bool reject_cursor;
static struct drm_mode_cursor2 last_cursor;
static struct wlr_dmabuf_attributes attrs;
static unsigned cursor_calls;
static unsigned close_calls;

int drmModeMoveCursor(int fd, uint32_t crtc, int x, int y) {
	assert(crtc == 42 && x == 12 && y == -9);
	errno = move_error;
	return -move_error;
}

int drmIoctl(int fd, unsigned long request, void *arg) {
	assert(request == DRM_IOCTL_MODE_CURSOR2);
	last_cursor = *(struct drm_mode_cursor2 *)arg;
	cursor_calls++;
	return reject_cursor ? -1 : 0;
}

int drmPrimeFDToHandle(int fd, int dmabuf_fd, uint32_t *handle) {
	assert(dmabuf_fd == attrs.fd[0]);
	*handle = 23;
	return 0;
}

int drmCloseBufferHandle(int fd, uint32_t handle) {
	assert(handle == 23);
	close_calls++;
	return 0;
}

bool wlr_buffer_get_dmabuf(struct wlr_buffer *buffer,
		struct wlr_dmabuf_attributes *out) {
	*out = attrs;
	return true;
}

bool get_drm_prop(int fd, uint32_t obj, uint32_t prop, uint64_t *value) {
	*value = 0;
	return true;
}

void output_disable_hardware_cursor(struct wlr_output *output) {
	abort(); // No restore failure expected in this test.
}

int main(void) {
	struct wlr_session session = { .active = true };
	struct wlr_drm_backend drm = { .session = &session };
	struct wlr_drm_plane cursor = {0};
	struct wlr_drm_crtc crtc = { .id = 42, .cursor = &cursor };
	struct wlr_drm_connector conn = {
		.backend = &drm, .crtc = &crtc, .output.enabled = true,
		.cursor_x = 12, .cursor_y = -9, .cursor_hotspot_x = 3, .cursor_hotspot_y = 6,
	};

	struct wlr_buffer buffer = { .width = 64, .height = 64 };
	attrs = (struct wlr_dmabuf_attributes){
		.format = DRM_FORMAT_ARGB8888, .modifier = DRM_FORMAT_MOD_LINEAR,
		.n_planes = 1, .stride = { 256 }, .fd = { eventfd(1, EFD_CLOEXEC) },
	};
	assert(attrs.fd[0] >= 0);
	assert(drm_legacy_cursor_update(&conn, &buffer));
	assert(cursor_calls == 1 && close_calls == 1);
	assert(last_cursor.flags == (DRM_MODE_CURSOR_BO | DRM_MODE_CURSOR_MOVE));
	assert(last_cursor.crtc_id == 42 && last_cursor.handle == 23);
	assert(last_cursor.width == 64 && last_cursor.height == 64);
	assert(last_cursor.x == 12 && last_cursor.y == -9);
	assert(last_cursor.hot_x == 3 && last_cursor.hot_y == 6);

	attrs.stride[0] = 512;
	assert(!drm_legacy_cursor_update(&conn, &buffer));
	assert(cursor_calls == 1 && close_calls == 1);
	attrs.stride[0] = 256;

	struct wlr_drm_connector_state state = { .connector = &conn, .active = true };
	conn.cursor_enabled = true;
	crtc.legacy_cursor_buffer = &buffer;
	assert(drm_legacy_cursor_prepare(&state, false) && cursor_calls == 1);
	reject_cursor = true;
	assert(!drm_legacy_cursor_prepare(&state, true));
	assert(!state.legacy_cursor_suspended && crtc.legacy_cursor_buffer == &buffer);
	reject_cursor = false;
	assert(drm_legacy_cursor_prepare(&state, true) && state.legacy_cursor_suspended);
	assert(last_cursor.flags == DRM_MODE_CURSOR_BO && last_cursor.handle == 0);
	drm_legacy_cursor_finish(&state, false);
	assert(cursor_calls == 4 && close_calls == 2);
	assert(last_cursor.handle == 23 && crtc.legacy_cursor_buffer == &buffer);
	assert(close(attrs.fd[0]) == 0);

	assert(drm_legacy_cursor_move(&conn));
	struct wlr_drm_page_flip pending;
	conn.pending_page_flip = &pending;
	move_error = EBUSY;
	assert(drm_legacy_cursor_move(&conn) && conn.legacy_cursor_move_pending);
	conn.pending_page_flip = NULL;
	assert(!drm_legacy_cursor_move(&conn) && !conn.legacy_cursor_move_pending);
	move_error = ENOTSUP;
	assert(!drm_legacy_cursor_move(&conn));
}
