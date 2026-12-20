/* Native wlr foreign-toplevel bridge. stdout is JSON lines; stderr is diagnostics. */
#define _POSIX_C_SOURCE 200809L
#include <wayland-client.h>
#include <json-c/json.h>
#include <poll.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/random.h>
#include <time.h>
#include "foreign-toplevel.h"
#include "overview-control.h"

struct output { struct wl_list link; struct wl_output *proxy; uint32_t global; char *name; };
struct view {
    struct wl_list link;
    struct zwlr_foreign_toplevel_handle_v1 *proxy;
    char id[64], *title, *app;
    struct view *parent;
    struct output **outputs; size_t noutputs;
    struct output **committed_outputs; size_t ncommitted_outputs;
    int active, minimized, fullscreen, mapped, desktop;
    uint64_t focus;
    struct json_object *committed;
};
static struct wl_display *display;
static struct zwlr_foreign_toplevel_manager_v1 *manager;
static struct wl_seat *seat;
static uint32_t manager_global, seat_global;
static struct wl_list views, outputs;
static uint64_t epoch, serial, focus_serial;
static int running = 1;
static struct intide_overview_manager_v1 *overview;
static uint32_t overview_global, overview_flags, overview_token;
/* Python serializes requests. Keep the JSON sequence separate from uint32 wire tokens. */
static struct json_object *overview_reply;
static void overview_complete(uint32_t status) {
    if (!overview_reply) return;
    static const char *errors[] = {"", "overview unavailable", "overview inhibited",
        "invalid overview output", "overview failed"};
    if (status == INTIDE_OVERVIEW_MANAGER_V1_STATUS_SUCCESS)
        json_object_object_add(overview_reply, "result", json_object_new_boolean(1));
    else json_object_object_add(overview_reply, "error", json_object_new_string(
        status < sizeof(errors)/sizeof(errors[0]) ? errors[status] : "unknown overview result"));
    puts(json_object_to_json_string_ext(overview_reply, JSON_C_TO_STRING_PLAIN));
    fflush(stdout); json_object_put(overview_reply); overview_reply = NULL;
}
static void overview_capabilities(void *data, struct intide_overview_manager_v1 *proxy, uint32_t flags) {
    (void)data; (void)proxy; overview_flags = flags;
    printf("{\"event\":\"capabilities-changed\",\"overview\":%s,\"overview-enabled\":%s}\n",
        flags & INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_OVERVIEW ? "true" : "false",
        flags & INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_ENABLED ? "true" : "false");
    fflush(stdout);
}
static void overview_result(void *data, struct intide_overview_manager_v1 *proxy, uint32_t token, uint32_t status) {
    (void)data; (void)proxy;
    if (token == overview_token) overview_complete(status);
}
static const struct intide_overview_manager_v1_listener overview_listener = {
    .capabilities = overview_capabilities, .result = overview_result,
};

static void send_json(struct json_object *obj) {
    puts(json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN));
    fflush(stdout); json_object_put(obj);
}
static void str(struct json_object *o, const char *k, const char *v) {
    json_object_object_add(o, k, json_object_new_string(v ? v : ""));
}
static void boolean(struct json_object *o, const char *k, int v) {
    json_object_object_add(o, k, json_object_new_boolean(v));
}
static struct json_object *build_snapshot(struct view *v) {
    struct json_object *o = json_object_new_object(), *a = json_object_new_array();
    str(o, "id", v->id); str(o, "title", v->title); str(o, "app-id", v->app);
    str(o, "type", "toplevel"); str(o, "role", "toplevel");
    boolean(o, "mapped", 1); boolean(o, "activated", v->active);
    boolean(o, "minimized", v->minimized); boolean(o, "fullscreen", v->fullscreen);
    json_object_object_add(o, "last-focus-timestamp", json_object_new_int64(v->focus));
    json_object_object_add(o, "parent", v->parent ? json_object_new_string(v->parent->id) : json_object_new_int(-1));
    for (size_t i = 0; i < v->noutputs; i++)
        if (v->outputs[i]->name) json_object_array_add(a, json_object_new_string(v->outputs[i]->name));
    json_object_object_add(o, "output-names", a);
    if (json_object_array_length(a)) str(o, "output-name", json_object_get_string(json_object_array_get_idx(a, 0)));
    return o;
}
static void commit(struct view *v) {
    if (v->committed) json_object_put(v->committed);
    v->committed = build_snapshot(v);
    free(v->committed_outputs);
    v->committed_outputs = NULL;
    v->ncommitted_outputs = v->noutputs;
    if (v->noutputs) {
        v->committed_outputs = malloc(v->noutputs * sizeof(*v->outputs));
        if (!v->committed_outputs) exit(1);
        memcpy(v->committed_outputs, v->outputs, v->noutputs * sizeof(*v->outputs));
    }
}
/* Registry changes are independent of a toplevel's pending done batch. */
static void refresh_committed_outputs(struct view *v) {
    struct json_object *a = json_object_new_array();
    for (size_t i = 0; i < v->ncommitted_outputs; i++)
        if (v->committed_outputs[i]->name)
            json_object_array_add(a, json_object_new_string(v->committed_outputs[i]->name));
    json_object_object_add(v->committed, "output-names", a);
    json_object_object_del(v->committed, "output-name");
    if (json_object_array_length(a))
        str(v->committed, "output-name", json_object_get_string(json_object_array_get_idx(a, 0)));
}
static struct json_object *snapshot(struct view *v) {
    return v->committed ? json_object_get(v->committed) : build_snapshot(v);
}
static void event(const char *name, struct view *v) {
    struct json_object *o = json_object_new_object(); str(o, "event", name);
    if (v) json_object_object_add(o, "view", snapshot(v));
    send_json(o);
}
static void title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {
    (void)h; struct view *v = d; free(v->title); v->title = strdup(s);
}
static void app(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {
    (void)h; struct view *v = d; free(v->app); v->app = strdup(s);
}
static void enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *p) {
    (void)h; struct view *v = d; struct output *o;
    wl_list_for_each(o, &outputs, link) if (o->proxy == p) {
        for (size_t i = 0; i < v->noutputs; i++) if (v->outputs[i] == o) return;
        struct output **members = realloc(v->outputs, (v->noutputs + 1) * sizeof(*members));
        if (!members) exit(1);
        v->outputs = members; v->outputs[v->noutputs++] = o;
    }
}
static void leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *p) {
    (void)h; struct view *v = d;
    for (size_t i = 0; i < v->noutputs; i++) if (v->outputs[i]->proxy == p) {
        memmove(v->outputs+i, v->outputs+i+1, (--v->noutputs-i)*sizeof(v->outputs[0])); break;
    }
}
static void state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *a) {
    (void)h; struct view *v = d; int active = v->active;
    v->active = v->minimized = v->fullscreen = 0;
    uint32_t *s; wl_array_for_each(s, a) {
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) v->active = 1;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) v->minimized = 1;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN) v->fullscreen = 1;
    }
    if (v->active && !active) v->focus = ++focus_serial;
}
static void done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)h; struct view *v = d;
    commit(v);
    event(v->mapped ? "view-title-changed" : "view-mapped", v);
    v->mapped = 1;
    if (v->active) event("view-focused", v);
}
static void forget_parent(struct view *child, struct view *v) {
    if (child->parent == v) child->parent = NULL;
    struct json_object *p = child->committed ? json_object_object_get(child->committed, "parent") : NULL;
    if (p && json_object_is_type(p, json_type_string) && !strcmp(json_object_get_string(p), v->id)) {
        json_object_object_add(child->committed, "parent", json_object_new_int(-1));
        event("view-title-changed", child);
    }
}
static void closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
    struct view *v = d, *child;
    event("view-unmapped", v);
    wl_list_for_each(child, &views, link) forget_parent(child, v);
    wl_list_remove(&v->link); zwlr_foreign_toplevel_handle_v1_destroy(h);
    if (v->committed) json_object_put(v->committed);
    free(v->title); free(v->app); free(v->outputs); free(v->committed_outputs); free(v);
}
static void parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *p) {
    (void)h; struct view *v = d; v->parent = p ? zwlr_foreign_toplevel_handle_v1_get_user_data(p) : NULL;
}
static const struct zwlr_foreign_toplevel_handle_v1_listener view_listener = {
    .title=title, .app_id=app, .output_enter=enter, .output_leave=leave,
    .state=state, .done=done, .closed=closed, .parent=parent
};
static void toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)d; (void)m; struct view *v = calloc(1, sizeof(*v)); if (!v) exit(1);
    snprintf(v->id, sizeof(v->id), "%016llx-%llu", (unsigned long long)epoch, (unsigned long long)++serial);
    v->proxy = h; wl_list_insert(views.prev, &v->link);
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &view_listener, v);
}
static void finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) { (void)d; (void)m; running = 0; }
static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {toplevel, finished};
static void geometry(void *d, struct wl_output *p, int32_t x,int32_t y,int32_t w,int32_t h,int32_t s,const char *make,const char *model,int32_t t) {
    (void)d;(void)p;(void)x;(void)y;(void)w;(void)h;(void)s;(void)make;(void)model;(void)t;
}
static void mode(void *d,struct wl_output *p,uint32_t f,int32_t w,int32_t h,int32_t r) {(void)d;(void)p;(void)f;(void)w;(void)h;(void)r;}
static void output_done(void *d,struct wl_output *p) {(void)d;(void)p;}
static void scale(void *d,struct wl_output *p,int32_t s) {(void)d;(void)p;(void)s;}
static void output_name(void *d,struct wl_output *p,const char *s) {
    (void)p; struct output *o=d; free(o->name); o->name=strdup(s);
    struct view *v; wl_list_for_each(v,&views,link) if(v->mapped) {
        refresh_committed_outputs(v); event("view-set-output",v);
    }
    event("output-layout-changed",NULL);
}
static void description(void *d,struct wl_output *p,const char *s) {(void)d;(void)p;(void)s;}
static const struct wl_output_listener output_listener = {geometry,mode,output_done,scale,output_name,description};
static void global(void *d,struct wl_registry *r,uint32_t n,const char *iface,uint32_t ver) {
    (void)d;
    /* Version 3 is needed for reliable parent filtering. */
    if (!strcmp(iface,"zwlr_foreign_toplevel_manager_v1") && ver >= 3) {
        manager_global=n; manager=wl_registry_bind(r,n,&zwlr_foreign_toplevel_manager_v1_interface,ver<3?ver:3);
        zwlr_foreign_toplevel_manager_v1_add_listener(manager,&manager_listener,NULL);
    } else if (!strcmp(iface,"intide_overview_manager_v1") && !overview && ver >= 1) {
        overview_global=n;
        overview=wl_registry_bind(r,n,&intide_overview_manager_v1_interface,1);
        intide_overview_manager_v1_add_listener(overview,&overview_listener,NULL);
    } else if (!strcmp(iface,"wl_seat") && !seat) {
        seat_global=n; seat=wl_registry_bind(r,n,&wl_seat_interface,1);
    } else if (!strcmp(iface,"wl_output")) {
        struct output *o=calloc(1,sizeof(*o)); if(!o) exit(1); o->global=n;
        o->proxy=wl_registry_bind(r,n,&wl_output_interface,ver<4?ver:4);
        wl_list_insert(outputs.prev,&o->link); wl_output_add_listener(o->proxy,&output_listener,o);
    }
}
static void forget_output(struct view *v, struct output *o) {
    leave(v,v->proxy,o->proxy);
    for (size_t i=0; i<v->ncommitted_outputs; i++) if(v->committed_outputs[i]==o) {
        memmove(v->committed_outputs+i, v->committed_outputs+i+1,
            (--v->ncommitted_outputs-i)*sizeof(*v->committed_outputs));
        break;
    }
    if(v->mapped){refresh_committed_outputs(v);event("view-set-output",v);}
}
static void removed(void *d,struct wl_registry *r,uint32_t n) {
    (void)d;(void)r;
    if (overview && n==overview_global) {
        overview_capabilities(NULL, overview, 0);
        overview_complete(INTIDE_OVERVIEW_MANAGER_V1_STATUS_UNAVAILABLE);
        intide_overview_manager_v1_destroy(overview); overview=NULL; overview_global=0;
        return;
    }
    if(n==manager_global || n==seat_global) {running=0;return;}
    struct output *o,*tmp; wl_list_for_each_safe(o,tmp,&outputs,link) if(o->global==n) {
        struct view *v; wl_list_for_each(v,&views,link) forget_output(v,o);
        wl_list_remove(&o->link); wl_output_destroy(o->proxy); free(o->name);free(o);
        event("output-layout-changed",NULL);
    }
}
static const struct wl_registry_listener registry_listener={global,removed};
static const char *getstr(struct json_object *o,const char *key) {
    struct json_object *v; return json_object_object_get_ex(o,key,&v) && json_object_is_type(v,json_type_string) ? json_object_get_string(v) : "";
}
static void request(char *line) {
    struct json_object *req=json_tokener_parse(line), *reply=json_object_new_object(), *seq=NULL, *data=NULL;
    const char *error=NULL;
    if(!req || !json_object_is_type(req,json_type_object)) {error="invalid JSON request";goto end;}
    json_object_object_get_ex(req,"seq",&seq);
    json_object_object_add(reply,"seq",seq?json_object_get(seq):NULL);
    const char *method=getstr(req,"method"); json_object_object_get_ex(req,"data",&data);
    if(!strcmp(method,"window-rules/list-views")) {
        struct json_object *a=json_object_new_array(); struct view *v;
        wl_list_for_each(v,&views,link) if(v->mapped)json_object_array_add(a,snapshot(v));
        json_object_object_add(reply,"result",a); goto end;
    }
    if(!strcmp(method,"intide/overview-toggle")) {
        if (!overview || !(overview_flags & INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_OVERVIEW)
                || !(overview_flags & INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_ENABLED)) {error="overview unavailable";goto end;}
        if (overview_reply) {error="overview request already pending";goto end;}
        struct wl_output *target=NULL;
        struct json_object *output_name_value=NULL;
        if (data && json_object_object_get_ex(data,"output-name",&output_name_value)) {
            if (!json_object_is_type(output_name_value,json_type_string) || !*getstr(data,"output-name")) {
                error="invalid overview output";goto end;
            }
            struct output *o;
            wl_list_for_each(o,&outputs,link)
                if(o->name && !strcmp(o->name,getstr(data,"output-name"))) target=o->proxy;
            if (!target) {error="unknown overview output";goto end;}
        }
        overview_reply=reply;
        intide_overview_manager_v1_toggle(overview,++overview_token,target);
        json_object_put(req);
        return; /* Only the compositor result may acknowledge this action. */
    }
    if(!strcmp(method,"intide/show-desktop")) {
        /* shortcut: best effort, restores only handles minimized by this helper's request. */
        struct view *v; int restore=0;
        wl_list_for_each(v,&views,link) if(v->desktop)restore=1;
        wl_list_for_each(v,&views,link) {
            if(restore) {if(v->desktop)zwlr_foreign_toplevel_handle_v1_unset_minimized(v->proxy);v->desktop=0;}
            else if(v->mapped && !v->parent && !v->minimized) {v->desktop=1;zwlr_foreign_toplevel_handle_v1_set_minimized(v->proxy);}
        }
        goto end;
    }
    if(strcmp(method,"intide/activate") && strcmp(method,"intide/minimize") && strcmp(method,"intide/toggle") && strcmp(method,"window-rules/close-view")) {
        error="unsupported labwc operation";goto end;
    }
    struct view *v,*found=NULL; const char *id=getstr(data,"id");
    wl_list_for_each(v,&views,link) if(!strcmp(v->id,id) && v->mapped)found=v;
    if(!found){error="stale or unknown window ID";goto end;} v=found;
    if(!strcmp(method,"window-rules/close-view"))zwlr_foreign_toplevel_handle_v1_close(v->proxy);
    else if(!strcmp(method,"intide/minimize") || (!strcmp(method,"intide/toggle") && v->active))
        zwlr_foreign_toplevel_handle_v1_set_minimized(v->proxy);
    else if(!seat)error="no Wayland seat for activation";
    else {v->desktop=0;zwlr_foreign_toplevel_handle_v1_unset_minimized(v->proxy);zwlr_foreign_toplevel_handle_v1_activate(v->proxy,seat);}
end:
    if(error)str(reply,"error",error);
    else {struct json_object *unused;if(!json_object_object_get_ex(reply,"result",&unused))boolean(reply,"result",1);}
    send_json(reply); if(req)json_object_put(req);
}
static size_t consume_frames(char *buf, size_t used) {
    size_t consumed = 0;
    char *end;
    while ((end = memchr(buf + consumed, '\n', used - consumed))) {
        size_t length = (size_t)(end - (buf + consumed));
        if (memchr(buf + consumed, '\0', length)) {
            struct json_object *error = json_object_new_object();
            str(error, "error", "NUL in JSON request"); send_json(error);
        } else {
            *end = '\0'; request(buf + consumed);
        }
        consumed += length + 1;
    }
    memmove(buf, buf + consumed, used - consumed);
    return used - consumed;
}
int main(void) {
    wl_list_init(&views);wl_list_init(&outputs);
    if(getrandom(&epoch,sizeof(epoch),0)!=(ssize_t)sizeof(epoch))return 1;
    display=wl_display_connect(NULL);
    if(!display){fprintf(stderr,"cannot connect to Wayland display\n");return 1;}
    struct wl_registry *registry=wl_display_get_registry(display);
    wl_registry_add_listener(registry,&registry_listener,NULL);
    if(wl_display_roundtrip(display)<0 || !manager || wl_display_roundtrip(display)<0) {
        fprintf(stderr,"wlr foreign-toplevel management unavailable\n");return 1;
    }
    /* Second roundtrip delivers initial handles and their done batches before ready. */
    struct json_object *ready=json_object_new_object();boolean(ready,"ready",1);send_json(ready);
    char buf[65536];size_t used=0;
    while(running) {
        if(wl_display_dispatch_pending(display)<0)break;
        int flush=wl_display_flush(display);
        if(flush<0 && errno!=EAGAIN)break;
        struct pollfd fds[2]={{wl_display_get_fd(display),POLLIN | (flush<0?POLLOUT:0),0},{STDIN_FILENO,POLLIN,0}};
        if(poll(fds,2,-1)<0){if(errno==EINTR)continue;break;}
        if(fds[0].revents & (POLLERR|POLLHUP))break;
        if(fds[0].revents&POLLIN)if(wl_display_dispatch(display)<0)break;
        if(fds[1].revents & (POLLIN|POLLHUP)) {
            ssize_t n=read(STDIN_FILENO,buf+used,sizeof(buf)-used-1);if(n<=0)break;used+=(size_t)n;buf[used]=0;
            used=consume_frames(buf,used);if(used==sizeof(buf)-1)break;
        }
    }
    event("disconnected",NULL);wl_display_disconnect(display);return 0;
}
