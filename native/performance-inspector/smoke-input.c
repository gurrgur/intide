/* SPDX-License-Identifier: MIT
 * Test-only virtual input client. Use solely with smoke.py's isolated display. */
#define _GNU_SOURCE
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-pointer-client.h"
#include "virtual-keyboard-client.h"
static struct wl_seat *seat;
static struct zwlr_virtual_pointer_manager_v1 *pmanager;
static struct zwp_virtual_keyboard_manager_v1 *kmanager;
static void global(void *data,struct wl_registry *r,uint32_t name,const char *interface,uint32_t version){
 (void)data;(void)version;
 if(!strcmp(interface,wl_seat_interface.name))seat=wl_registry_bind(r,name,&wl_seat_interface,1);
 if(!strcmp(interface,zwlr_virtual_pointer_manager_v1_interface.name))pmanager=wl_registry_bind(r,name,&zwlr_virtual_pointer_manager_v1_interface,1);
 if(!strcmp(interface,zwp_virtual_keyboard_manager_v1_interface.name))kmanager=wl_registry_bind(r,name,&zwp_virtual_keyboard_manager_v1_interface,1);
}
static void removed(void *d,struct wl_registry *r,uint32_t name){(void)d;(void)r;(void)name;}
int main(void){
 struct wl_display *d=wl_display_connect(NULL);if(!d)return 1;
 struct wl_registry *r=wl_display_get_registry(d);const struct wl_registry_listener listener={global,removed};wl_registry_add_listener(r,&listener,NULL);wl_display_roundtrip(d);
 if(!seat||!pmanager||!kmanager)return 2;
 struct zwlr_virtual_pointer_v1 *p=zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pmanager,seat);
 struct zwp_virtual_keyboard_v1 *k=zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(kmanager,seat);
 struct xkb_context *ctx=xkb_context_new(XKB_CONTEXT_NO_FLAGS);struct xkb_rule_names names={.layout="us"};
 struct xkb_keymap *map=xkb_keymap_new_from_names(ctx,&names,XKB_KEYMAP_COMPILE_NO_FLAGS);if(!map)return 3;
 char *text=xkb_keymap_get_as_string(map,XKB_KEYMAP_FORMAT_TEXT_V1);size_t size=strlen(text)+1;
 int fd=memfd_create("inspector-smoke-keymap",MFD_CLOEXEC);if(fd<0||write(fd,text,size)!=(ssize_t)size)return 4;
 zwp_virtual_keyboard_v1_keymap(k,WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,fd,size);close(fd);free(text);
 char command[100];while(fgets(command,sizeof command,stdin)){
  unsigned x,y,key,state;
  if(sscanf(command,"move %u %u",&x,&y)==2)zwlr_virtual_pointer_v1_motion_absolute(p,1,x,y,1280,720);
  else if(sscanf(command,"key %u %u",&key,&state)==2)zwp_virtual_keyboard_v1_key(k,1,key,state);
  else if(sscanf(command,"mod %u",&state)==1)zwp_virtual_keyboard_v1_modifiers(k,state,0,0,0);
  else if(!strcmp(command,"down\n"))zwlr_virtual_pointer_v1_button(p,2,272,WL_POINTER_BUTTON_STATE_PRESSED);
  else if(!strcmp(command,"up\n"))zwlr_virtual_pointer_v1_button(p,3,272,WL_POINTER_BUTTON_STATE_RELEASED);
  else return 5;
  zwlr_virtual_pointer_v1_frame(p);if(wl_display_roundtrip(d)<0)return 6;puts("ok");fflush(stdout);
 }
 zwp_virtual_keyboard_v1_destroy(k);zwlr_virtual_pointer_v1_destroy(p);wl_display_roundtrip(d);wl_display_disconnect(d);xkb_keymap_unref(map);xkb_context_unref(ctx);return 0;
}
