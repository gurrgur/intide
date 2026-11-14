/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "common/fd-util.h"
#include "labwc.h"
#include "performance-inspector-protocol.h"
#include "performance-inspector.h"
#include "view.h"
#include "workspaces.h"
#include "decorations.h"
#include "inspector-xdg-client-protocol.h"
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <assert.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
static void *error_control;
static size_t error_control_size;
#endif
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wlr/render/dmabuf.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_shm.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_xdg_shell.h>

int __wrap_main(void);
__typeof__(desktop_focus_view) __wrap_desktop_focus_view;
__typeof__(recvmsg) __wrap_recvmsg;
__typeof__(close) __wrap_close;
__typeof__(wl_event_loop_add_fd) __wrap_wl_event_loop_add_fd;
__typeof__(socketpair) __wrap_socketpair;
__typeof__(fork) __wrap_fork;
__typeof__(ioctl) __wrap_ioctl;
__typeof__(wl_event_source_timer_update) __wrap_wl_event_source_timer_update;
__typeof__(wlr_linux_drm_syncobj_v1_get_pending_state)
    __wrap_wlr_linux_drm_syncobj_v1_get_pending_state;
__typeof__(wlr_drm_syncobj_timeline_ref) __wrap_wlr_drm_syncobj_timeline_ref;
__typeof__(wlr_drm_syncobj_timeline_unref)
    __wrap_wlr_drm_syncobj_timeline_unref;
__typeof__(wlr_drm_syncobj_timeline_waiter_init)
    __wrap_wlr_drm_syncobj_timeline_waiter_init;
__typeof__(wlr_drm_syncobj_timeline_waiter_finish)
    __wrap_wlr_drm_syncobj_timeline_waiter_finish;
__typeof__(wlr_drm_syncobj_timeline_check)
    __wrap_wlr_drm_syncobj_timeline_check;
__typeof__(wlr_buffer_get_shm) __wrap_wlr_buffer_get_shm;
__typeof__(wlr_buffer_get_dmabuf) __wrap_wlr_buffer_get_dmabuf;

/* Link the exact backend object used by labwc. Replace OS/driver boundaries,
 * not pairing/transport/lifecycle logic. Real wlroots protocol handles commits.
 */
static int recv_error, closes_on_error;
static wl_event_loop_fd_func_t socket_callback;
static void *socket_data;
static int socket_fd;
ssize_t __real_recvmsg(int fd, struct msghdr *msg, int flags);
ssize_t __wrap_recvmsg(int fd, struct msghdr *msg, int flags) {
  if (recv_error && fd == socket_fd) {
    /* Leave msg, its input capacity and all ancillary storage untouched. */
#if defined(__SANITIZE_ADDRESS__)
    /* Make any parse of unwritten ancillary bytes fail deterministically. */
    error_control = msg->msg_control; error_control_size = msg->msg_controllen;
    __asan_poison_memory_region(error_control, error_control_size);
#endif
    errno = recv_error;
    return -1;
  }
  return __real_recvmsg(fd, msg, flags);
}
int __real_close(int fd);
int __wrap_close(int fd) {
  if (recv_error) { assert(fd == socket_fd); ++closes_on_error; }
  return __real_close(fd);
}
struct wl_event_source *__real_wl_event_loop_add_fd(struct wl_event_loop *loop,
 int fd, uint32_t mask, wl_event_loop_fd_func_t callback, void *data);
struct wl_event_source *__wrap_wl_event_loop_add_fd(struct wl_event_loop *loop,
 int fd, uint32_t mask, wl_event_loop_fd_func_t callback, void *data) {
  int type; socklen_t size = sizeof(type);
  if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) == 0 && type == SOCK_SEQPACKET) {
    socket_callback = callback; socket_data = data; socket_fd = fd;
  }
  return __real_wl_event_loop_add_fd(loop, fd, mask, callback, data);
}
static void destroy_fixture_view(struct view *view) {
  /* Detach fixture listeners explicitly: LTO can inline through --wrap. */
  assert(!view->mapped && view->creation_id && view->type == LAB_XDG_SHELL_VIEW);
  struct xdg_toplevel_view *xdg = wl_container_of(view, xdg, base);
  assert(wl_list_empty(&xdg->xdg_surface->popups));
  xdg->xdg_surface->data = NULL;
  xdg->xdg_surface = NULL;
  wl_list_remove(&xdg->set_app_id.link);
  wl_list_remove(&xdg->request_show_window_menu.link);
  wl_list_remove(&xdg->set_parent.link);
  wl_list_remove(&xdg->new_popup.link);
  wl_list_remove(&view->commit.link);
  if (view->pending_configure_timeout) {
    wl_event_source_remove(view->pending_configure_timeout);
    view->pending_configure_timeout = NULL;
  }
  mappable_disconnect(&view->mappable);
  wl_list_remove(&view->request_move.link); wl_list_remove(&view->request_resize.link);
  wl_list_remove(&view->request_minimize.link); wl_list_remove(&view->request_maximize.link);
  wl_list_remove(&view->request_fullscreen.link); wl_list_remove(&view->set_title.link);
  wl_list_remove(&view->destroy.link); wl_list_remove(&view->capture.on_capture_source_destroy.link);
  wlr_scene_node_destroy(&view->capture.scene->tree.node);
  wlr_scene_node_destroy(&view->scene_tree->node);
  wl_list_remove(&view->link); free(view->title); free(view->app_id); free(view);
}
static int peer = -1, spawns, focused;
static pid_t fake_child = 4242;
static struct wlr_surface *surface;
static bool explicit_mode, available, signaled, waiter_fail, dma_mode, dma_fail,
    dma_error, unknown_mode, expire_wait;
static int fence_fd = -1;
static int dma_planes = 1, plane_fences[4], plane_backend_fds[4];
static struct wlr_linux_drm_syncobj_surface_v1_state explicit_state;
static struct wlr_drm_syncobj_timeline fake_timeline;
static struct wl_listener capture_surface;
int __real_wl_event_source_timer_update(struct wl_event_source *source, int ms);
int __wrap_wl_event_source_timer_update(struct wl_event_source *source,
                                        int ms) {
  return __real_wl_event_source_timer_update(
      source, expire_wait && ms == 10000 ? 1 : ms);
}
void __wrap_desktop_focus_view(struct view *view, bool raise) {
  (void)view;
  assert(raise);
  ++focused;
}
int __real_socketpair(int domain, int type, int protocol, int sv[2]);
int __wrap_socketpair(int domain, int type, int protocol, int sv[2]) {
  int ret = __real_socketpair(domain, type, protocol, sv);
  if (!ret) {
    peer = dup(sv[1]);
    assert(peer >= 0);
  }
  return ret;
}
pid_t __wrap_fork(void) {
  ++spawns;
  return fake_child;
}
struct wlr_linux_drm_syncobj_surface_v1_state *
__wrap_wlr_linux_drm_syncobj_v1_get_pending_state(struct wlr_surface *s) {
  (void)s;
  return explicit_mode ? &explicit_state : NULL;
}
struct wlr_drm_syncobj_timeline *
__wrap_wlr_drm_syncobj_timeline_ref(struct wlr_drm_syncobj_timeline *t) {
  return t;
}
void __wrap_wlr_drm_syncobj_timeline_unref(struct wlr_drm_syncobj_timeline *t) {
  (void)t;
}
static int fake_timeline_ready(int fd, uint32_t mask, void *data) {
  (void)mask;
  uint64_t value;
  assert(read(fd, &value, sizeof(value)) == sizeof(value));
  struct wlr_drm_syncobj_timeline_waiter *w = data;
  w->callback(w);
  return 0;
}
bool __wrap_wlr_drm_syncobj_timeline_waiter_init(
    struct wlr_drm_syncobj_timeline_waiter *w,
    struct wlr_drm_syncobj_timeline *t, uint64_t point, uint32_t flags,
    struct wl_event_loop *loop,
    wlr_drm_syncobj_timeline_ready_callback callback) {
  assert(t == &fake_timeline && point == 9 &&
         flags == 0); /* SIGNALED, not AVAILABLE */
  if (waiter_fail) {
    return false;
  }
  w->ev_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  assert(w->ev_fd >= 0);
  fence_fd = dup(w->ev_fd);
  assert(fence_fd >= 0);
  w->callback = callback;
  w->event_source = wl_event_loop_add_fd(loop, w->ev_fd, WL_EVENT_READABLE,
                                         fake_timeline_ready, w);
  assert(w->event_source);
  return true;
}
void __wrap_wlr_drm_syncobj_timeline_waiter_finish(
    struct wlr_drm_syncobj_timeline_waiter *w) {
  wl_event_source_remove(w->event_source);
  close(w->ev_fd);
}
bool __wrap_wlr_drm_syncobj_timeline_check(struct wlr_drm_syncobj_timeline *t,
                                           uint64_t point, uint32_t flags,
                                           bool *result) {
  assert(t == &fake_timeline && point == 9 && flags == 0);
  (void)available;
  *result = signaled;
  return true;
}
bool __real_wlr_buffer_get_shm(struct wlr_buffer *b,
                               struct wlr_shm_attributes *a);
bool __wrap_wlr_buffer_get_shm(struct wlr_buffer *b,
                               struct wlr_shm_attributes *a) {
  return !dma_mode && !unknown_mode && __real_wlr_buffer_get_shm(b, a);
}
bool __real_wlr_buffer_get_dmabuf(struct wlr_buffer *b,
                                  struct wlr_dmabuf_attributes *a);
bool __wrap_wlr_buffer_get_dmabuf(struct wlr_buffer *b,
                                  struct wlr_dmabuf_attributes *a) {
  if (!dma_mode) {
    return __real_wlr_buffer_get_dmabuf(b, a);
  }
  memset(a, 0, sizeof(*a));
  a->n_planes = dma_planes;
  for (int i = 0; i < dma_planes; ++i) { a->fd[i] = 9182 + i; }
  return true;
}
int __wrap_ioctl(int fd, unsigned long request, ...) {
  va_list ap;
  va_start(ap, request);
  void *arg = va_arg(ap, void *);
  va_end(ap);
  if (request == SYNC_IOC_FILE_INFO) {
    struct sync_file_info *info = arg;
    info->status = dma_error ? -1 : 1;
    return 0;
  }
  assert(fd >= 9182 && fd < 9182 + dma_planes && request == DMA_BUF_IOCTL_EXPORT_SYNC_FILE);
  struct dma_buf_export_sync_file *export = arg;
  assert(export->flags == DMA_BUF_SYNC_READ);
  if (dma_fail) {
    errno = ENOTTY;
    return -1;
  }
  export->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  assert(export->fd >= 0);
  fence_fd = dup(export->fd);
  assert(fence_fd >= 0);
  plane_fences[fd - 9182] = fence_fd;
  plane_backend_fds[fd - 9182] = export->fd;
  return 0;
}
static void capture(struct wl_listener *l, void *data) {
  (void)l;
  surface = data;
}
static void reject(struct wl_listener *l, void *data) {
  (void)l;
  (void)data;
  surface->pending_rejected = true;
}
static void dispatch(void) {
  assert(wl_event_loop_dispatch(server.wl_event_loop, 0) == 0);
  wl_display_flush_clients(server.wl_display);
}
static struct wfde_inspector_packet receive(void) {
  struct wfde_inspector_packet p;
  assert(recv(peer, &p, sizeof(p), MSG_DONTWAIT) == sizeof(p));
  assert(sizeof(p) == 384);
  assert(p.magic == WFDE_INSPECTOR_MAGIC &&
         p.version == WFDE_INSPECTOR_VERSION && p.session && p.sequence);
  return p;
}
static void empty_at(int line) {
  struct wfde_inspector_packet p;
  ssize_t n = recv(peer, &p, sizeof(p), MSG_DONTWAIT);
  if (n != -1 || errno != EAGAIN) {
    fprintf(stderr, "unexpected packet at line %d: bytes=%zd type=%u ready=%u flags=%u\n",
      line, n, n > 0 ? p.type : 0, n > 0 ? p.ready_kind : 0, n > 0 ? p.flags : 0);
  }
  assert(n == -1 && errno == EAGAIN);
}
#define empty() empty_at(__LINE__)
static void drain(void) {
  struct wfde_inspector_packet p;
  while (recv(peer, &p, sizeof(p), MSG_DONTWAIT) > 0) {
  }
}
static void receive_error(int error, int expected_closes) {
  int guard[2]; assert(pipe(guard) == 0);
  closes_on_error = 0; recv_error = error;
  assert(socket_callback(socket_fd, WL_EVENT_READABLE, socket_data) == 0);
#if defined(__SANITIZE_ADDRESS__)
  __asan_unpoison_memory_region(error_control, error_control_size);
#endif
  assert(errno == error && closes_on_error == expected_closes);
  recv_error = 0;
  assert(fcntl(guard[0], F_GETFD) >= 0 && fcntl(guard[1], F_GETFD) >= 0);
  close(guard[0]); close(guard[1]);
}
static void hello(void) {
  struct wfde_inspector_packet p = {.magic = WFDE_INSPECTOR_MAGIC,
                                    .version = WFDE_INSPECTOR_VERSION,
                                    .type = WFDE_PI_CLIENT_HELLO};
  assert(send(peer, &p, sizeof(p), MSG_NOSIGNAL) == sizeof(p));
  dispatch();
  assert(receive().type == WFDE_PI_HELLO);
}
static void signal_fence(void) {
  uint64_t value = 1;
  assert(write(fence_fd, &value, sizeof(value)) == sizeof(value));
  close(fence_fd);
  fence_fd = -1;
  dispatch();
}
static struct wl_compositor *client_compositor;
static struct wl_shm *client_shm;
static struct wl_subcompositor *client_subcompositor;
static struct xdg_wm_base *client_xdg;
static void xdg_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
  (void)data; xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener xdg_listener = { .ping = xdg_ping };
static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version) {
  (void)data;
  (void)version;
  if (!strcmp(interface, "wl_compositor")) {
    client_compositor =
        wl_registry_bind(registry, name, &wl_compositor_interface, 6);
  }
  if (!strcmp(interface, "wl_shm")) {
    client_shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
  }
  if (!strcmp(interface, "xdg_wm_base")) {
    client_xdg = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    xdg_wm_base_add_listener(client_xdg, &xdg_listener, NULL);
  }
  if (!strcmp(interface, "wl_subcompositor")) {
    client_subcompositor =
        wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
  }
}
static void global_remove(void *data, struct wl_registry *registry,
                          uint32_t name) {
  (void)data;
  (void)registry;
  (void)name;
}
static const struct wl_registry_listener registry_listener = {global,
                                                              global_remove};
static struct wl_display *client_display;
static void flush_client(void) {
  assert(wl_display_flush(client_display) >= 0);
  dispatch();
  struct pollfd p = {.fd = wl_display_get_fd(client_display), .events = POLLIN};
  if (poll(&p, 1, 0) > 0) {
    assert(wl_display_dispatch(client_display) >= 0);
  }
}
static void callback_done(void *data, struct wl_callback *callback,
                          uint32_t time) {
  (void)data;
  (void)time;
  wl_callback_destroy(callback);
}
static const struct wl_callback_listener callback_listener = {callback_done};
static void callback_batch(struct wl_surface *s, unsigned count) {
  for (unsigned i = 0; i < count; ++i) {
    wl_callback_add_listener(wl_surface_frame(s), &callback_listener, NULL);
  }
  wl_surface_commit(s);
  flush_client();
  struct timespec ts = {1, 0};
  wlr_surface_send_frame_done(surface, &ts);
}
static struct wfde_inspector_packet commit_buffer(struct wl_surface *s,
                                                  struct wl_buffer *b) {
  wl_surface_attach(s, b, 0, 0);
  wl_surface_commit(s);
  flush_client();
  struct wfde_inspector_packet p = receive();
  if (p.type == WFDE_PI_SURFACE) {
    p = receive();
  }
  assert(p.type == WFDE_PI_COMMIT && p.commit_ns && p.sample_id);
  return p;
}
static void xdg_configure(void *data, struct xdg_surface *xdg, uint32_t serial) {
  (void)data; xdg_surface_ack_configure(xdg, serial);
}
static const struct xdg_surface_listener xdg_surface_listener = { .configure = xdg_configure };
static void actual_first_views(void) {
  assert(client_xdg && wl_list_empty(&server.views));
  struct wl_surface *roots[2]; struct xdg_surface *xdgs[2]; struct xdg_toplevel *tops[2];
  struct view *views[2];
  uint64_t first_surface_id = 0;
  for (unsigned i = 0; i < 2; ++i) {
    roots[i] = wl_compositor_create_surface(client_compositor); flush_client();
    struct wfde_inspector_packet p = receive(); assert(!p.view_id);
    struct wlr_surface *root = surface;
    if (!i) { first_surface_id = p.surface_id; }
    xdgs[i] = xdg_wm_base_get_xdg_surface(client_xdg, roots[i]);
    xdg_surface_add_listener(xdgs[i], &xdg_surface_listener, NULL);
    tops[i] = xdg_surface_get_toplevel(xdgs[i]);
    wl_callback_add_listener(wl_surface_frame(roots[i]), &callback_listener, NULL);
    wl_surface_commit(roots[i]); flush_client();
    struct view *view = wl_container_of(server.views.next, view, link);
    assert(view->surface == root && view->creation_id == i + 1);
    views[i] = view;
    struct timespec when = {1, 0}; wlr_surface_send_frame_done(root, &when); flush_client();
    p = receive(); assert(p.type == WFDE_PI_SURFACE && p.view_id == i + 1);
    p = receive(); assert(p.type == WFDE_PI_CALLBACK && p.view_id == i + 1);
    empty();
  }
  assert(server.next_view_creation_id == 3);
  struct wl_surface *child = wl_compositor_create_surface(client_compositor); flush_client();
  struct wfde_inspector_packet p = receive(); assert(!p.view_id);
  struct wl_subsurface *sub = wl_subcompositor_get_subsurface(client_subcompositor, child, roots[0]);
  wl_surface_commit(child); flush_client(); p = receive();
  assert(p.view_id == 1 && p.parent_id == first_surface_id && p.flags & WFDE_PI_SUBSURFACE);
  struct wl_surface *nonview = wl_compositor_create_surface(client_compositor); flush_client();
  p = receive(); assert(p.view_id == 0 && p.parent_id == 0);
  wl_surface_commit(nonview); flush_client(); empty();
  wl_subsurface_destroy(sub); wl_surface_destroy(child); wl_surface_destroy(nonview);
  flush_client(); drain();
  for (unsigned i = 0; i < 2; ++i) {
    destroy_fixture_view(views[i]);
    xdg_toplevel_destroy(tops[i]); xdg_surface_destroy(xdgs[i]); wl_surface_destroy(roots[i]);
  }
  flush_client(); drain(); assert(wl_list_empty(&server.views));
}
int __wrap_main(void) {
  assert(server.next_view_creation_id == 1); /* actual src/main.c initializer */
  server.wl_display = wl_display_create();
  assert(server.wl_display);
  server.wl_event_loop = wl_display_get_event_loop(server.wl_display);
  wl_list_init(&server.views);
  wl_list_init(&server.outputs);
  server.scene = wlr_scene_create(); assert(server.scene);
  server.output_layout = wlr_output_layout_create(server.wl_display);
  server.seat.cursor = wlr_cursor_create(); assert(server.seat.cursor);
  struct workspace workspace = {0};
  for (unsigned i = 0; i < 3; ++i) { workspace.view_trees[i] = wlr_scene_tree_create(&server.scene->tree); }
  server.workspaces.current = &workspace;
  kde_server_decoration_init();
  xdg_shell_init();
  server.compositor = wlr_compositor_create(server.wl_display, 6, NULL);
  assert(server.compositor);
  assert(wlr_subcompositor_create(server.wl_display));
  uint32_t formats[] = {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888};
  assert(wlr_shm_create(server.wl_display, 1, formats, 2));
  capture_surface.notify = capture;
  wl_signal_add(&server.compositor->events.new_surface, &capture_surface);
  performance_inspector_init();
  performance_inspector_action();
  assert(spawns == 1);
  performance_inspector_action();
  assert(spawns == 1);
  receive_error(EAGAIN, 0);
  receive_error(EINTR, 0);
  /* Malformed handshake closes capture; live child still prevents duplicate. */
  char bad = 0;
  assert(send(peer, &bad, 1, MSG_NOSIGNAL) == 1);
  dispatch();
  performance_inspector_action();
  assert(spawns == 1);
  close(peer);
  performance_inspector_child_exit(4242);
  performance_inspector_action();
  assert(spawns == 2);
  hello();
  empty();
  int fds[2];
  assert(__real_socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
  struct wl_client *client = wl_client_create(server.wl_display, fds[0]);
  assert(client);
  client_display = wl_display_connect_to_fd(fds[1]);
  assert(client_display);
  struct wl_registry *registry = wl_display_get_registry(client_display);
  wl_registry_add_listener(registry, &registry_listener, NULL);
  flush_client();
  assert(client_compositor && client_shm);
  actual_first_views();
  struct wl_surface *s = wl_compositor_create_surface(client_compositor);
  flush_client();
  assert(surface);
  struct wfde_inspector_packet identity = receive();
  assert(identity.type == WFDE_PI_SURFACE && identity.client_id &&
         identity.surface_id && identity.pid == getpid());
  uint64_t id = identity.surface_id;
  struct timespec ts = {1, 0};
  wlr_surface_send_frame_done(surface, &ts);
  empty(); /* empty callbacks */
  callback_batch(s, 2);
  struct wfde_inspector_packet cb = receive();
  assert(cb.type == WFDE_PI_CALLBACK && cb.callback_count == 2 &&
         cb.flags & WFDE_PI_BATCHED);
  wl_surface_commit(s);
  flush_client();
  empty(); /* no-buffer preserves pairing */
  wl_surface_attach(s, NULL, 0, 0);
  wl_surface_commit(s);
  flush_client();
  empty(); /* detach also preserves pairing */
  int shmfd = memfd_create("inspector-test", MFD_CLOEXEC);
  assert(shmfd >= 0 && ftruncate(shmfd, 4096) == 0);
  struct wl_shm_pool *pool = wl_shm_create_pool(client_shm, shmfd, 4096);
  struct wl_buffer *buffer =
      wl_shm_pool_create_buffer(pool, 0, 16, 16, 64, WL_SHM_FORMAT_ARGB8888);
  close(shmfd);
  struct wfde_inspector_packet p = commit_buffer(s, buffer), ready = receive();
  assert(p.flags & WFDE_PI_PAIRED);
  assert(p.callback_ns == cb.callback_ns && p.callback_count == 2);
  assert(ready.type == WFDE_PI_READY && ready.ready_kind == WFDE_PI_SHM &&
         ready.ready_ns == p.commit_ns && ready.sample_id == p.sample_id);
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(p.flags & WFDE_PI_UNSOLICITED);
  assert(!p.callback_ns);
  callback_batch(s, 1);
  cb = receive();
  callback_batch(s, 1);
  cb = receive();
  assert(cb.flags & WFDE_PI_SUPERSEDED);
  /* Cache retains accepted receipt pairing; applying cached state creates no
   * duplicate. */
  uint32_t seq = wlr_surface_lock_pending(surface);
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(p.flags & WFDE_PI_CACHED);
  assert(p.callback_ns == cb.callback_ns);
  wlr_surface_unlock_cached(surface, seq);
  empty();
  explicit_mode = true;
  explicit_state.acquire_timeline = &fake_timeline;
  explicit_state.acquire_point = 9;
  p = commit_buffer(s, buffer);
  empty();
  available = true;
  dispatch();
  empty(); /* materialized != signaled */
  signaled = true;
  signal_fence();
  ready = receive();
  assert(ready.ready_kind == WFDE_PI_EXPLICIT && ready.ready_ns >= p.commit_ns);
  signaled = false;
  p = commit_buffer(s, buffer);
  signal_fence();
  ready = receive();
  assert(!ready.ready_ns && ready.flags & WFDE_PI_FENCE_ERROR);
  waiter_fail = true;
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(!ready.ready_ns && ready.ready_kind == WFDE_PI_UNKNOWN);
  waiter_fail = false;
  expire_wait = true;
  p = commit_buffer(s, buffer);
  close(fence_fd);
  fence_fd = -1;
  assert(wl_event_loop_dispatch(server.wl_event_loop, 20) == 0);
  ready = receive();
  assert(!ready.ready_ns && ready.flags & WFDE_PI_LIMIT);
  expire_wait = false;
  explicit_mode = false;
  dma_mode = true;
  p = commit_buffer(s, buffer);
  empty();
  signal_fence();
  ready = receive();
  assert(ready.ready_kind == WFDE_PI_IMPLICIT && ready.ready_ns >= p.commit_ns);
  /* Four-plane samples complete only after every producer fence signals. */
  dma_planes = 4;
  p = commit_buffer(s, buffer); empty();
  for (int i = 0; i < 4; ++i) {
    uint64_t one = 1; assert(write(plane_fences[i], &one, sizeof(one)) == sizeof(one));
    close(plane_fences[i]); dispatch();
    if (i < 3) { empty(); }
  }
  ready = receive(); assert(ready.ready_kind == WFDE_PI_IMPLICIT && ready.ready_ns >= p.commit_ns);
  for (int i = 0; i < 4; ++i) { assert(fcntl(plane_backend_fds[i], F_GETFD) < 0 && errno == EBADF); }
  /* One failed plane cancels all remaining sources and closes their FDs. */
  p = commit_buffer(s, buffer); dma_error = true;
  uint64_t one = 1; assert(write(plane_fences[1], &one, sizeof(one)) == sizeof(one));
  dispatch(); ready = receive(); assert(!ready.ready_ns && ready.flags & WFDE_PI_FENCE_ERROR);
  for (int i = 0; i < 4; ++i) {
    assert(fcntl(plane_backend_fds[i], F_GETFD) < 0 && errno == EBADF);
    assert(write(plane_fences[i], &one, sizeof(one)) == sizeof(one)); close(plane_fences[i]);
  }
  dispatch(); empty(); dma_planes = 1; dma_error = false; fence_fd = -1;
  dma_error = true;
  p = commit_buffer(s, buffer);
  signal_fence();
  ready = receive();
  assert(!ready.ready_ns && ready.flags & WFDE_PI_FENCE_ERROR);
  dma_error = false;
  dma_fail = true;
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(!ready.ready_ns && ready.flags & WFDE_PI_FENCE_ERROR);
  dma_fail = false;
  dma_mode = false;
  unknown_mode = true;
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(!ready.ready_ns && ready.ready_kind == WFDE_PI_UNKNOWN);
  unknown_mode = false;
  /* Real helper view peer credentials, never app_id, determine focus. */
  struct view view = {.surface = surface,
                      .creation_id = 7,
                      .app_id = "labwc-performance-inspector"};
  wl_list_insert(&server.views, &view.link);
  performance_inspector_action();
  assert(!focused && spawns == 2);
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(p.view_id == 7);
  /* Real synchronized subsurface has immediate parent, same connection, owning
   * view. */
  struct wlr_surface *root_surface = surface;
  struct wl_surface *child_surface =
      wl_compositor_create_surface(client_compositor);
  flush_client();
  struct wfde_inspector_packet child_identity = receive();
  assert(child_identity.surface_id != id &&
         child_identity.client_id == identity.client_id);
  struct wl_subsurface *subsurface =
      wl_subcompositor_get_subsurface(client_subcompositor, child_surface, s);
  flush_client();
  p = commit_buffer(child_surface, buffer);
  ready = receive();
  assert(p.flags & WFDE_PI_SUBSURFACE && p.flags & WFDE_PI_CACHED &&
         p.parent_id == id && p.view_id == 7);
  wl_subsurface_destroy(subsurface);
  wl_surface_destroy(child_surface);
  flush_client();
  drain();
  surface = root_surface;
  wl_list_remove(&view.link);
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(p.view_id == 0); /* reassociation cleared */
  /* Bounded wait cap; destruction cancels all fence FDs without blocking. */
  explicit_mode = true;
  signaled = false;
  for (int i = 0; i < 256; ++i) {
    commit_buffer(s, buffer);
    close(fence_fd);
    fence_fd = -1;
  }
  p = commit_buffer(s, buffer);
  ready = receive();
  assert(!ready.ready_ns && ready.flags & WFDE_PI_LIMIT);
  wl_surface_destroy(s);
  flush_client();
  drain();
  explicit_mode = false;
  /* Stable same-client IDs across surfaces, no pointer/PID-derived surface
   * reuse. */
  s = wl_compositor_create_surface(client_compositor);
  flush_client();
  p = receive();
  assert(p.surface_id > id && p.client_id == identity.client_id);
  /* Slow reader: synchronous event send drops, then exposes cumulative
   * loss/gap. */
  for (int i = 0; i < 2048; ++i) {
    callback_batch(s, 1);
  }
  drain();
  callback_batch(s, 1);
  p = receive();
  assert(p.dropped > 0 && p.sequence > p.dropped);
  /* Rejected commits never reach accepted observer. */
  struct wl_listener rejection = {.notify = reject};
  wl_signal_add(&surface->events.client_commit, &rejection);
  wl_surface_attach(s, buffer, 0, 0);
  wl_surface_commit(s);
  flush_client();
  empty();
  wl_list_remove(&rejection.link);
  wl_surface_destroy(s);
  flush_client();
  drain();
  wl_shm_pool_destroy(pool);
  wl_buffer_destroy(buffer);
  wl_registry_destroy(registry);
  xdg_wm_base_destroy(client_xdg);
  wl_compositor_destroy(client_compositor);
  wl_shm_destroy(client_shm);
  wl_subcompositor_destroy(client_subcompositor);
  flush_client();
  wl_display_disconnect(client_display);
  wl_client_destroy(client);
  close(peer);
  performance_inspector_child_exit(4242);
  fake_child = getpid();
  performance_inspector_action();
  assert(spawns == 3);
  hello();
  drain();
  /* New wl_client at same PID receives new stable connection ID. */
  assert(__real_socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
  client = wl_client_create(server.wl_display, fds[0]);
  assert(client);
  client_display = wl_display_connect_to_fd(fds[1]);
  assert(client_display);
  registry = wl_display_get_registry(client_display);
  wl_registry_add_listener(registry, &registry_listener, NULL);
  flush_client();
  s = wl_compositor_create_surface(client_compositor);
  flush_client();
  p = receive();
  assert(p.client_id > identity.client_id && p.surface_id > id &&
         p.pid == getpid());
  view = (struct view){
      .surface = surface, .creation_id = 8, .app_id = "not-an-inspector-name"};
  wl_list_insert(&server.views, &view.link);
  performance_inspector_action();
  assert(focused == 1 && spawns == 3);
  wl_list_remove(&view.link);
  /* Surface bookkeeping is bounded and capacity loss is reported. */
  struct wlr_surface *tracked_surface = surface;
  struct wl_surface **many = calloc(4096, sizeof(*many));
  assert(many);
  for (int i = 0; i < 4096; ++i) {
    many[i] = wl_compositor_create_surface(client_compositor);
    flush_client();
    drain();
  }
  surface = tracked_surface;
  callback_batch(s, 1);
  p = receive();
  assert(p.dropped > 0);
  for (int i = 0; i < 4096; ++i) {
    wl_surface_destroy(many[i]);
    flush_client();
    drain();
  }
  free(many);
  wl_surface_destroy(s);
  flush_client();
  drain();
  wl_registry_destroy(registry);
  xdg_wm_base_destroy(client_xdg);
  wl_compositor_destroy(client_compositor);
  wl_shm_destroy(client_shm);
  wl_subcompositor_destroy(client_subcompositor);
  flush_client();
  wl_display_disconnect(client_display);
  wl_client_destroy(client);
  /* Ancillary FDs are rejected and closed, not interpreted as commands. */
  int pipefd[2];
  assert(pipe(pipefd) == 0);
  struct wfde_inspector_packet h = {.magic = WFDE_INSPECTOR_MAGIC,
                                    .version = WFDE_INSPECTOR_VERSION,
                                    .type = WFDE_PI_CLIENT_HELLO};
  char control[CMSG_SPACE(sizeof(int))] = {0};
  struct iovec iov = {&h, sizeof(h)};
  struct msghdr msg = {.msg_iov = &iov,
                       .msg_iovlen = 1,
                       .msg_control = control,
                       .msg_controllen = sizeof(control)};
  struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
  c->cmsg_level = SOL_SOCKET;
  c->cmsg_type = SCM_RIGHTS;
  c->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(c), &pipefd[0], sizeof(int));
  assert(sendmsg(peer, &msg, MSG_NOSIGNAL) == sizeof(h));
  dispatch();
  close(pipefd[0]);
  close(pipefd[1]);
  close(peer);
  performance_inspector_child_exit(fake_child);
  performance_inspector_action(); assert(spawns == 4);
  receive_error(EIO, 1);
  close(peer); performance_inspector_child_exit(fake_child);
  performance_inspector_finish();
  wl_list_remove(&capture_surface.link);
  xdg_shell_finish(); kde_server_decoration_finish();
  wlr_cursor_destroy(server.seat.cursor); wlr_scene_node_destroy(&server.scene->tree.node);
  wl_display_destroy(server.wl_display);
  puts("performance inspector: production-object pairing, readiness, IPC, "
       "lifecycle, backpressure passed");
  return 0;
}
