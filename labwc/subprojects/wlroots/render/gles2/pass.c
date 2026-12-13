#include <stdlib.h>
#include <assert.h>
#include <math.h>
#include <drm_fourcc.h>
#include <wlr/types/wlr_buffer.h>
#include <pixman.h>
#include <time.h>
#include <unistd.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/util/transform.h>
#include "render/egl.h"
#include "render/gles2.h"
#include "util/matrix.h"

#define MAX_QUADS 86 // 4kb

static const struct wlr_render_pass_impl render_pass_impl;

static struct wlr_gles2_render_pass *get_render_pass(struct wlr_render_pass *wlr_pass) {
	assert(wlr_pass->impl == &render_pass_impl);
	struct wlr_gles2_render_pass *pass = wl_container_of(wlr_pass, pass, base);
	return pass;
}

static bool render_pass_submit(struct wlr_render_pass *wlr_pass) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_gles2_render_timer *timer = pass->timer;
	bool ok = false;

	push_gles2_debug(renderer);

	if (timer) {
		// clear disjoint flag
		GLint64 disjoint;
		renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
		// set up the query
		renderer->procs.glQueryCounterEXT(timer->id, GL_TIMESTAMP_EXT);
		// get end-of-CPU-work time in GL time domain
		renderer->procs.glGetInteger64vEXT(GL_TIMESTAMP_EXT, &timer->gl_cpu_end);
		// get end-of-CPU-work time in CPU time domain
		clock_gettime(CLOCK_MONOTONIC, &timer->cpu_end);
	}

	if (pass->signal_timeline != NULL) {
		EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, -1);
		if (sync == EGL_NO_SYNC_KHR) {
			goto out;
		}

		int sync_file_fd = wlr_egl_dup_fence_fd(renderer->egl, sync);
		wlr_egl_destroy_sync(renderer->egl, sync);
		if (sync_file_fd < 0) {
			goto out;
		}

		ok = wlr_drm_syncobj_timeline_import_sync_file(pass->signal_timeline, pass->signal_point, sync_file_fd);
		close(sync_file_fd);
		if (!ok) {
			goto out;
		}
	} else {
		glFlush();
	}

	ok = true;

out:
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	pop_gles2_debug(renderer);
	wlr_egl_restore_context(&pass->prev_ctx);

	wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
	wlr_drm_syncobj_timeline_unref(pass->wait_timeline);
	wlr_buffer_unlock(pass->buffer->buffer);
	free(pass);

	return ok;
}

static void render(const struct wlr_box *box, const pixman_region32_t *clip, GLint attrib) {
	pixman_region32_t region;
	pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);

	if (clip) {
		pixman_region32_intersect(&region, &region, clip);
	}

	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(&region, &rects_len);
	if (rects_len == 0) {
		pixman_region32_fini(&region);
		return;
	}

	glEnableVertexAttribArray(attrib);

	for (int i = 0; i < rects_len;) {
		int batch = rects_len - i < MAX_QUADS ? rects_len - i : MAX_QUADS;
		int batch_end = batch + i;

		size_t vert_index = 0;
		GLfloat verts[MAX_QUADS * 6 * 2];
		for (; i < batch_end; i++) {
			const pixman_box32_t *rect = &rects[i];

			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
		}

		glVertexAttribPointer(attrib, 2, GL_FLOAT, GL_FALSE, 0, verts);
		glDrawArrays(GL_TRIANGLES, 0, batch * 6);
	}

	glDisableVertexAttribArray(attrib);

	pixman_region32_fini(&region);
}

static void set_proj_matrix(GLint loc, float proj[9], const struct wlr_box *box) {
	float gl_matrix[9];
	wlr_matrix_identity(gl_matrix);
	wlr_matrix_translate(gl_matrix, box->x, box->y);
	wlr_matrix_scale(gl_matrix, box->width, box->height);
	wlr_matrix_multiply(gl_matrix, proj, gl_matrix);
	glUniformMatrix3fv(loc, 1, GL_FALSE, gl_matrix);
}

static void set_tex_matrix(GLint loc, enum wl_output_transform trans,
		const struct wlr_fbox *box) {
	float tex_matrix[9];
	wlr_matrix_identity(tex_matrix);
	wlr_matrix_translate(tex_matrix, box->x, box->y);
	wlr_matrix_scale(tex_matrix, box->width, box->height);
	wlr_matrix_translate(tex_matrix, .5, .5);

	// since textures have a different origin point we have to transform
	// differently if we are rotating
	if (trans & WL_OUTPUT_TRANSFORM_90) {
		wlr_matrix_transform(tex_matrix, wlr_output_transform_invert(trans));
	} else {
		wlr_matrix_transform(tex_matrix, trans);
	}
	wlr_matrix_translate(tex_matrix, -.5, -.5);

	glUniformMatrix3fv(loc, 1, GL_FALSE, tex_matrix);
}

static void setup_blending(struct wlr_gles2_render_pass *pass,
		enum wlr_render_blend_mode mode) {
	if (pass->dcc_target && pass->opaque_pending && mode != WLR_RENDER_BLEND_MODE_NONE) {
		/* shortcut: submit AMD DCC backdrop writes before blending, until driver coherency is fixed. */
		glFlush();
	}
	pass->opaque_pending = mode == WLR_RENDER_BLEND_MODE_NONE;
	switch (mode) {
	case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:
		glEnable(GL_BLEND);
		break;
	case WLR_RENDER_BLEND_MODE_NONE:
		glDisable(GL_BLEND);
		break;
	}
}

static bool rounded_enabled(const struct wlr_render_rounded_rect *shape) {
	return shape->enabled && shape->box.width > 0 && shape->box.height > 0;
}

static float rounded_radius(const struct wlr_render_rounded_rect *shape) {
	float limit = fminf(shape->box.width, shape->box.height) / 2;
	return fminf(fmaxf(shape->radius, 0), limit);
}

/* Whole pixels touched by @shape */
static void rounded_bounds(const struct wlr_render_rounded_rect *shape,
		pixman_region32_t *region) {
	int x1 = floor(shape->box.x), y1 = floor(shape->box.y);
	int x2 = ceil(shape->box.x + shape->box.width);
	int y2 = ceil(shape->box.y + shape->box.height);
	pixman_region32_init_rect(region, x1, y1, x2 - x1, y2 - y1);
}

/*
 * Whole pixels entirely inside @shape: the rectangle without the corner
 * squares, so its coverage there is exactly one. Shading only the rest keeps
 * the shape's cost to its outline.
 */
static void rounded_core(const struct wlr_render_rounded_rect *shape,
		pixman_region32_t *region) {
	double x1 = shape->box.x, y1 = shape->box.y;
	double x2 = x1 + shape->box.width, y2 = y1 + shape->box.height;
	double r = rounded_radius(shape);
	pixman_box32_t bands[2] = {
		{ ceil(x1), ceil(y1 + r), floor(x2), floor(y2 - r) },
		{ ceil(x1 + r), ceil(y1), floor(x2 - r), floor(y2) },
	};
	pixman_region32_init(region);
	for (int i = 0; i < 2; i++) {
		if (bands[i].x2 > bands[i].x1 && bands[i].y2 > bands[i].y1) {
			pixman_region32_union_rect(region, region, bands[i].x1, bands[i].y1,
				bands[i].x2 - bands[i].x1, bands[i].y2 - bands[i].y1);
		}
	}
}

static void set_rounded_uniforms(GLint box_loc, GLint radius_loc,
		const struct wlr_render_rounded_rect *shape) {
	if (!rounded_enabled(shape)) {
		glUniform1f(radius_loc, -1);
		return;
	}
	glUniform4f(box_loc, shape->box.x + shape->box.width / 2,
		shape->box.y + shape->box.height / 2,
		shape->box.width / 2, shape->box.height / 2);
	glUniform1f(radius_loc, rounded_radius(shape));
}

static void use_rounded_shader(struct wlr_gles2_rounded_shader *shader,
		const struct wlr_box *box, const struct wlr_render_rounded_rect *clip,
		const struct wlr_render_rounded_rect *hole,
		const struct wlr_render_rounded_rect *shadow, float shadow_sigma) {
	glUseProgram(shader->program);
	glUniform4f(shader->pixel_box, box->x, box->y, box->width, box->height);
	set_rounded_uniforms(shader->clip_box, shader->clip_radius, clip);
	set_rounded_uniforms(shader->hole_box, shader->hole_radius, hole);
	bool shadowed = rounded_enabled(shadow) && shadow_sigma > 0;
	if (shadowed) {
		set_rounded_uniforms(shader->shadow_box, shader->shadow_radius, shadow);
	}
	glUniform1f(shader->shadow_sigma, shadowed ? shadow_sigma : 0);
}

static void render_pass_add_texture(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_gles2_texture *texture = gles2_get_texture(options->texture);

	struct wlr_gles2_tex_shader *shader = NULL;

	switch (texture->target) {
	case GL_TEXTURE_2D:
		if (texture->has_alpha) {
			shader = &renderer->shaders.tex_rgba;
		} else {
			shader = &renderer->shaders.tex_rgbx;
		}
		break;
	case GL_TEXTURE_EXTERNAL_OES:
		// EGL_EXT_image_dma_buf_import_modifiers requires
		// GL_OES_EGL_image_external
		assert(renderer->exts.OES_egl_image_external);
		shader = &renderer->shaders.tex_ext;
		break;
	default:
		abort();
	}

	struct wlr_box dst_box;
	struct wlr_fbox src_fbox;
	wlr_render_texture_options_get_src_box(options, &src_fbox);
	wlr_render_texture_options_get_dst_box(options, &dst_box);
	float alpha = wlr_render_texture_options_get_alpha(options);

	src_fbox.x /= options->texture->width;
	src_fbox.y /= options->texture->height;
	src_fbox.width /= options->texture->width;
	src_fbox.height /= options->texture->height;

	push_gles2_debug(renderer);

	if (options->wait_timeline != NULL &&
			(options->wait_timeline != pass->wait_timeline || options->wait_point != pass->wait_point)) {
		int sync_file_fd =
			wlr_drm_syncobj_timeline_export_sync_file(options->wait_timeline, options->wait_point);
		if (sync_file_fd < 0) {
			goto out;
		}

		EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, sync_file_fd);
		close(sync_file_fd);
		if (sync == EGL_NO_SYNC_KHR) {
			goto out;
		}

		bool ok = wlr_egl_wait_sync(renderer->egl, sync);
		wlr_egl_destroy_sync(renderer->egl, sync);
		if (!ok) {
			goto out;
		}
		wlr_drm_syncobj_timeline_ref(options->wait_timeline);
		wlr_drm_syncobj_timeline_unref(pass->wait_timeline);
		pass->wait_timeline = options->wait_timeline;
		pass->wait_point = options->wait_point;
	}

	enum wlr_render_blend_mode blend_mode = !texture->has_alpha && alpha == 1.0 ?
		WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;

	/* With a rounded clip only its outline needs the rounded shader. */
	const struct wlr_render_rounded_rect *rounded = &options->rounded_clip;
	pixman_region32_t plain, edge;
	pixman_region32_init_rect(&plain, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
	if (options->clip) {
		pixman_region32_intersect(&plain, &plain, options->clip);
	}
	pixman_region32_init(&edge);
	if (rounded_enabled(rounded) && renderer->wlr_renderer.features.rounded) {
		pixman_region32_t bounds, core;
		rounded_bounds(rounded, &bounds);
		rounded_core(rounded, &core);
		pixman_region32_intersect(&plain, &plain, &bounds);
		pixman_region32_subtract(&edge, &plain, &core);
		pixman_region32_intersect(&plain, &plain, &core);
		pixman_region32_fini(&bounds);
		pixman_region32_fini(&core);
	}

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(texture->target, texture->tex);

	switch (options->filter_mode) {
	case WLR_SCALE_FILTER_BILINEAR:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		break;
	case WLR_SCALE_FILTER_NEAREST:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		break;
	}

	/*
	 * The blended outline goes first: the parts are disjoint, and opaque
	 * then blended draws cost a flush on AMD DCC targets (setup_blending).
	 */
	if (pixman_region32_not_empty(&edge)) {
		enum wlr_gles2_rounded_source source =
			texture->target == GL_TEXTURE_EXTERNAL_OES ? WLR_GLES2_ROUNDED_EXTERNAL :
			texture->has_alpha ? WLR_GLES2_ROUNDED_RGBA : WLR_GLES2_ROUNDED_RGBX;
		struct wlr_gles2_rounded_shader *rshader = &renderer->shaders.rounded[source];
		setup_blending(pass, WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
		use_rounded_shader(rshader, &dst_box, rounded, &(struct wlr_render_rounded_rect){0},
			&(struct wlr_render_rounded_rect){0}, 0);
		glUniform1i(rshader->tex, 0);
		glUniform1f(rshader->alpha, alpha);
		set_proj_matrix(rshader->proj, pass->projection_matrix, &dst_box);
		set_tex_matrix(rshader->tex_proj, options->transform, &src_fbox);
		render(&dst_box, &edge, rshader->pos_attrib);
	}

	if (pixman_region32_not_empty(&plain)) {
		setup_blending(pass, blend_mode);
		glUseProgram(shader->program);
		glUniform1i(shader->tex, 0);
		glUniform1f(shader->alpha, alpha);
		set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
		set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);
		render(&dst_box, &plain, shader->pos_attrib);
	}

	pixman_region32_fini(&plain);
	pixman_region32_fini(&edge);
	glBindTexture(texture->target, 0);
out:
	pop_gles2_debug(renderer);
}

static void render_pass_add_rect(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;

	const struct wlr_render_color *color = &options->color;
	struct wlr_box box;
	struct wlr_buffer *wlr_buffer = pass->buffer->buffer;
	wlr_render_rect_options_get_box(options, wlr_buffer, &box);

	push_gles2_debug(renderer);
	enum wlr_render_blend_mode blend_mode =
		color->a == 1.0 ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;

	bool shaped = renderer->wlr_renderer.features.rounded &&
		(rounded_enabled(&options->rounded_clip) || rounded_enabled(&options->rounded_hole)
		|| (rounded_enabled(&options->shadow) && options->shadow_sigma > 0));
	if (shaped) {
		/*
		 * Draw rounded shapes only where they can have coverage: inside the
		 * clip, outside the hole's core. Inside the clip's core with no hole
		 * or shadow, coverage is one and the plain quad shader is enough.
		 */
		pixman_region32_t region, plain;
		pixman_region32_init_rect(&region, box.x, box.y, box.width, box.height);
		if (options->clip) {
			pixman_region32_intersect(&region, &region, options->clip);
		}
		pixman_region32_init(&plain);
		if (rounded_enabled(&options->rounded_clip)) {
			pixman_region32_t bounds;
			rounded_bounds(&options->rounded_clip, &bounds);
			pixman_region32_intersect(&region, &region, &bounds);
			pixman_region32_fini(&bounds);
			if (!rounded_enabled(&options->rounded_hole) && !rounded_enabled(&options->shadow)) {
				rounded_core(&options->rounded_clip, &plain);
				pixman_region32_intersect(&plain, &plain, &region);
				pixman_region32_subtract(&region, &region, &plain);
			}
		}
		if (rounded_enabled(&options->rounded_hole)) {
			pixman_region32_t core;
			rounded_core(&options->rounded_hole, &core);
			pixman_region32_subtract(&region, &region, &core);
			pixman_region32_fini(&core);
		}
		/* As with textures, draw disjoint blended edges before the opaque core. */
		if (pixman_region32_not_empty(&region)) {
			struct wlr_gles2_rounded_shader *shader =
				&renderer->shaders.rounded[WLR_GLES2_ROUNDED_QUAD];
			setup_blending(pass, WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
			use_rounded_shader(shader, &box, &options->rounded_clip,
				&options->rounded_hole, &options->shadow, options->shadow_sigma);
			set_proj_matrix(shader->proj, pass->projection_matrix, &box);
			glUniform4f(shader->color, color->r, color->g, color->b, color->a);
			render(&box, &region, shader->pos_attrib);
		}
		if (pixman_region32_not_empty(&plain)) {
			setup_blending(pass, blend_mode);
			glUseProgram(renderer->shaders.quad.program);
			set_proj_matrix(renderer->shaders.quad.proj, pass->projection_matrix, &box);
			glUniform4f(renderer->shaders.quad.color, color->r, color->g, color->b, color->a);
			render(&box, &plain, renderer->shaders.quad.pos_attrib);
		}
		pixman_region32_fini(&region);
		pixman_region32_fini(&plain);
	} else if (blend_mode == WLR_RENDER_BLEND_MODE_NONE &&
			options->clip == NULL &&
			box.x == 0 && box.y == 0 &&
			box.width == wlr_buffer->width &&
			box.height == wlr_buffer->height) {
		pass->opaque_pending = true;
		glClearColor(color->r, color->g, color->b, color->a);
		glClear(GL_COLOR_BUFFER_BIT);
	} else {
		if (blend_mode == WLR_RENDER_BLEND_MODE_NONE && pass->dcc_target &&
				!pass->opaque_pending && (int64_t)box.width * box.height <= 65536) {
			/* An opaque color blends to itself: stay blended rather than
			 * pay a flush when blending resumes, e.g. for border edges. */
			blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED;
		}
		setup_blending(pass, blend_mode);
		glUseProgram(renderer->shaders.quad.program);
		set_proj_matrix(renderer->shaders.quad.proj, pass->projection_matrix, &box);
		glUniform4f(renderer->shaders.quad.color, color->r, color->g, color->b, color->a);
		render(&box, options->clip, renderer->shaders.quad.pos_attrib);
	}

	pop_gles2_debug(renderer);
}

static const struct wlr_render_pass_impl render_pass_impl = {
	.submit = render_pass_submit,
	.add_texture = render_pass_add_texture,
	.add_rect = render_pass_add_rect,
};

static const char *reset_status_str(GLenum status) {
	switch (status) {
	case GL_GUILTY_CONTEXT_RESET_KHR:
		return "guilty";
	case GL_INNOCENT_CONTEXT_RESET_KHR:
		return "innocent";
	case GL_UNKNOWN_CONTEXT_RESET_KHR:
		return "unknown";
	default:
		return "<invalid>";
	}
}

struct wlr_gles2_render_pass *begin_gles2_buffer_pass(struct wlr_gles2_buffer *buffer,
		struct wlr_egl_context *prev_ctx, struct wlr_gles2_render_timer *timer,
		struct wlr_drm_syncobj_timeline *signal_timeline, uint64_t signal_point) {
	struct wlr_gles2_renderer *renderer = buffer->renderer;
	struct wlr_buffer *wlr_buffer = buffer->buffer;

	if (renderer->procs.glGetGraphicsResetStatusKHR) {
		GLenum status = renderer->procs.glGetGraphicsResetStatusKHR();
		if (status != GL_NO_ERROR) {
			wlr_log(WLR_ERROR, "GPU reset (%s)", reset_status_str(status));
			wl_signal_emit_mutable(&renderer->wlr_renderer.events.lost, NULL);
			return NULL;
		}
	}

	GLint fbo = gles2_buffer_get_fbo(buffer);
	if (!fbo) {
		return NULL;
	}

	struct wlr_gles2_render_pass *pass = calloc(1, sizeof(*pass));
	if (pass == NULL) {
		return NULL;
	}

	wlr_render_pass_init(&pass->base, &render_pass_impl);
	wlr_buffer_lock(wlr_buffer);
	pass->buffer = buffer;
	pass->timer = timer;
	pass->prev_ctx = *prev_ctx;
	struct wlr_dmabuf_attributes dmabuf;
	pass->dcc_target = wlr_buffer_get_dmabuf(wlr_buffer, &dmabuf) &&
		IS_AMD_FMT_MOD(dmabuf.modifier) && AMD_FMT_MOD_GET(DCC, dmabuf.modifier);
	if (signal_timeline != NULL) {
		pass->signal_timeline = wlr_drm_syncobj_timeline_ref(signal_timeline);
		pass->signal_point = signal_point;
	}

	matrix_projection(pass->projection_matrix, wlr_buffer->width, wlr_buffer->height,
		WL_OUTPUT_TRANSFORM_FLIPPED_180);

	push_gles2_debug(renderer);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);

	glViewport(0, 0, wlr_buffer->width, wlr_buffer->height);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_SCISSOR_TEST);
	pop_gles2_debug(renderer);

	return pass;
}
