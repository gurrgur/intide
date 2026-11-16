/* Real production SSD + independent Gaussian/area reference, no shared math. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <drm_fourcc.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/transform.h>
#include <wlr/util/rounded_shadow.h>
#include "buffer.h"
#include "common/font.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "ssd.h"
#include "ssd-internal.h"
#include "theme.h"
#include "view.h"
#include "view-impl-common.h"

static unsigned scenes, pixels_checked;
static uint64_t extra_mask_records, extra_mask_pixels, native_top_pixels, outside_frame_pixels;
static bool inside(double x, double y, double w, double h, double r, bool four) {
	if (x < 0 || y < 0 || x >= w || y >= h) return false;
	if (r > w/2) r = w/2;
	if (r > (four ? h/2 : h)) r = four ? h/2 : h;
	if (r <= 0) return true;
	double dx = fmax(fmax(r-x, x-w+r), 0);
	double dy = fmax(y-h+r, four ? r-y : 0);
	dy = fmax(dy, 0);
	return dx*dx + dy*dy <= r*r;
}
static uint32_t *capture(struct wlr_scene_output *so, int w, int h) {
	struct wlr_output_state state; wlr_output_state_init(&state);
	assert(wlr_scene_output_build_state(so, &state, NULL));
	struct wlr_texture *texture = wlr_texture_from_buffer(so->output->renderer, state.buffer);
	assert(texture);
	uint32_t *p = calloc(w*h, 4); assert(p);
	assert(wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
		.data=p, .format=DRM_FORMAT_ARGB8888, .stride=w*4}));
	wlr_texture_destroy(texture);
	assert(wlr_output_commit_state(so->output, &state));
	wlr_output_state_finish(&state);
	return p;
}
static double kernel(double distance, int size) {
	int inset = size*.3;
	double coordinate = fmax(floor(inset-distance), 0);
	if (coordinate >= size+inset) return 0;
	return exp(-coordinate*coordinate / ((size+inset)*(size+inset)*.09));
}
static int radius(struct view *v) {
	int b=rc.theme->border_width;
	if (v->fullscreen || v->shaded || v->maximized == VIEW_AXIS_BOTH ||
		ssd_should_be_squared(v->ssd)) return 0;
	int r=rc.corner_radius;
	if (r > (v->current.width+2*b)/2) r=(v->current.width+2*b)/2;
	if (r > v->current.height+b) r=v->current.height+b;
	int caption=v->outline_frame ? 0 : v->ssd->titlebar.height;
	if (r > (v->current.height+caption+2*b)/2) r=(v->current.height+caption+2*b)/2;
	return r;
}
/* Independent old-inset/frame bounds, never inferred from differing pixels. */
static struct wlr_box reference_box(struct view *v,int corner,float scale,int inset) {
	int w=round(v->current.width*scale),h=round(v->current.height*scale);
	int caption=v->outline_frame ? 0 : round(v->ssd->titlebar.height*scale);
	int b=floor(rc.theme->border_width*scale);
	double r=fmax(radius(v)-rc.theme->border_width,0)*scale;
	r=fmin(r,fmin(w/2.0,(h+caption)/2.0))+b;
	double extent=r;
	bool top_inset=v->outline_frame && corner<2 && inset>0;
	if (top_inset && extent<inset*scale+b) extent=inset*scale+b;
	double l=corner&1 ? w+b-extent : -b, right=l+extent;
	double t=corner&2 ? h+b-extent : -b, bottom=t+extent;
	if (top_inset) {
		if (corner&1) l=fmax(l,floor(w/2.0));
		else right=fmin(right,floor(w/2.0));
		bottom=fmin(bottom,floor(h+b-r));
	}
	int ox,oy; wlr_scene_node_coords(&v->content_tree->node,&ox,&oy);
	int x=floor(round(ox*scale)+l),y=floor(round(oy*scale)+t);
	return (struct wlr_box){x,y,ceil(round(ox*scale)+right)-x,ceil(round(oy*scale)+bottom)-y};
}
static void reference(struct view *v, struct output *out, uint32_t *pixels,
		int pw, int ph, float scale, int transform, bool shadows, int active, float ca,bool hard) {
	int w=round(v->current.width*scale),h=round(v->current.height*scale);
	int caption=v->outline_frame ? 0 : round(v->ssd->titlebar.height*scale);
	int b=floor(rc.theme->border_width*scale);
	double r=fmax(radius(v)-rc.theme->border_width,0)*scale;
	assert(r > 0);
	int ox,oy; wlr_scene_node_coords(&v->content_tree->node, &ox,&oy);
	float *border=rc.theme->window[active].border_color;
	float *shadow=rc.theme->window[active].shadow_color;
	int size=rc.theme->window[active].shadow_size;
	int lw=round(256*scale), lh=round(192*scale);
	for (int corner=v->outline_frame ? 0 : 2; corner<4; corner++) {
		struct wlr_box box=reference_box(v,corner,scale,shadows ? size*.3 : 0);
		for (int y=box.y; y<box.y+box.height; y++) for (int x=box.x; x<box.x+box.width; x++) {
			if (caption && y < round(oy*scale)) continue;
			if (hard) {
				bool ring=false;
				for (int sy=0;sy<8;sy++) for (int sx=0;sx<8;sx++) {
					double px=x+(sx+.5)/8-round(ox*scale),py=y+(sy+.5)/8-round(oy*scale);
					bool outer=inside(px+b,py+caption+b,w+2*b,h+caption+2*b,r+b,true);
					bool client=inside(px,py+caption,w,h+caption,r,true);
					ring |= outer && !client;
				}
				/* Physical frame strokes retain AA even when client-group AA is unsupported. */
				if (ring) continue;
			}
			/* Independent nearest source sampling, including the padded edge.
			 * The real source is cropped by 1px and transformed 180 degrees. */
			int dl=round(ox*scale),dt=round(oy*scale);
			int dw=w,dh=h;
			int cx=x<dl ? dl : x>=dl+dw ? dl+dw-1 : x;
			int cy=y<dt ? dt : y>=dt+dh ? dt+dh-1 : y;
			int source_x=floor(1+v->current.width-(cx+.5-dl)*v->current.width/dw),source_y=floor(1+v->current.height-(cy+.5-dt)*v->current.height/dh);
			double shade=.2+.2*((source_x/8)%2)+.1*((source_y/8)%2);
			double client_color=(int)(shade*ca*255)/255.0;
			double client_alpha=(int)(ca*255)/255.0;
			double group[4]={0};
			int samples=hard ? 1 : 8;
			for (int sy=0; sy<samples; sy++) for (int sx=0; sx<samples; sx++) {
				double px=x+(sx+.5)/samples-round(ox*scale), py=y+(sy+.5)/samples-round(oy*scale);
				bool outer=inside(px+b,py+caption+b,w+2*b,h+caption+2*b,r+b,true);
				bool client=outer && inside(px,py+caption,w,h+caption,r,true);
				for (int k=0; k<4; k++) {
					double value=client ? (k==3 ? client_alpha : client_color) : outer ? border[k] : 0;
					if (shadows && !client) {
						double g=kernel(fmin(px,w-px)/scale,size)*kernel(fmin(py+caption,h-py)/scale,size);
						int quantized=shadow[k]*g*255;
						value += quantized/255.0 * (outer ? 1-border[3] : 1);
					}
					group[k] += value/(samples*samples);
				}
			}
			/* Background is a real checker; sample it using native rectangle edges. */
			int bx=0,by=0;
			while (bx<31 && x>=round((bx+1)*8*scale)) bx++;
			while (by<23 && y>=round((by+1)*8*scale)) by++;
			double bg=(bx+by)%2 ? .2 : .85;
			struct wlr_box p={x,y,1,1};
			wlr_box_transform(&p,&p,wlr_output_transform_invert(transform),lw,lh);
			assert(p.x>=0 && p.x<pw && p.y>=0 && p.y<ph);
			uint32_t actual=pixels[p.y*pw+p.x];
			for (int k=0; k<3; k++) {
				int expected=lround((group[k]+bg*(1-group[3]))*255);
				int got=(actual>>(16-8*k))&255;
				if (abs(got-expected)>4) {
					fprintf(stderr,"shadow reference mode=%d active=%d shadow=%d client=%g size=%dx%d scale=%g transform=%d corner=%d pixel=%d,%d channel=%d got=%d expected=%d\n",
						v->outline_frame,active,shadows,ca,w,h,scale,transform,corner,x,y,k,got,expected);
					abort();
				}
			}
			pixels_checked++;
		}
	}
	(void)out;
	scenes++;
}
static uint8_t *corner_mask(struct view *v, int pw, int ph, float scale, int transform,uint32_t *added) {
	uint8_t *mask=calloc(pw*ph,1); assert(mask);
	int ox,oy; wlr_scene_node_coords(&v->content_tree->node,&ox,&oy);
	int w=v->current.width,h=v->current.height,b=rc.theme->border_width,r=radius(v);
	if (added) *added=0;
	for (int c=v->outline_frame ? 0 : 2;c<4;c++) {
		struct wlr_box box=reference_box(v,c,scale,0);
		assert(box.x>=round((ox-b)*scale) && box.x+box.width<=round((ox+w+b)*scale));
		assert(box.y+box.height<=round((oy+h+b)*scale));
		/* Keep native caption pixels out of this client-corner comparison. */
		if (!v->outline_frame && box.y<round(oy*scale)) {
			box.height-=round(oy*scale)-box.y;
			box.y=round(oy*scale);
		} else if (v->outline_frame) assert(box.y>=round((oy-b)*scale));
		wlr_box_transform(&box,&box,wlr_output_transform_invert(transform),round(256*scale),round(192*scale));
		for (int y=box.y;y<box.y+box.height;y++) for (int x=box.x;x<box.x+box.width;x++) mask[y*pw+x]=1;
	}
	int active=v->ssd->border.subtrees[SSD_ACTIVE].tree->node.enabled ? SSD_ACTIVE : SSD_INACTIVE;
	int size=rc.theme->window[active].shadow_size;
	if (v->outline_frame && rc.shadows_enabled && size>0) for (int c=0;c<2;c++) {
		struct wlr_box box=reference_box(v,c,scale,size*.3);
		for (int y=box.y;y<box.y+box.height;y++) for (int x=box.x;x<box.x+box.width;x++) {
			struct wlr_box p={x,y,1,1};
			wlr_box_transform(&p,&p,wlr_output_transform_invert(transform),round(256*scale),round(192*scale));
			int index=p.y*pw+p.x;
			if (mask[index]) continue;
			/* Added cells must have a frame sample; never exempt desktop-only halo. */
			bool frame=false;
			for (int sy=0;sy<8;sy++) for (int sx=0;sx<8;sx++) {
				double px=(x+(sx+.5)/8)/scale-ox,py=(y+(sy+.5)/8)/scale-oy;
				frame |= inside(px+b,py+b,w+2*b,h+2*b,r,true);
			}
			if (frame) { mask[index]=1; if (added) (*added)++; }
		}
	}
	return mask;
}
/* Compare only repaired AA regions. Pkg15 GLES2 already differs outside these
 * boxes under partial damage: scene515, (168,106), 158 versus153, shadows OFF. */
static void same_corners(struct view *v,uint32_t *a,uint32_t *b,int pw,int ph,float scale,int transform,int stage) {
	uint8_t *mask=corner_mask(v,pw,ph,scale,transform,NULL);
	for (int i=0;i<pw*ph;i++) if (mask[i]) for (int k=0;k<4;k++) {
		int aa=(a[i]>>(8*k))&255,bb=(b[i]>>(8*k))&255;
		/* One encoded byte allows target quantization, not a geometry tolerance. */
		if (abs(aa-bb)>1) {
			fprintf(stderr,"corner damage mismatch scene=%u stage=%d index=%d channel=%d %d/%d\n",scenes,stage,i,k,aa,bb); abort();
		}
	}
	free(mask);
}
/* Optional exact byte stream for independent old/new non-repair comparison.
 * FD3 is supplied by the private driver, never by the normal package check. */
static void outside_record(struct view *v,uint32_t *p,int pw,int ph,float scale,int transform,int stage) {
	if (!getenv("WFDE_SHADOW_RECORD_OUTSIDE")) return;
	static FILE *file;
	if (!file) { file=fdopen(3,"wb"); assert(file); }
	uint32_t added;
	uint8_t *mask=corner_mask(v,pw,ph,scale,transform,&added);
	extra_mask_records++;
	extra_mask_pixels+=added;
	int ox,oy; wlr_scene_node_coords(&v->content_tree->node,&ox,&oy);
	int b=rc.theme->border_width,lw=round(256*scale),lh=round(192*scale);
	int l=fmax(floor((ox-b)*scale),0),right=fmin(ceil((ox+v->current.width+b)*scale),lw);
	int t=fmax(floor((oy-v->ssd->titlebar.height-b)*scale),0),bottom=fmin(ceil((oy+v->current.height+b)*scale),lh);
	outside_frame_pixels+=(uint64_t)pw*ph-(right-l)*(bottom-t);
	if (!v->outline_frame) native_top_pixels+=(uint64_t)lw*round(oy*scale);
	uint32_t count=0;
	for (int i=0;i<pw*ph;i++) count+=!mask[i];
	uint32_t header[]={scenes,stage,pw,ph,count};
	assert(fwrite(header,sizeof(header),1,file)==1);
	for (int i=0;i<pw*ph;i++) if (!mask[i]) assert(fwrite(p+i,4,1,file)==1);
	assert(!fflush(file));
	free(mask);
}
static void hard_masks(struct view *v,struct wlr_scene_buffer *client,struct output *out) {
	int bw=v->current.width+2,bh=v->current.height+2;
	void *pixels=calloc(bw*bh,4); assert(pixels);
	struct lab_data_buffer *clear=buffer_create_from_data(pixels,bw,bh,bw*4); assert(clear);
	wlr_scene_buffer_set_buffer(client,&clear->base); wlr_buffer_drop(&clear->base);
	/* Zero pixels are color-space independent; BT2020 must disable SDR AA. */
	wlr_scene_buffer_set_primaries(client,WLR_COLOR_NAMED_PRIMARIES_BT2020);
	struct wlr_output_state state; wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state,true); wlr_output_state_set_custom_mode(&state,256,192,60000);
	wlr_output_state_set_scale(&state,1); wlr_output_state_set_transform(&state,WL_OUTPUT_TRANSFORM_NORMAL);
	assert(wlr_output_commit_state(out->wlr_output,&state)); wlr_output_state_finish(&state);
	for (int active=0;active<2;active++) for (int shadow=0;shadow<2;shadow++) {
		rc.shadows_enabled=shadow; ssd_set_active(v->ssd,active);
		ssd_update_geometry(v->ssd); ssd_shadow_update(v->ssd);
		uint32_t *p=capture(out->scene_output,256,192);
		assert(out->scene_output->rounded_stats.passes==0);
		reference(v,out,p,256,192,1,WL_OUTPUT_TRANSFORM_NORMAL,shadow,active,0,true);
		free(p);
	}
}
static void asymmetric_cap(struct output *out) {
	struct wlr_output_state state; wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state,true);
	wlr_output_state_set_custom_mode(&state,1024,768,60000);
	wlr_output_state_set_scale(&state,4);
	wlr_output_state_set_transform(&state,WL_OUTPUT_TRANSFORM_NORMAL);
	assert(wlr_output_commit_state(out->wlr_output,&state)); wlr_output_state_finish(&state);
	struct wlr_scene_tree *root=wlr_scene_tree_create(&server.scene->tree);
	wlr_scene_node_set_position(&root->node,40,40);
	struct wlr_scene_tree *shadow=wlr_scene_tree_create(root),*frame=wlr_scene_tree_create(root),*client=wlr_scene_tree_create(root);
	wlr_scene_rect_create(shadow,127,3,(float[4]){0,0,.25,.25});
	float border[]={.1,.2,.3,1};
	struct wlr_scene_rect *edge=wlr_scene_rect_create(frame,129,5,border);
	wlr_scene_node_set_position(&edge->node,-1,-1);
	wlr_scene_rect_create(client,127,3,(float[4]){.8,.7,.6,1});
	pixman_region32_t mask; pixman_region32_init(&mask);
	for (int y=0;y<3;y++) for (int x=0;x<127;x++) if (inside(x+.5,y+.5,127,3,1,true)) pixman_region32_union_rect(&mask,&mask,x,y,1,1);
	wlr_scene_tree_set_clip_region(client,&mask);
	pixman_region32_clear(&mask);
	for (int y=-1;y<4;y++) for (int x=-1;x<128;x++) if (inside(x+1.5,y+1.5,129,5,2,true)) pixman_region32_union_rect(&mask,&mask,x,y,1,1);
	wlr_scene_tree_set_clip_region(frame,&mask); pixman_region32_fini(&mask);
	uint32_t *hard=capture(out->scene_output,1024,768);
	wlr_scene_tree_set_rounded(client,frame,127,3,2,1,true,border);
	struct wlr_rounded_shadow material={.size=214,.inset=64,.color={0,0,0,.25}};
	wlr_scene_tree_set_rounded_shadow(client,shadow,&material);
	uint32_t *fallback=capture(out->scene_output,1024,768);
	/* Projected half-width plus border is 258px; reject the whole cache. */
	assert(out->scene_output->rounded_stats.allocations==0);
	assert(out->scene_output->rounded_stats.passes==0);
	assert(!memcmp(hard,fallback,1024*768*4));
	free(hard); free(fallback);
	wlr_scene_node_destroy(&root->node);
	fprintf(stderr,"PASS projected cap:127x3,border1,radius2,inset64,scale4; width258 rejected, whole-cache hard fallback identical\n");
}
/* Compare the real SSD cache with its pre-optimization scalar rasterizer. */
static void cached_pixels(struct view *v) {
	struct wlr_rounded_shape shape=ssd_rounded_shape(v->ssd);
	if (shape.radius<=0) {
		for (int a=0;a<2;a++) {
			struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
			assert(!s->shape.radius);
			assert(s->bottom_right->buffer==&rc.theme->window[a].shadow_corner_bottom->base);
		}
		return;
	}
	for (int a=0;a<2;a++) {
		struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
		assert(s->rounded_bottom);
		int inset=fmax(s->material.inset,shape.radius);
		for (int top=0;top<=shape.four;top++) {
			struct lab_data_buffer *buf=top ? s->rounded_top : s->rounded_bottom;
			assert(buf && buf->base.width==s->material.size+inset);
			for (int y=0;y<buf->base.height;y++) for (int x=0;x<buf->base.width;x++) {
				double px=(double)shape.width-inset+x+.5;
				double py=top ? inset-y-.5 : (double)shape.height-inset+y+.5;
				uint8_t rgba[4]={0};
				bool caption=!shape.four && py<0 && px>=0 && px<shape.width;
				if (!caption && !wlr_rounded_client(&shape,px,py)) {
					wlr_rounded_shadow_pixel(&s->material,shape.width-px,
						top ? py : shape.height-py,rgba);
				}
				uint8_t expected[]={rgba[2],rgba[1],rgba[0],rgba[3]};
				assert(!memcmp((char *)buf->data+y*buf->stride+4*x,expected,4));
			}
		}
	}
}
static void cache_noop(struct view *v) {
	uint64_t revision=v->ssd->shadow.tree->node.visual_revision;
	ssd_shadow_update(v->ssd);
	assert(v->ssd->shadow.tree->node.visual_revision==revision);
}
static void cache_resize(struct view *v,int width,int height,bool reuse) {
	struct wlr_buffer *old[2][2]={0};
	for (int a=0;a<2;a++) {
		struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
		old[a][0]=wlr_buffer_lock(&s->rounded_bottom->base);
		if (s->rounded_top) old[a][1]=wlr_buffer_lock(&s->rounded_top->base);
	}
	v->current.width=width; v->current.height=height;
	ssd_shadow_update(v->ssd);
	for (int a=0;a<2;a++) {
		struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
		assert((&s->rounded_bottom->base==old[a][0])==reuse);
		if (old[a][1]) assert((&s->rounded_top->base==old[a][1])==reuse);
		for (int top=0;top<2;top++) if (old[a][top]) wlr_buffer_unlock(old[a][top]);
	}
	cached_pixels(v);
	cache_noop(v);
}
/* Root movement must not reapply local decoration geometry or client bindings. */
static void translation_noop(struct view *v, double x, double y) {
	struct wlr_scene_node *nodes[]={&v->ssd->border.tree->node,
		&v->ssd->titlebar.tree->node,&v->ssd->shadow.tree->node,&v->content_tree->node};
	uint64_t revisions[4];
	struct wlr_buffer *buffers[2][3];
	pixman_region32_t clip; pixman_region32_init(&clip);
	if (v->content_tree->node.clip_region)
		pixman_region32_copy(&clip,v->content_tree->node.clip_region);
	for (int i=0;i<4;i++) revisions[i]=nodes[i]->visual_revision;
	for (int a=0;a<2;a++) {
		buffers[a][0]=v->ssd->titlebar.subtrees[a].bar->buffer;
		buffers[a][1]=v->ssd->shadow.subtrees[a].bottom_right->buffer;
		buffers[a][2]=v->ssd->shadow.subtrees[a].top_right->buffer;
	}
	struct scene_rounded *owner=v->content_tree->node.rounded_owner;
	v->current.x=floor(x); v->current.y=floor(y);
	v->scene_offset_x=x-v->current.x; v->scene_offset_y=y-v->current.y;
	wlr_scene_node_set_position(&v->scene_tree->node,x,y);
	ssd_update_geometry(v->ssd);
	for (int i=0;i<4;i++) assert(nodes[i]->visual_revision==revisions[i]);
	assert(v->content_tree->node.rounded_owner==owner);
	if (v->content_tree->node.clip_region)
		assert(pixman_region32_equal(&clip,v->content_tree->node.clip_region));
	for (int a=0;a<2;a++) {
		assert(buffers[a][0]==v->ssd->titlebar.subtrees[a].bar->buffer);
		assert(buffers[a][1]==v->ssd->shadow.subtrees[a].bottom_right->buffer);
		assert(buffers[a][2]==v->ssd->shadow.subtrees[a].top_right->buffer);
	}
	pixman_region32_fini(&clip);
}
struct ssd_destroy_probe {
	struct wl_listener listener;
	bool destroyed;
};
static void ssd_destroyed(struct wl_listener *listener, void *data) {
	(void)data;
	struct ssd_destroy_probe *probe=wl_container_of(listener,probe,listener);
	probe->destroyed=true;
	wl_list_remove(&probe->listener.link);
}
/* No surface skips foreign-toplevel creation; minimized skips focus/animation. */
static void map_fixture(struct view *v) {
	v->mapped=true; v->minimized=true; v->been_mapped=true;
	wlr_scene_node_set_enabled(&v->scene_tree->node,false);
	view_impl_map(v);
	assert(!v->foreign_toplevel && !v->animation);
	assert(v->ssd && v->ssd->view==v);
	assert(v->content_tree->node.clip_region && v->content_tree->node.rounded_owner);
	v->mapped=false; v->minimized=false; v->been_mapped=false;
	wlr_scene_node_set_enabled(&v->scene_tree->node,true);
}
static void translation_regressions(struct output *out) {
	assert(wlr_output_layout_add(server.output_layout,out->wlr_output,0,0));
	uint64_t saved_id=out->id_bit; out->id_bit=1;
	struct wlr_box saved_usable=out->usable_area;
	int saved_resize=rc.resize_minimum_area;
	rc.resize_minimum_area=12;
	ssd_update_geometry(NULL); ssd_border_update(NULL);
	for (int mode=0;mode<2;mode++) {
		struct view v={.ssd_mode=mode ? LAB_SSD_MODE_BORDER : LAB_SSD_MODE_FULL,
			.outline_frame=mode,.current={80,80,65,49},.output=out,.outputs=1,.title="Drag"};
		wl_signal_init(&v.events.new_title); wl_signal_init(&v.events.new_app_id);
		wl_signal_init(&v.events.set_icon); wl_signal_init(&v.events.destroy);
		v.scene_tree=wlr_scene_tree_create(&server.scene->tree);
		wlr_scene_node_set_position(&v.scene_tree->node,80,80);
		v.content_tree=wlr_scene_tree_create(v.scene_tree);
		struct wlr_scene_rect *client=wlr_scene_rect_create(v.content_tree,65,49,(float[4]){.2,.3,.4,1});
		v.ssd=ssd_create(&v,true);
		ssd_update_geometry(v.ssd);
		float scales[]={1,1.25,1.5};
		for (int si=0;si<3;si++) {
			float scale=scales[si]; int pw=lround(256*scale),ph=lround(192*scale);
			struct wlr_output_state state; wlr_output_state_init(&state);
			wlr_output_state_set_enabled(&state,true);
			wlr_output_state_set_custom_mode(&state,pw,ph,60000);
			wlr_output_state_set_scale(&state,scale);
			wlr_output_state_set_transform(&state,WL_OUTPUT_TRANSFORM_NORMAL);
			assert(wlr_output_commit_state(out->wlr_output,&state)); wlr_output_state_finish(&state);
			for (int i=0;i<4;i++) {
				translation_noop(&v,80+i+(i&1 ? .375 : 0),80+i+(i&1 ? .625 : 0));
				uint32_t *partial=capture(out->scene_output,pw,ph);
				wlr_damage_ring_add_whole(&out->scene_output->damage_ring);
				uint32_t *full=capture(out->scene_output,pw,ph);
				same_corners(&v,partial,full,pw,ph,scale,WL_OUTPUT_TRANSFORM_NORMAL,5);
				free(partial);
				/* Explicit old-path reapplication must give exactly the same full image. */
				ssd_border_update(v.ssd);
				wlr_damage_ring_add_whole(&out->scene_output->damage_ring);
				uint32_t *forced=capture(out->scene_output,pw,ph);
				assert(!memcmp(full,forced,pw*ph*4)); free(full); free(forced);
			}
		}
		/* Exercise the shared map path after same-size content recreation. */
		wlr_damage_ring_add_whole(&out->scene_output->damage_ring);
		uint32_t *before_remap=capture(out->scene_output,384,288);
		wlr_scene_node_destroy(&v.content_tree->node);
		v.content_tree=wlr_scene_tree_create(v.scene_tree);
		client=wlr_scene_rect_create(v.content_tree,65,49,(float[4]){.2,.3,.4,1});
		assert(!v.content_tree->node.clip_region && !v.content_tree->node.rounded_owner);
		map_fixture(&v);
		wlr_damage_ring_add_whole(&out->scene_output->damage_ring);
		uint32_t *after_remap=capture(out->scene_output,384,288);
		assert(!memcmp(before_remap,after_remap,384*288*4));
		free(before_remap); free(after_remap);
		if (!mode) {
			/* Geometry may replace SSD during map: never retain its old pointer. */
			int old_height=rc.theme->titlebar_height;
			struct ssd_destroy_probe probe={.listener.notify=ssd_destroyed};
			wl_signal_add(&v.ssd->tree->node.events.destroy,&probe.listener);
			rc.theme->titlebar_height=old_height+3;
			map_fixture(&v);
			assert(probe.destroyed);
			assert(v.ssd->titlebar.height==old_height+3);
			assert(v.ssd->titlebar.tree->node.enabled);
			rc.theme->titlebar_height=old_height;
			map_fixture(&v);
			assert(v.ssd->titlebar.height==old_height);
		}
		translation_noop(&v,84.25,84.75);
		v.current.width=71; v.current.height=53;
		wlr_scene_rect_set_size(client,71,53); ssd_update_geometry(v.ssd);
		assert(v.ssd->border.subtrees[SSD_ACTIVE].stroke->width==71);
		v.shaded=true; ssd_update_geometry(v.ssd);
		translation_noop(&v,85.25,85.75);
		v.shaded=false; ssd_update_geometry(v.ssd);
		v.tiled=LAB_EDGE_LEFT; ssd_update_geometry(v.ssd);
		assert(!v.ssd->border.tree->node.enabled);
		v.tiled=0; ssd_update_geometry(v.ssd);
		assert(v.ssd->border.tree->node.enabled && v.content_tree->node.rounded_owner);
		v.outline_frame=!v.outline_frame; ssd_update_geometry(v.ssd);
		assert((v.content_tree->node.rounded_owner!=NULL)==!mode);
		v.outline_frame=mode; ssd_update_geometry(v.ssd);
		ssd_set_active(v.ssd,false); translation_noop(&v,86,86);
		ssd_set_active(v.ssd,true);
		v.visible_on_all_workspaces=true; ssd_update_geometry(v.ssd);
		assert(v.ssd->state.was_omnipresent);
		v.fullscreen=true; ssd_update_geometry(v.ssd);
		assert(!v.content_tree->node.rounded_owner && !v.ssd->extents.tree->node.enabled);
		v.fullscreen=false; ssd_update_geometry(v.ssd);
		assert(v.content_tree->node.rounded_owner);
		if (mode) {
			v.maximized=VIEW_AXIS_BOTH; ssd_update_geometry(v.ssd);
			assert(!v.ssd->border.tree->node.enabled);
			v.maximized=VIEW_AXIS_NONE; ssd_update_geometry(v.ssd);
			assert(v.ssd->border.tree->node.enabled);
		}
		/* Panel and output-edge hit areas must update without a local size change. */
		out->usable_area=(struct wlr_box){0,0,256,192};
		translation_noop(&v,80,80);
		assert(v.ssd->extents.top->node.enabled);
		out->usable_area.y=100; out->usable_area.height=92;
		translation_noop(&v,80,80);
		assert(!v.ssd->extents.top->node.enabled);
		out->usable_area=(struct wlr_box){0,0,256,192};
		translation_noop(&v,0,80);
		assert(!v.ssd->extents.left->node.enabled);
		translation_noop(&v,80,80);
		assert(v.ssd->extents.left->node.enabled);
		ssd_destroy(v.ssd); wlr_scene_node_destroy(&v.scene_tree->node);
	}
	rc.resize_minimum_area=saved_resize;
	out->usable_area=saved_usable; out->id_bit=saved_id;
	fprintf(stderr,"PASS real SSD translation: integer/fractional moves, clips/buffers/revisions/pixels, remap refresh, resize/shade/tile/outline/focus and panel/output extents\n");
}
static int compare_ns(const void *a,const void *b) {
	uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;
	return (x>y)-(x<y);
}
/* Manual CPU-only timing; held old buffers make pointer changes exact allocations. */
static void cache_benchmark(struct view *v,struct wlr_scene_rect *client) {
	for (int geometry=0;geometry<3;geometry++) for (int small=0;small<2;small++) {
		uint64_t ns[256]; unsigned changes=0;
		if (geometry==2) {
			v->current.width=small ? 29 : 1024; v->current.height=small ? 3 : 768;
			wlr_scene_rect_set_size(client,v->current.width,v->current.height);
			ssd_update_geometry(v->ssd);
		}
		for (int i=-32;i<256;i++) {
			struct wlr_buffer *old[4]={0};
			for (int a=0;a<2;a++) {
				struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
				if (s->rounded_bottom) old[2*a]=wlr_buffer_lock(&s->rounded_bottom->base);
				if (s->rounded_top) old[2*a+1]=wlr_buffer_lock(&s->rounded_top->base);
			}
			if (geometry==2) {
				v->current.x=80+(i+32)%7; v->current.y=80+(i+32)%5;
				wlr_scene_node_set_position(&v->scene_tree->node,
					v->current.x+.375,v->current.y+.625);
			} else {
				v->current.width=(small ? 29 : 1024)+(i+32)%7;
				v->current.height=(small ? 3 : 768)+(i+32)%5;
			}
			/* Client resize/occlusion bookkeeping is not part of the timed SSD call. */
			wlr_scene_rect_set_size(client,v->current.width,v->current.height);
			struct timespec start,end;
			clock_gettime(CLOCK_MONOTONIC,&start);
			if (geometry) ssd_update_geometry(v->ssd);
			else ssd_shadow_update(v->ssd);
			clock_gettime(CLOCK_MONOTONIC,&end);
			if (i>=0) ns[i]=(end.tv_sec-start.tv_sec)*UINT64_C(1000000000)+end.tv_nsec-start.tv_nsec;
			for (int a=0;a<2;a++) {
				struct ssd_shadow_subtree *s=&v->ssd->shadow.subtrees[a];
				struct wlr_buffer *now[]={s->rounded_bottom ? &s->rounded_bottom->base : NULL,
					s->rounded_top ? &s->rounded_top->base : NULL};
				for (int top=0;top<2;top++) {
					if (i>=0 && now[top] && now[top]!=old[2*a+top]) changes++;
					if (old[2*a+top]) wlr_buffer_unlock(old[2*a+top]);
				}
			}
		}
		qsort(ns,256,sizeof(ns[0]),compare_ns);
		printf("BENCH SSD corners=%d path=%s shape=%s samples=256 median_us=%.3f p95_us=%.3f pointer_changes=%u corner_allocations=%u\n",
			v->outline_frame ? 4 : 2,geometry==2 ? "translation" : geometry ? "geometry" : "shadow",small ? "small" : "large",
			ns[128]/1000.,ns[243]/1000.,changes,changes);
	}
}
static void cache_regressions(struct output *out) {
	int saved_radius=rc.corner_radius,saved_border=rc.theme->border_width;
	float saved_colors[2][4];
	for (int a=0;a<2;a++) memcpy(saved_colors[a],rc.theme->window[a].shadow_color,sizeof(saved_colors[a]));
	for (int mode=0;mode<2;mode++) {
		struct view v={.ssd_mode=mode ? LAB_SSD_MODE_NONE : LAB_SSD_MODE_FULL,
			.outline_frame=mode,.current={80,80,1024,768},.output=out,.title="Cache"};
		wl_signal_init(&v.events.new_title); wl_signal_init(&v.events.new_app_id);
		wl_signal_init(&v.events.set_icon); wl_signal_init(&v.events.destroy);
		v.scene_tree=wlr_scene_tree_create(&server.scene->tree);
		v.content_tree=wlr_scene_tree_create(v.scene_tree);
		v.ssd=ssd_create(&v,true);
		if (getenv("WFDE_BENCH_SSD")) {
			wlr_scene_node_set_position(&v.scene_tree->node,v.current.x,v.current.y);
			struct wlr_scene_rect *client=wlr_scene_rect_create(v.content_tree,
				v.current.width,v.current.height,(float[4]){.3,.4,.5,1});
			assert(client);
			int x,y;
			assert(wlr_scene_node_coords(&v.scene_tree->node,&x,&y) && x==80 && y==80);
			assert(v.output->wlr_output->enabled && v.output->wlr_output->width==2880 &&
				v.output->wlr_output->height==1800);
			assert(x+v.current.width<2880 && y+v.current.height<1800);
			cache_benchmark(&v,client);
			ssd_destroy(v.ssd); wlr_scene_node_destroy(&v.scene_tree->node);
			continue;
		}
		cached_pixels(&v);
		cache_noop(&v);
		cache_resize(&v,1101,811,true);
		cache_resize(&v,4096,2048,true);
		rc.corner_radius++;
		cache_resize(&v,4096,2048,false);
		for (int a=0;a<2;a++) rc.theme->window[a].shadow_color[0]+=.01f;
		cache_resize(&v,4096,2048,false);
		for (int a=0;a<2;a++) rc.theme->window[a].shadow_size++;
		cache_resize(&v,4096,2048,false);
		rc.theme->border_width++;
		cache_resize(&v,4096,2048,false);
		/* Sweep both sides of each state's saturation threshold, plus odd tiny clients. */
		int dims[]={1,3,5,17,29,39,40,41,63,127,128,129,257,4096};
		for (int r=1;r<=64;r*=4) {
			rc.corner_radius=r;
			for (size_t w=0;w<sizeof(dims)/sizeof(dims[0]);w++)
			for (size_t h=0;h<sizeof(dims)/sizeof(dims[0]);h++) {
				v.current.width=dims[w]; v.current.height=dims[h];
				ssd_shadow_update(v.ssd); cached_pixels(&v); cache_noop(&v);
			}
		}
		rc.corner_radius=saved_radius;
		v.current.width=1024; v.current.height=768; ssd_shadow_update(v.ssd);
		cache_resize(&v,33,768,false);
		cache_resize(&v,1024,768,false);
		cache_resize(&v,1024,3,false);
		cache_resize(&v,1024,768,false);
		v.current.width=3; ssd_shadow_update(v.ssd); cached_pixels(&v);
		cache_resize(&v,1024,768,false);
		/* Oversized themes keep the old cache and hide shadows, never relax the cap. */
		int size=rc.theme->window[0].shadow_size;
		struct lab_data_buffer *old=v.ssd->shadow.subtrees[0].rounded_bottom;
		rc.theme->window[0].shadow_size=INT32_MAX;
		ssd_shadow_update(v.ssd);
		assert(!v.ssd->shadow.tree->node.enabled);
		assert(v.ssd->shadow.subtrees[0].rounded_bottom==old);
		rc.theme->window[0].shadow_size=size;
		ssd_shadow_update(v.ssd); cached_pixels(&v);
		ssd_destroy(v.ssd); wlr_scene_node_destroy(&v.scene_tree->node);
		for (int a=0;a<2;a++) {
			memcpy(rc.theme->window[a].shadow_color,saved_colors[a],sizeof(saved_colors[a]));
			rc.theme->window[a].shadow_size--;
		}
		rc.theme->border_width=saved_border;
	}
	if (getenv("WFDE_BENCH_SSD")) return;
	fprintf(stderr,"PASS real SSD cache: scalar byte identity, both states/two/four corners, large-resize reuse, radius/material/border/narrow/short invalidation and oversized-theme fallback\n");
}
int __wrap_main(void);
int __wrap_main(void) {
	/* Generic renderer callers retain pre-0007 double half-dimension clamps. */
	assert(!wlr_rounded_inside(.3125,1.0625,5,5,3,true));
	assert(!wlr_rounded_inside(.3125,1.0625,10,5,3,true));
	if (getenv("WFDE_TEST_ZERO_SHADOWS_ONLY")) puts("SCOPED RUN: zero-size state policies only; full shadow matrix not run");
	if (getenv("WFDE_TEST_CAP_ONLY")) puts("SCOPED RUN: asymmetric allocation cap only; full shadow matrix not run");
	if (getenv("WFDE_TEST_HARD_ONLY")) puts("SCOPED RUN: real SSD unsupported-AA hard masks/transparent clients at1x; full AA matrix not run");
	server.wl_display=wl_display_create();
	server.wl_event_loop=wl_display_get_event_loop(server.wl_display);
	struct wlr_backend *backend=wlr_headless_backend_create(server.wl_event_loop);
	server.renderer=getenv("WFDE_TEST_RENDERER") ? wlr_renderer_autocreate(backend) : wlr_pixman_renderer_create();
	assert(server.renderer);
	server.allocator=wlr_allocator_autocreate(backend,server.renderer); assert(server.allocator);
	bool cpu_bench=getenv("WFDE_BENCH_SSD")!=NULL;
	int output_width=cpu_bench ? 2880 : 256,output_height=cpu_bench ? 1800 : 192;
	struct wlr_output *wo=wlr_headless_add_output(backend,output_width,output_height);
	assert(wo && wlr_output_init_render(wo,server.allocator,server.renderer));
	assert(wlr_backend_start(backend));
	server.scene=wlr_scene_create();
	server.output_layout=wlr_output_layout_create(server.wl_display);
	wl_list_init(&server.outputs); wl_list_init(&server.views);
	struct output out={.wlr_output=wo,.usable_area={0,0,output_width,output_height}};
	out.scene_output=wlr_scene_output_create(server.scene,wo);
	wl_list_insert(&server.outputs,&out.link);
	struct wlr_scene_rect *background[32][24];
	if (cpu_bench) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state,true);
		wlr_output_state_set_custom_mode(&state,output_width,output_height,60000);
		assert(wlr_output_commit_state(wo,&state));
		wlr_output_state_finish(&state);
		assert(wlr_output_layout_add(server.output_layout,wo,0,0));
		assert(wlr_scene_rect_create(&server.scene->tree,output_width,output_height,
			(float[4]){.2,.3,.4,1}));
		assert(wl_list_length(&server.scene->tree.children)==1);
		assert(wo->enabled && wo->width==2880 && wo->height==1800);
		puts("BENCH fixture=visible-SSD output=2880x1800 enabled=1 layout=0,0 background_nodes=1 opaque_client=1; CPU updates only, no rendering");
	}
	if (!cpu_bench) for (int y=0;y<24;y++) for (int x=0;x<32;x++) {
		float c=(x+y)%2 ? .2 : .85;
		background[x][y]=wlr_scene_rect_create(&server.scene->tree,8,8,(float[4]){c,c,c,1});
		wlr_scene_node_set_position(&background[x][y]->node,x*8,y*8);
	}
	FILE *config=tmpfile(); assert(config);
	assert(fputs("<labwc_config/>",config)>=0 && !fflush(config));
	char config_path[64]; snprintf(config_path,sizeof(config_path),"/proc/self/fd/%d",fileno(config));
	rcxml_read(config_path); fclose(config);
	rc.corner_radius=12; rc.shadows_enabled=true;
	if (!getenv("WFDE_BENCH_SSD")) asymmetric_cap(&out);
	float scales[]={1,2,1.25,1.5};
	int sizes[][2]={{65,49},{27,13},{27,5}};
	for (int t=0;t<(getenv("WFDE_BENCH_SSD") ? 1 : 2);t++) for (int zero=0;zero<3;zero++) {
		if (getenv("WFDE_TEST_CAP_ONLY")) continue;
		if (getenv("WFDE_TEST_ZERO_SHADOWS_ONLY") && !zero) continue;
		struct theme theme={0}; theme_init(&theme,t ? "WFDE-Dark" : "WFDE"); rc.theme=&theme;
		assert(theme.window[SSD_ACTIVE].shadow_size==50 && theme.window[SSD_INACTIVE].shadow_size==28);
		if (getenv("WFDE_BENCH_SSD")) {
			cache_regressions(&out); theme_finish(&theme); break;
		}
		if (zero) theme.window[zero-1].shadow_size=0;
		if (!zero && !getenv("WFDE_TEST_CAP_ONLY")) {
			cache_regressions(&out);
			if (!getenv("WFDE_TEST_HARD_ONLY")) translation_regressions(&out);
		}
		/* Non-opaque border exercises shadow beneath the border-only area too. */
		for (int a=0;a<2;a++) for (int k=0;k<4;k++) theme.window[a].border_color[k]*=.6;
		for (int mode=0;mode<2;mode++) for (int sz=0;sz<3;sz++) for (int alpha=0;alpha<2;alpha++) {
			if (zero && (sz != 0 || alpha != 1)) continue;
			if (getenv("WFDE_TEST_HARD_ONLY") && !alpha) continue;
			float ca=alpha ? .35 : 1;
			struct view v={.ssd_mode=mode ? LAB_SSD_MODE_NONE : LAB_SSD_MODE_FULL,.outline_frame=mode,
				.current={80,80,sizes[sz][0],sizes[sz][1]},.output=&out,.title="Shadow"};
			wl_signal_init(&v.events.new_title); wl_signal_init(&v.events.new_app_id);
			wl_signal_init(&v.events.set_icon); wl_signal_init(&v.events.destroy);
			v.scene_tree=wlr_scene_tree_create(&server.scene->tree);
			wlr_scene_node_set_position(&v.scene_tree->node,80,80);
			v.content_tree=wlr_scene_tree_create(v.scene_tree);
			int bw=v.current.width+2,bh=v.current.height+2;
			uint32_t *data=calloc(bw*bh,4); assert(data);
			for (int y=0;y<bh;y++) for (int x=0;x<bw;x++) {
				double shade=.2+.2*((x/8)%2)+.1*((y/8)%2);
				unsigned c=shade*ca*255,a=ca*255;
				data[y*bw+x]=(a<<24)|(c<<16)|(c<<8)|c;
			}
			struct lab_data_buffer *source=buffer_create_from_data(data,bw,bh,bw*4); assert(source);
			struct wlr_scene_buffer *client=wlr_scene_buffer_create(v.content_tree,&source->base);
			wlr_scene_buffer_set_source_box(client,&(struct wlr_fbox){1,1,v.current.width,v.current.height});
			wlr_scene_buffer_set_dest_size(client,v.current.width,v.current.height);
			wlr_scene_buffer_set_transform(client,WL_OUTPUT_TRANSFORM_180);
			wlr_scene_buffer_set_filter_mode(client,WLR_SCALE_FILTER_NEAREST);
			wlr_buffer_drop(&source->base);
			v.ssd=ssd_create(&v,true);
			if (getenv("WFDE_TEST_HARD_ONLY")) {
				hard_masks(&v,client,&out);
				ssd_destroy(v.ssd); wlr_scene_node_destroy(&v.scene_tree->node);
				continue;
			}
			for (int active=0;active<2;active++) for (int shadow=0;shadow<2;shadow++) {
				rc.shadows_enabled=shadow; ssd_set_active(v.ssd,active); ssd_update_geometry(v.ssd);
				ssd_shadow_update(v.ssd);
				if (!mode && theme.window[active].shadow_size > 0) {
					/* Native FULL top retains the original material bytes and placement. */
					assert(v.ssd->shadow.subtrees[active].top_right->buffer==&theme.window[active].shadow_corner_top->base);
					if (shadow) {
						/* Bottom repair must not add material inside a short native caption. */
						struct wlr_buffer *buffer=v.ssd->shadow.subtrees[active].bottom_right->buffer;
						void *bitmap_data; uint32_t format; size_t stride;
						assert(wlr_buffer_begin_data_ptr_access(buffer,WLR_BUFFER_DATA_PTR_ACCESS_READ,&bitmap_data,&format,&stride));
						assert(format==DRM_FORMAT_ARGB8888);
						int inset=buffer->width-theme.window[active].shadow_size;
						for (int y=0;y<buffer->height;y++) for (int x=0;x<buffer->width;x++) {
							double px=v.current.width-inset+x+.5,py=v.current.height-inset+y+.5;
							if (py<0 && px>=0 && px<v.current.width) assert(!*(uint32_t *)((char *)bitmap_data+y*stride+x*4));
						}
						wlr_buffer_end_data_ptr_access(buffer);
					}
				}
				for (int si=0;si<4;si++) for (int transform=0;transform<8;transform++) {
					if (zero && (si != 0 || transform != 0)) continue;
					float scale=scales[si];
					int lw=round(256*scale),lh=round(192*scale);
					int pw=transform&1 ? lh : lw,ph=transform&1 ? lw : lh;
					struct wlr_output_state state; wlr_output_state_init(&state);
					wlr_output_state_set_enabled(&state,true); wlr_output_state_set_custom_mode(&state,pw,ph,60000);
					wlr_output_state_set_scale(&state,scale); wlr_output_state_set_transform(&state,transform);
					assert(wlr_output_commit_state(wo,&state)); wlr_output_state_finish(&state);
					uint32_t *p=capture(out.scene_output,pw,ph);
					reference(&v,&out,p,pw,ph,scale,transform,shadow,active,ca,false);
					outside_record(&v,p,pw,ph,scale,transform,0);
					/* Partial background damage and translated corner phase must equal full repaint. */
					wlr_scene_rect_set_color(background[10][10],(float[4]){.7,.7,.7,1});
					uint32_t *partial=capture(out.scene_output,pw,ph);
					outside_record(&v,partial,pw,ph,scale,transform,1);
					wlr_damage_ring_add_whole(&out.scene_output->damage_ring);
					uint32_t *full=capture(out.scene_output,pw,ph);
					outside_record(&v,full,pw,ph,scale,transform,2);
					same_corners(&v,partial,full,pw,ph,scale,transform,2);
					free(partial); free(full);
					wlr_scene_rect_set_color(background[10][10],(float[4]){.85,.85,.85,1});
					wlr_scene_node_set_position(&v.scene_tree->node,81,81);
					partial=capture(out.scene_output,pw,ph);
					wlr_damage_ring_add_whole(&out.scene_output->damage_ring);
					outside_record(&v,partial,pw,ph,scale,transform,3);
					full=capture(out.scene_output,pw,ph);
					outside_record(&v,full,pw,ph,scale,transform,4);
					same_corners(&v,partial,full,pw,ph,scale,transform,4);
					free(partial); free(full);
					wlr_scene_node_set_position(&v.scene_tree->node,80,80);
					free(p);
				}
			}
			ssd_destroy(v.ssd); wlr_scene_node_destroy(&v.scene_tree->node);
		}
		theme_finish(&theme);
	}
	wl_list_remove(&out.link); wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_backend_destroy(backend); wlr_output_layout_destroy(server.output_layout);
	rcxml_finish(); wlr_allocator_destroy(server.allocator); wlr_renderer_destroy(server.renderer);
	wl_display_destroy(server.wl_display);
	font_finish();
	if (getenv("WFDE_SHADOW_RECORD_OUTSIDE")) fprintf(stderr,"MASK added outline top-inset/frame footprint pixels=%llu across%llu records; no desktop-only exclusions\n",(unsigned long long)extra_mask_pixels,(unsigned long long)extra_mask_records);
	if (getenv("WFDE_SHADOW_RECORD_OUTSIDE")) fprintf(stderr,"EXACT protected native FULL caption/top pixels=%llu; desktop-only outside rectangular-frame pixels=%llu (included in nonrepair stream)\n",(unsigned long long)native_top_pixels,(unsigned long long)outside_frame_pixels);
	if (getenv("WFDE_BENCH_SSD")) return 0;
	if (getenv("WFDE_TEST_CAP_ONLY")) puts("PASS focused asymmetric allocation cap/fallback only");
	else if (getenv("WFDE_TEST_HARD_ONLY")) printf("PASS real SSD unsupported-AA hard masks: %u scenes, %u reference pixels; fully transparent interiors/no intrinsic shadow leak\n",scenes,pixels_checked);
	else printf("PASS real SSD independent Gaussian+coverage: %u scenes, %u corner pixels; native top identity, partial damage, movement, both zero-size state policies\n",scenes,pixels_checked);
	return 0;
}
