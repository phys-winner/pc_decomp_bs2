#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define R10_LOG(...) ((void)0)
#define COM_METHOD(p,n,a) static uint32_t p##_##n(void)
#define E_INVALIDARG_ 1
#define DXGI_ERROR_INVALID_CALL_ 2
#define E_OUTOFMEMORY_ 3
#define R10_DIM_TEXTURE2D 2
#define D3D10_USAGE_DEFAULT 0
#define D3D10_BIND_RENDER_TARGET 1
#define D3D10_BIND_SHADER_RESOURCE 2
#define R10_KIND_SWAPCHAIN 5
static uint32_t mem[1024], args[6];
#define ARG(i) args[i]
#define GPTR(a) ((void *)((char *)mem+(a)))
#define MEM32(a) (*(uint32_t *)GPTR(a))
typedef struct { int refs; uint32_t guest; void (*destroy)(void *); } void_com_object;
typedef struct { void_com_object com; int kind; } dxgi_object;
typedef struct { uint32_t dim,width,height,depth,mips,layers,format,samples,usage,bind; } r10_resource_desc;
typedef struct { const char *name; } format;
static format fmt={"RGBA"};
typedef struct { dxgi_object obj; r10_resource_desc desc; int is_backbuffer; format *fmt; } r10_resource;
typedef struct { dxgi_object base; uint8_t desc[60]; r10_resource *backbuffer; uint32_t fullscreen,presents; } dxgi_swapchain;
typedef struct { r10_resource *backbuffer; uint32_t bb_width,bb_height,bb_base_width,bb_base_height; } r10_device;
static r10_device dev, *r10_dev=&dev;
static dxgi_swapchain *current;
static dxgi_swapchain *chain(void) { return current; }
static int input_w,input_h,client_w,client_h,fail,allocs;
static uint32_t factory_va=1, output_va=2;
static int swapchain_class;
static int void_android_display_size(int *w,int *h) { *w=2400;*h=1080;return 1; }
static void void_input_set_screen_size(int w,int h) {input_w=w;input_h=h;}
static void void_window_d3d_fullscreen(uint32_t hwnd,uint32_t w,uint32_t h) {assert(hwnd==42);client_w=w;client_h=h;}
static void display_size(uint32_t *s) {s[0]=2400;s[1]=1080;}
static void void_com_addref(void_com_object *o) {++o->refs;}
static void void_com_release(void_com_object *o) {if (!--o->refs) free(o);}
static void r10_object_addref_guest(uint32_t va) {(void)va;}
static int r10_create_texture_internal(r10_device *d,r10_resource_desc *desc,r10_resource **out) {
    (void)d;if(fail)return 1;
    r10_resource *r=calloc(1,sizeof *r);assert(r);r->desc=*desc;r->fmt=&fmt;
    r->obj.com.refs=1;r->obj.com.guest=10000+(++allocs);*out=r;return 0;
}
static void chain_destroy(void *o) {(void)o;}
static void void_com_wrap(void_com_object *o,void *cls,int extra) {
    (void)cls;(void)extra;o->guest=77;o->refs=1;current=(dxgi_swapchain *)o;
}
static void r10_dxgi_factory_create(uint32_t *f) {*f=1;}
#include "production.inc"
static void resize(uint32_t w,uint32_t h) {
    memset(args,0,sizeof args);args[2]=w;args[3]=h;assert(sc_ResizeBuffers()==0);
}
static void check(uint32_t w,uint32_t h,int promoted) {
    uint32_t rw=promoted?2400:w,rh=promoted?1080:h;
    assert(current->backbuffer->desc.width==rw && current->backbuffer->desc.height==rh);
    assert(dev.backbuffer==current->backbuffer && dev.bb_width==rw && dev.bb_height==rh);
    assert(dev.bb_base_width==w && dev.bb_base_height==h);
    assert(input_w==(int)rw && input_h==(int)rh);
    assert(client_w==(current->fullscreen?(int)rw:0));
    assert(client_h==(current->fullscreen?(int)rh:0));
    args[1]=512;assert(sc_GetDesc()==0);
    assert(MEM32(512)==w && MEM32(516)==h && MEM32(560)==!current->fullscreen);
    uint32_t base[2];assert(r10_scene_base_size(rw,rh,base)==promoted);
    if(promoted) assert(base[0]==w && base[1]==h);
}
static void create(uint32_t w,uint32_t h,int fullscreen) {
    memset(mem,0,sizeof mem);MEM32(64)=w;MEM32(68)=h;MEM32(80)=28;MEM32(108)=42;MEM32(112)=!fullscreen;
    uint32_t out;assert(r10_swapchain_create(&dev,64,&out)==0 && out==77);
}
static void dispose(void) {void_com_release(&current->backbuffer->obj.com);free(current);current=NULL;memset(&dev,0,sizeof dev);client_w=client_h=0;}
static void scenario(int fullscreen,int late,int optout) {
    _putenv_s("BIOSHOCK_NATIVE_UI",optout?"0":"1");
    int promoted=fullscreen && !EXPECT_GUEST && !optout;
    create(1800,810,fullscreen);check(1800,810,promoted);
    if(late) {args[1]=1;assert(sc_SetFullscreenState()==0);fullscreen=1;check(1800,810,0);}
    promoted=fullscreen && !EXPECT_GUEST && !optout;
    r10_resource *old=current->backbuffer;
    args[1]=0;args[3]=600;assert(sc_GetBuffer()==0);assert(old->obj.com.refs==2);
    resize(1067,480);check(1067,480,promoted);
    assert(current->backbuffer!=old && old->obj.com.refs==1);void_com_release(&old->obj.com);
    old=current->backbuffer;int count=allocs;resize(1067,480);assert(old==current->backbuffer && allocs==count);
    fail=1;args[2]=1800;args[3]=810;assert(sc_ResizeBuffers()==E_OUTOFMEMORY_);check(1067,480,promoted);fail=0;
    resize(1800,810);check(1800,810,promoted);
    resize(1067,480);dispose();create(1067,480,fullscreen);check(1067,480,promoted);
    resize(0,480);check(2400,480,0);resize(1800,0);check(1800,1080,0);resize(0,0);check(2400,1080,0);
    args[1]=0;assert(sc_SetFullscreenState()==0);check(2400,1080,0);
    resize(800,600);check(800,600,0);dispose();
}
int main(void) {
    for(int opt=0;opt<2;++opt) {scenario(1,0,opt);scenario(0,0,opt);scenario(0,1,opt);}
    int32_t x,y,w,h;r10_fit(1067,480,2400,1080,&x,&y,&w,&h);
    assert(x==0 && y==0 && w==2400 && h==1080);
    assert((450-x)*1067/w==200 && (300-y)*480/h==133);
    r10_fit(800,600,2400,1080,&x,&y,&w,&h);assert(x==480 && y==0 && w==1440 && h==1080);
    assert((1200-x)*800/w==400 && (540-y)*600/h==300);
    assert((x+w-1-x)*800/w==799); /* right visible edge; bars excluded by fit */
    r10_fit(1280,720,2400,1080,&x,&y,&w,&h);assert(x==240 && y==0 && w==1920 && h==1080);
    puts("Q06 production allocation/COM bodies and fit passed");return 0;
}
