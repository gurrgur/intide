/* SPDX-License-Identifier: MIT
 * Independent output preview owner. EOF and monotonic timeout trigger rollback.
 * The compositor can still partially commit or reject rollback: never claim atomicity.
 */
#define _POSIX_C_SOURCE 200809L
#include <wayland-client.h>
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include <json-c/json.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

#ifndef PREVIEW_TIMEOUT_MS
#define PREVIEW_TIMEOUT_MS 20000
#endif
#define HEADS 64
#define MODES 512
struct mode { struct zwlr_output_mode_v1 *object; int w,h,r; bool preferred,alive; };
struct state { bool enabled,vrr; int mode,x,y,transform; double scale; };
struct head { struct zwlr_output_head_v1 *object; char *name,*description,*make,*model; bool alive; int pw,ph,nm; struct mode modes[MODES]; struct state state; };
static struct head heads[HEADS];
static int nh; static uint32_t serial,version; static bool ready,finished,overflow;
static struct wl_display *display; static struct zwlr_output_manager_v1 *manager;
static volatile sig_atomic_t interrupted;
static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000LL+t.tv_nsec/1000000; }
static void signal_stop(int s) { (void)s; interrupted=1; }
static void text(char **dst,const char *s) { free(*dst); *dst=strdup(s); }
static void mode_size(void *d,struct zwlr_output_mode_v1 *o,int32_t w,int32_t h) { (void)o; struct mode *m=d;m->w=w;m->h=h; }
static void mode_refresh(void *d,struct zwlr_output_mode_v1 *o,int32_t r) { (void)o; ((struct mode*)d)->r=r; }
static void mode_preferred(void *d,struct zwlr_output_mode_v1 *o) { (void)o; ((struct mode*)d)->preferred=true; }
static void mode_finished(void *d,struct zwlr_output_mode_v1 *o) { ((struct mode*)d)->alive=false; zwlr_output_mode_v1_destroy(o); }
static const struct zwlr_output_mode_v1_listener mode_listener={mode_size,mode_refresh,mode_preferred,mode_finished};
static void head_name(void *d,struct zwlr_output_head_v1 *o,const char *s) { (void)o;text(&((struct head*)d)->name,s); }
static void head_description(void *d,struct zwlr_output_head_v1 *o,const char *s) { (void)o;text(&((struct head*)d)->description,s); }
static void head_size(void *d,struct zwlr_output_head_v1 *o,int32_t w,int32_t h) { (void)o;struct head *p=d;p->pw=w;p->ph=h; }
static void head_mode(void *d,struct zwlr_output_head_v1 *o,struct zwlr_output_mode_v1 *m) { (void)o;struct head *p=d;if(p->nm==MODES){overflow=true;return;} struct mode *q=&p->modes[p->nm++];q->object=m;q->alive=true;zwlr_output_mode_v1_add_listener(m,&mode_listener,q); }
static void head_enabled(void *d,struct zwlr_output_head_v1 *o,int32_t e) { (void)o;((struct head*)d)->state.enabled=e; }
static void head_current(void *d,struct zwlr_output_head_v1 *o,struct zwlr_output_mode_v1 *m) { (void)o;struct head *p=d;for(int i=0;i<p->nm;i++)if(p->modes[i].object==m)p->state.mode=i; }
static void head_position(void *d,struct zwlr_output_head_v1 *o,int32_t x,int32_t y) { (void)o;struct head *p=d;p->state.x=x;p->state.y=y; }
static void head_transform(void *d,struct zwlr_output_head_v1 *o,int32_t t) { (void)o;((struct head*)d)->state.transform=t; }
static void head_scale(void *d,struct zwlr_output_head_v1 *o,wl_fixed_t s) { (void)o;((struct head*)d)->state.scale=wl_fixed_to_double(s); }
static void head_finished(void *d,struct zwlr_output_head_v1 *o) { ((struct head*)d)->alive=false;zwlr_output_head_v1_destroy(o); }
static void head_make(void *d,struct zwlr_output_head_v1 *o,const char *s) { (void)o;text(&((struct head*)d)->make,s); }
static void head_model(void *d,struct zwlr_output_head_v1 *o,const char *s) { (void)o;text(&((struct head*)d)->model,s); }
static void head_serial(void *d,struct zwlr_output_head_v1 *o,const char *s) { (void)d;(void)o;(void)s; }
static void head_sync(void *d,struct zwlr_output_head_v1 *o,uint32_t s) { (void)o;((struct head*)d)->state.vrr=s==1; }
static const struct zwlr_output_head_v1_listener head_listener={head_name,head_description,head_size,head_mode,head_enabled,head_current,head_position,head_transform,head_scale,head_finished,head_make,head_model,head_serial,head_sync};
static void manager_head(void *d,struct zwlr_output_manager_v1 *o,struct zwlr_output_head_v1 *h) { (void)d;(void)o;if(nh==HEADS){overflow=true;return;}struct head *p=&heads[nh++];p->object=h;p->alive=true;p->state.scale=1;p->state.mode=-1;zwlr_output_head_v1_add_listener(h,&head_listener,p); }
static void manager_done(void *d,struct zwlr_output_manager_v1 *o,uint32_t s) { (void)d;(void)o;serial=s;ready=true; }
static void manager_finished(void *d,struct zwlr_output_manager_v1 *o) { (void)d;(void)o;finished=true; }
static const struct zwlr_output_manager_v1_listener manager_listener={manager_head,manager_done,manager_finished};
static void global(void *d,struct wl_registry *r,uint32_t id,const char *iface,uint32_t v) { (void)d;if(!strcmp(iface,zwlr_output_manager_v1_interface.name)){version=v<4?v:4;manager=wl_registry_bind(r,id,&zwlr_output_manager_v1_interface,version);zwlr_output_manager_v1_add_listener(manager,&manager_listener,NULL);} }
static void global_remove(void *d,struct wl_registry *r,uint32_t id) { (void)d;(void)r;(void)id; }
static const struct wl_registry_listener registry_listener={global,global_remove};
/* All Wayland waits bounded, including startup and rollback. */
static int pump(int timeout) {
    if(wl_display_dispatch_pending(display)<0)return -1;
    if(wl_display_flush(display)<0)return -1;
    struct pollfd fd={wl_display_get_fd(display),POLLIN,0};
    int n=poll(&fd,1,timeout);
    if(n<0)return interrupted?0:-1;
    if(n && (fd.revents&(POLLERR|POLLHUP|POLLNVAL)))return -1;
    if(n && (fd.revents&POLLIN))return wl_display_dispatch(display)<0?-1:1;
    return 0;
}
static void add(json_object *o,const char *k,json_object *v) { json_object_object_add(o,k,v); }
static json_object *snapshot(void) {
    static const char *transforms[]={"normal","90","180","270","flipped","flipped-90","flipped-180","flipped-270"};
    json_object *a=json_object_new_array();
    for(int i=0;i<nh;i++) { struct head *h=&heads[i];if(!h->alive)continue;struct state *s=&h->state;
        json_object *o=json_object_new_object(),*modes=json_object_new_array(),*p=json_object_new_object(),*phys=json_object_new_object();
        add(o,"name",json_object_new_string(h->name?h->name:""));add(o,"description",json_object_new_string(h->description?h->description:""));add(o,"make",json_object_new_string(h->make?h->make:""));add(o,"model",json_object_new_string(h->model?h->model:""));
        add(o,"enabled",json_object_new_boolean(s->enabled));add(o,"scale",json_object_new_double(s->scale));add(o,"transform",json_object_new_string(transforms[s->transform>=0&&s->transform<8?s->transform:0]));add(o,"adaptive_sync",json_object_new_boolean(s->vrr));add(o,"vrr_available",json_object_new_boolean(version>=4));
        add(p,"x",json_object_new_int(s->x));add(p,"y",json_object_new_int(s->y));add(o,"position",p);add(phys,"width",json_object_new_int(h->pw));add(phys,"height",json_object_new_int(h->ph));add(o,"physical_size",phys);
        for(int j=0;j<h->nm;j++){struct mode *m=&h->modes[j];if(!m->alive)continue;json_object *q=json_object_new_object();add(q,"width",json_object_new_int(m->w));add(q,"height",json_object_new_int(m->h));add(q,"refresh",json_object_new_double(m->r/1000.0));add(q,"current",json_object_new_boolean(j==s->mode));add(q,"preferred",json_object_new_boolean(m->preferred));json_object_array_add(modes,q);}add(o,"modes",modes);json_object_array_add(a,o);
    }return a;
}
static void reply(bool ok,const char *error) { json_object *o=json_object_new_object();add(o,"result",json_object_new_string(ok?"ok":"error"));if(error)add(o,"error",json_object_new_string(error));if(ok)add(o,"outputs",snapshot());puts(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));fflush(stdout);json_object_put(o); }
static json_object *get(json_object *o,const char *k) { json_object *v=NULL;json_object_object_get_ex(o,k,&v);return v; }
static bool integer(json_object *o,const char *k,int *out) {json_object *v=get(o,k);if(!v||!json_object_is_type(v,json_type_int))return false;int64_t n=json_object_get_int64(v);if(n<INT32_MIN||n>INT32_MAX)return false;*out=(int)n;return true;}
static bool boolean(json_object *o,const char *k,bool *out) {json_object *v=get(o,k);if(!v||!json_object_is_type(v,json_type_boolean))return false;*out=json_object_get_boolean(v);return true;}
static bool parse_states(json_object *a,struct state *out) {
    if(!a||!json_object_is_type(a,json_type_array))return false;
    bool seen[HEADS]={0},enabled=false;int count=0;
    for(size_t n=0;n<json_object_array_length(a);n++) {
        json_object *o=json_object_array_get_idx(a,n),*name=get(o,"name");if(!name||!json_object_is_type(name,json_type_string)||strlen(json_object_get_string(name))!=(size_t)json_object_get_string_len(name))return false;
        int i;for(i=0;i<nh;i++)if(heads[i].alive&&heads[i].name&&!strcmp(heads[i].name,json_object_get_string(name)))break;
        if(i==nh||seen[i])return false;
        seen[i]=true;count++;struct state *s=&out[i];*s=heads[i].state;
        if(!boolean(o,"enabled",&s->enabled))return false;
        if(!s->enabled)continue;
        enabled=true;
        int w,h,r;if(!integer(o,"width",&w)||!integer(o,"height",&h)||!integer(o,"refresh",&r)||!integer(o,"x",&s->x)||!integer(o,"y",&s->y)||!integer(o,"transform",&s->transform)||!boolean(o,"vrr",&s->vrr))return false;
        json_object *scale=get(o,"scale");if(!scale||(!json_object_is_type(scale,json_type_double)&&!json_object_is_type(scale,json_type_int)))return false;s->scale=json_object_get_double(scale);
        if(!isfinite(s->scale)||s->scale<0.25||s->scale>8||s->transform<0||s->transform>7||(version<4&&s->vrr))return false;
        s->mode=-1;for(int j=0;j<heads[i].nm;j++){struct mode *m=&heads[i].modes[j];if(m->alive&&m->w==w&&m->h==h&&m->r==r){s->mode=j;break;}}if(s->mode<0)return false;
    }
    for(int i=0;i<nh;i++)if(heads[i].alive)count--;
    return count==0&&enabled;
}
static bool equal(struct state *a,struct state *b) {return a->enabled==b->enabled&&(!a->enabled||(a->mode==b->mode&&a->x==b->x&&a->y==b->y&&a->transform==b->transform&&fabs(a->scale-b->scale)<1.0/256&&a->vrr==b->vrr));}
static bool synced;
static void sync_done(void *d,struct wl_callback *c,uint32_t serial_unused) {(void)d;(void)serial_unused;synced=true;wl_callback_destroy(c);}
static const struct wl_callback_listener sync_listener={sync_done};
static bool barrier(void) {
    synced=false;struct wl_callback *c=wl_display_sync(display);wl_callback_add_listener(c,&sync_listener,NULL);
    int64_t end=now_ms()+5000;while(!synced&&now_ms()<end)if(pump(100)<0)break;
    if(!synced)wl_callback_destroy(c);
    return synced;
}
static int result;
static void succeeded(void *d,struct zwlr_output_configuration_v1 *o) {(void)d;(void)o;result=1;}
static void failed(void *d,struct zwlr_output_configuration_v1 *o) {(void)d;(void)o;result=2;}
static void cancelled(void *d,struct zwlr_output_configuration_v1 *o) {(void)d;(void)o;result=3;}
static const struct zwlr_output_configuration_v1_listener config_listener={succeeded,failed,cancelled};
static int configure(struct state *states,bool test) {
    if(finished||overflow)return 2;
    struct zwlr_output_configuration_v1 *c=zwlr_output_manager_v1_create_configuration(manager,serial);
    zwlr_output_configuration_v1_add_listener(c,&config_listener,NULL);
    for(int i=0;i<nh;i++) {struct head *h=&heads[i];struct state *s=&states[i];if(!h->alive)continue;
        if(!s->enabled){zwlr_output_configuration_v1_disable_head(c,h->object);continue;}
        if(s->mode<0||s->mode>=h->nm||!h->modes[s->mode].alive){zwlr_output_configuration_v1_destroy(c);return 2;}
        struct zwlr_output_configuration_head_v1 *q=zwlr_output_configuration_v1_enable_head(c,h->object);
        zwlr_output_configuration_head_v1_set_mode(q,h->modes[s->mode].object);zwlr_output_configuration_head_v1_set_position(q,s->x,s->y);zwlr_output_configuration_head_v1_set_transform(q,s->transform);zwlr_output_configuration_head_v1_set_scale(q,wl_fixed_from_double(s->scale));
        if(version>=4)zwlr_output_configuration_head_v1_set_adaptive_sync(q,s->vrr?1:0);
    }
    result=0;if(test)zwlr_output_configuration_v1_test(c);else zwlr_output_configuration_v1_apply(c);
    int64_t end=now_ms()+5000;while(!result&&now_ms()<end)if(pump(100)<0)break;
    int r=result;zwlr_output_configuration_v1_destroy(c);
    if(!barrier())return 0;
    return r;
}
static bool verify(struct state *states,int count) {if(nh!=count)return false;for(int i=0;i<count;i++)if(!heads[i].alive||!equal(&states[i],&heads[i].state))return false;return true;}
static bool rollback(struct state *saved,int count) {
    /* Restore surviving original heads. New heads retain their current state. */
    bool complete=true,enabled=false;struct state restore[HEADS];
    for(int i=0;i<nh;i++){restore[i]=heads[i].state;if(i<count){if(heads[i].alive)restore[i]=saved[i];else complete=false;}else complete=false;if(heads[i].alive&&restore[i].enabled)enabled=true;}
    /* Dock removal must not restore a disabled internal panel as the only head. */
    if(!enabled){
        complete=false;
        for(int i=0;i<nh;i++)if(heads[i].alive){
            restore[i]=heads[i].state;restore[i].enabled=true;
            if(restore[i].mode<0||!heads[i].modes[restore[i].mode].alive){
                restore[i].mode=-1;for(int j=0;j<heads[i].nm;j++)if(heads[i].modes[j].alive){restore[i].mode=j;if(heads[i].modes[j].preferred)break;}
                restore[i].x=0;restore[i].y=0;restore[i].scale=1;restore[i].transform=0;restore[i].vrr=false;
            }
            if(restore[i].mode>=0)break;
            restore[i].enabled=false;
        }
    }
    int prepared=nh;
    for(int attempt=0;attempt<3;attempt++){
        for(int i=prepared;i<nh;i++){restore[i]=heads[i].state;complete=false;}
        prepared=nh;
        int r=configure(restore,false);if(r==3)continue;if(r!=1)return false;
        for(int i=0;i<nh;i++)if(heads[i].alive&&!equal(&restore[i],&heads[i].state))return false;
        if(nh!=count)complete=false;
        for(int i=0;i<count;i++)if(!heads[i].alive)complete=false;
        return complete;
    }return false;
}
int main(int argc,char **argv) {
    signal(SIGPIPE,SIG_IGN);signal(SIGTERM,signal_stop);signal(SIGINT,signal_stop);
    display=wl_display_connect(NULL);if(!display){reply(false,"Cannot connect to Wayland");return 1;}
    struct wl_registry *registry=wl_display_get_registry(display);wl_registry_add_listener(registry,&registry_listener,NULL);
    int64_t end=now_ms()+5000;while(!ready&&now_ms()<end&&!interrupted)if(pump(100)<0)break;
    if(!ready||!manager||finished||overflow){reply(false,"Output-management unavailable or enumeration incomplete");return 1;}
    if(argc==2&&!strcmp(argv[1],"--query")){json_object *a=snapshot();puts(json_object_to_json_string_ext(a,JSON_C_TO_STRING_PLAIN));json_object_put(a);return 0;}
    if(argc!=2||strcmp(argv[1],"--preview")){reply(false,"Use --query or --preview");return 1;}
    struct state saved[HEADS],desired[HEADS];int count=nh;for(int i=0;i<nh;i++)saved[i]=heads[i].state;
    /* Snapshot held before receiving any request; parent verifies its baseline. */
    json_object *a=snapshot();puts(json_object_to_json_string_ext(a,JSON_C_TO_STRING_PLAIN));json_object_put(a);fflush(stdout);
    bool active=false,safe_state=true;end=now_ms()+5000;char line[262144];size_t used=0;
    while(!interrupted&&now_ms()<end){
        if(pump(0)<0)break;
        if(active&&!verify(desired,count))break;
        struct pollfd fds[2]={{STDIN_FILENO,POLLIN,0},{wl_display_get_fd(display),POLLIN,0}};
        int n=poll(fds,2,100);if(n<0)continue;
        if(fds[0].revents&(POLLHUP|POLLERR|POLLNVAL))break;
        if(!(fds[0].revents&POLLIN))continue;
        char c;ssize_t got=read(STDIN_FILENO,&c,1);if(got!=1)break;if(c!='\n'){if(used+1>=sizeof(line))break;line[used++]=c;continue;}line[used]=0;used=0;
        struct json_tokener *tok=json_tokener_new();
        json_tokener_set_flags(tok,JSON_TOKENER_STRICT);
        json_object *request=json_tokener_parse_ex(tok,line,(int)strlen(line));
        if(json_tokener_get_error(tok)!=json_tokener_success){json_object_put(request);request=NULL;}
        json_tokener_free(tok);
        json_object *action=request?get(request,"action"):NULL;
        const char *cmd=action&&json_object_is_type(action,json_type_string)?json_object_get_string(action):"";
        if(!active&&!strcmp(cmd,"apply")){
            struct state expected[HEADS];if(!parse_states(get(request,"expected"),expected)||!verify(expected,count)||!parse_states(get(request,"outputs"),desired)){reply(false,"Invalid, unsupported or stale output request");json_object_put(request);break;}
            int r=configure(desired,true);if(r!=1){reply(false,r==3?"Display serial changed during test":"Hardware test rejected or timed out");json_object_put(request);break;}
            if(!verify(expected,count)){reply(false,"Displays changed during test; request not applied");json_object_put(request);break;}
            /* Apply may partially commit even on failure: always attempt rollback. */
            active=true;r=configure(desired,false);if(r!=1||!verify(desired,count)){bool ok=rollback(saved,count);active=false;safe_state=ok;reply(false,ok?"Hardware apply rejected; previous settings restored":"Hardware apply failed; rollback incomplete. Inspect displays before retrying");json_object_put(request);break;}
            end=now_ms()+PREVIEW_TIMEOUT_MS;reply(true,NULL);
        }else if(active&&!strcmp(cmd,"check")){reply(true,NULL);
        }else if(active&&!strcmp(cmd,"keep")){reply(true,NULL);active=false;json_object_put(request);wl_display_disconnect(display);return 0;
        }else if(active&&!strcmp(cmd,"revert")){bool ok=rollback(saved,count);active=false;reply(ok,ok?NULL:"Rollback incomplete or hardware rejected previous settings");json_object_put(request);wl_display_disconnect(display);return ok?0:2;
        }else {reply(false,"No active display preview");json_object_put(request);break;}
        json_object_put(request);
    }
    bool ok=safe_state&&(!active||rollback(saved,count));reply(false,ok?"Display preview ended; previous settings restored":"Preview ended; rollback incomplete or compositor disconnected");wl_display_disconnect(display);return ok?0:2;
}
