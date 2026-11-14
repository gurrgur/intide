/* Private protocol-only server. Never connects to or modesets a real desktop. */
#define _POSIX_C_SOURCE 200809L
#include <wayland-server.h>
#include "server.h"
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct state {int x,y,transform,vrr;wl_fixed_t scale;};
struct config {struct wl_resource *manager,*head,*mode;uint32_t serial;struct state state;};
static struct state current={0,0,0,0,256};
static uint32_t serial=1;
static bool rollback_cancelled;
static const char *behavior,*logpath;
static void destroy(struct wl_client *c,struct wl_resource *r){(void)c;wl_resource_destroy(r);}
static const struct zwlr_output_head_v1_interface head_impl={destroy};
static const struct zwlr_output_mode_v1_interface mode_impl={destroy};
static void state_events(struct wl_resource *head,struct wl_resource *mode){
    zwlr_output_head_v1_send_enabled(head,1);zwlr_output_head_v1_send_current_mode(head,mode);
    zwlr_output_head_v1_send_position(head,current.x,current.y);zwlr_output_head_v1_send_transform(head,current.transform);
    zwlr_output_head_v1_send_scale(head,current.scale);zwlr_output_head_v1_send_adaptive_sync(head,current.vrr);
}
static void set_mode(struct wl_client *c,struct wl_resource *r,struct wl_resource *m){(void)c;(void)r;(void)m;}
static void custom_mode(struct wl_client *c,struct wl_resource *r,int32_t w,int32_t h,int32_t rate){(void)c;(void)r;(void)w;(void)h;(void)rate;abort();}
static void position(struct wl_client *c,struct wl_resource *r,int32_t x,int32_t y){(void)c;struct config *p=wl_resource_get_user_data(r);p->state.x=x;p->state.y=y;}
static void transform(struct wl_client *c,struct wl_resource *r,int32_t t){(void)c;((struct config*)wl_resource_get_user_data(r))->state.transform=t;}
static void scale(struct wl_client *c,struct wl_resource *r,wl_fixed_t s){(void)c;((struct config*)wl_resource_get_user_data(r))->state.scale=s;}
static void sync_state(struct wl_client *c,struct wl_resource *r,uint32_t s){(void)c;((struct config*)wl_resource_get_user_data(r))->state.vrr=s;}
static const struct zwlr_output_configuration_head_v1_interface config_head_impl={set_mode,custom_mode,position,transform,scale,sync_state};
static void enable(struct wl_client *c,struct wl_resource *r,uint32_t id,struct wl_resource *h){
    struct config *p=wl_resource_get_user_data(r);p->head=h;
    struct wl_resource *q=wl_resource_create(c,&zwlr_output_configuration_head_v1_interface,4,id);
    wl_resource_set_implementation(q,&config_head_impl,p,NULL);
}
static void disable(struct wl_client *c,struct wl_resource *r,struct wl_resource *h){(void)c;(void)r;(void)h;abort();}
static void free_config(struct wl_resource *r){free(wl_resource_get_user_data(r));}
static void apply(struct wl_client *c,struct wl_resource *r){
    (void)c;struct config *p=wl_resource_get_user_data(r);
    if(p->serial!=serial){zwlr_output_configuration_v1_send_cancelled(r);return;}
    bool reject=(strstr(behavior,"partial")&&p->state.x==100)||(strstr(behavior,"rollback-fail")&&p->state.x==0);
    if(!strcmp(behavior,"cancel-rollback-once")&&p->state.x==0&&!rollback_cancelled){rollback_cancelled=true;zwlr_output_manager_v1_send_done(p->manager,++serial);zwlr_output_configuration_v1_send_cancelled(r);return;}
    if(strstr(behavior,"rollback-fail")&&p->state.x==0){zwlr_output_configuration_v1_send_failed(r);return;}
    current=p->state;
    FILE *log=fopen(logpath,"a");fprintf(log,"%d %d %d %d %d\n",current.x,current.y,current.transform,current.scale,current.vrr);fclose(log);
    printf("{\"x\":%d}\n",current.x);fflush(stdout);
    state_events(p->head,p->mode);zwlr_output_manager_v1_send_done(p->manager,++serial);
    if(reject)zwlr_output_configuration_v1_send_failed(r);else zwlr_output_configuration_v1_send_succeeded(r);
}
static void test(struct wl_client *c,struct wl_resource *r){
    (void)c;struct config *p=wl_resource_get_user_data(r);
    if(!strcmp(behavior,"cancel"))zwlr_output_configuration_v1_send_cancelled(r);
    else if(!strcmp(behavior,"reject-test")||(p->state.vrr==1&&!strcmp(behavior,"reject-vrr")))zwlr_output_configuration_v1_send_failed(r);
    else {
        zwlr_output_configuration_v1_send_succeeded(r);
        if(!strcmp(behavior,"add-during-test")){
            struct wl_resource *h=wl_resource_create(c,&zwlr_output_head_v1_interface,4,0);
            struct wl_resource *m=wl_resource_create(c,&zwlr_output_mode_v1_interface,4,0);
            wl_resource_set_implementation(h,&head_impl,NULL,NULL);wl_resource_set_implementation(m,&mode_impl,NULL,NULL);
            zwlr_output_manager_v1_send_head(p->manager,h);zwlr_output_head_v1_send_name(h,"DP-1");
            zwlr_output_head_v1_send_mode(h,m);zwlr_output_mode_v1_send_size(m,1920,1080);zwlr_output_mode_v1_send_refresh(m,60000);
            state_events(h,m);zwlr_output_manager_v1_send_done(p->manager,++serial);
        }
    }
}
static const struct zwlr_output_configuration_v1_interface config_impl={enable,disable,apply,test,destroy};
struct binding {struct wl_resource *head,*mode;};
static void create_config(struct wl_client *c,struct wl_resource *r,uint32_t id,uint32_t s){
    struct binding *b=wl_resource_get_user_data(r);struct config *p=calloc(1,sizeof(*p));p->manager=r;p->head=b->head;p->mode=b->mode;p->serial=s;p->state=current;
    struct wl_resource *q=wl_resource_create(c,&zwlr_output_configuration_v1_interface,4,id);wl_resource_set_implementation(q,&config_impl,p,free_config);
}
static void stop(struct wl_client *c,struct wl_resource *r){(void)c;zwlr_output_manager_v1_send_finished(r);}
static const struct zwlr_output_manager_v1_interface manager_impl={create_config,stop};
static void free_binding(struct wl_resource *r){free(wl_resource_get_user_data(r));}
static void bind_manager(struct wl_client *c,void *data,uint32_t version,uint32_t id){
    (void)data;(void)version;struct binding *b=calloc(1,sizeof(*b));
    struct wl_resource *r=wl_resource_create(c,&zwlr_output_manager_v1_interface,4,id);wl_resource_set_implementation(r,&manager_impl,b,free_binding);
    b->head=wl_resource_create(c,&zwlr_output_head_v1_interface,4,0);wl_resource_set_implementation(b->head,&head_impl,NULL,NULL);
    b->mode=wl_resource_create(c,&zwlr_output_mode_v1_interface,4,0);wl_resource_set_implementation(b->mode,&mode_impl,NULL,NULL);
    zwlr_output_manager_v1_send_head(r,b->head);zwlr_output_head_v1_send_name(b->head,"eDP-1");zwlr_output_head_v1_send_description(b->head,"Private test output");
    zwlr_output_head_v1_send_physical_size(b->head,300,200);zwlr_output_head_v1_send_mode(b->head,b->mode);
    zwlr_output_mode_v1_send_size(b->mode,1920,1080);zwlr_output_mode_v1_send_refresh(b->mode,60000);zwlr_output_mode_v1_send_preferred(b->mode);
    state_events(b->head,b->mode);zwlr_output_manager_v1_send_done(r,serial);
}
int main(int argc,char **argv){
    if(argc!=3)return 1;
    behavior=argv[1];logpath=argv[2];
    struct wl_display *display=wl_display_create();
    if(!wl_global_create(display,&zwlr_output_manager_v1_interface,4,NULL,bind_manager))return 2;
    const char *name=wl_display_add_socket_auto(display);if(!name)return 3;puts(name);fflush(stdout);
    wl_display_run(display);wl_display_destroy(display);return 0;
}
