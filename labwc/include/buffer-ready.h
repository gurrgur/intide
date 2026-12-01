/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_BUFFER_READY_H
#define LABWC_BUFFER_READY_H

struct wlr_compositor;

/* Hold surface commits until their dmabuf write fences signal. */
void buffer_ready_init(struct wlr_compositor *compositor);
void buffer_ready_finish(void);
/* Print and reset hold statistics (on SIGHUP). */
void buffer_ready_report(void);

#endif
