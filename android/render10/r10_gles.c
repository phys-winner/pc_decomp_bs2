/* OpenGL ES 3.2 backend of the native Direct3D 10 renderer.
 *
 * - Render targets keep Direct3D's orientation: the library's vertex shaders negate clip-space Y and
 *   map depth to -w..w, so texture row 0 is the top and glViewport/glScissor take Direct3D's
 *   rectangles unchanged; the present pass flips once into the window.  Front faces swap: Direct3D's
 *   clockwise front is OpenGL's counter-clockwise in these coordinates.
 * - Uniforms and WRITE_DISCARD vertex/index data stream through one persistently mapped ring
 *   (GL_EXT_buffer_storage, a fence per segment).  A dynamic buffer the game never discards keeps its
 *   own persistent mapping: Unmap(NO_OVERWRITE) copies only the written range and does not call
 *   glBufferSubData.  WRITE_DISCARD rotates that buffer onto a fenced backing.  BIOSHOCK_R10_UPLOAD=legacy
 *   keeps the old glBufferSubData path.
 * - Textures without a GPU format (BC on Adreno) are decoded to RGBA8 when they are uploaded.
 * - The context follows the guest thread that owns the machine (d3d_gl_thread_release), or stays with a host thread that runs the
 *   calls (r10_gles_thread.h). */
#define _GNU_SOURCE
#include "r10.h"
#include "r10_shaderlib.h"
#include "r10_prune.h"
#include "r10_journal.h"
#include "r10_reuse.h"
#include "r10_vk_shaders.h"   /* the FSR1 passes as GLSL ES text */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan_core.h>   /* shader library image-view types */
#include <stdlib.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

#ifndef GL_MAP_PERSISTENT_BIT_EXT
#define GL_MAP_PERSISTENT_BIT_EXT 0x0040
#define GL_MAP_COHERENT_BIT_EXT 0x0080
#endif
#ifndef GL_MAP_WRITE_BIT
#define GL_MAP_WRITE_BIT 0x0002
#endif
#ifndef GL_MAP_INVALIDATE_RANGE_BIT
#define GL_MAP_INVALIDATE_RANGE_BIT 0x0004
#endif
#ifndef GL_MAP_UNSYNCHRONIZED_BIT
#define GL_MAP_UNSYNCHRONIZED_BIT 0x0020
#endif
#ifndef GL_DEPTH_CLAMP_EXT
#define GL_DEPTH_CLAMP_EXT 0x864F
#endif
#ifndef GL_CLIP_DISTANCE0_EXT
#define GL_CLIP_DISTANCE0_EXT 0x3000
#endif
#ifndef GL_TEXTURE_SRGB_DECODE_EXT
#define GL_TEXTURE_SRGB_DECODE_EXT 0x8A48
#define GL_DECODE_EXT 0x8A49
#define GL_SKIP_DECODE_EXT 0x8A4A
#endif
/* GL_EXT_disjoint_timer_query (GPU frame time in the statistics) */
typedef void (*PFNGETQUERYU64)(GLuint, GLenum, GLuint64 *);
static PFNGETQUERYU64 gl_query_u64;

#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
typedef void (*PFNBUFFERSTORAGE)(GLenum, GLsizeiptr, const void *, GLbitfield);

extern void *void_android_window_current(uint32_t *serial, int wait) __attribute__((weak));
extern void void_android_window_ack(uint32_t serial) __attribute__((weak));
extern void void_android_gpu_strings(const char *renderer, const char *version) __attribute__((weak));
extern int void_bioshock_srgb_textures(void) __attribute__((weak));
int void_files_cache_directory(const char *profile, const char *name, char *path, size_t cap);

/* ------------------------------------------------------------------ context */
static EGLDisplay egl_display = EGL_NO_DISPLAY;
static EGLContext egl_context = EGL_NO_CONTEXT;
static EGLSurface egl_surface = EGL_NO_SURFACE, egl_pbuffer = EGL_NO_SURFACE;
static EGLConfig egl_config;
static uint32_t egl_window_serial;
static int window_mode;
static int egl_vsync_paced;

static struct {
    int mali, mali_g51, adreno, buffer_storage, clip_distance, depth_clamp, s3tc, rgtc, astc, astc_decode, norm16, anisotropic, srgb_decode;
    int dxt1, s3tc_srgb;         /* BC1 alone (PowerVR: GL_EXT_texture_compression_dxt1), sRGB BC1-3 */
    int emulate_base_vertex;
    int float_linear, color_buffer_float, color_buffer_half_float, float_blend;
    float max_anisotropy;
    GLint max_units, max_draw_buffers, max_uniform_block;
    PFNBUFFERSTORAGE BufferStorage;
} caps;

static __thread int gl_warm_thread;   /* the background program worker (gl_warm_worker) */
#include "r10_gles_thread.h"          /* BIOSHOCK_R10_GLES_WORKER: from here on GL calls may be recorded for a thread of their own */

/* Draw-state shadow. The draw path sent every binding on every draw (glUseProgram, a format and a binding per
 * vertex attribute, every vertex buffer, uniform range, texture and sampler), and the GL drivers revalidate
 * whatever is touched, repeats included. gles_draw now skips a call whose arguments equal what the previous
 * draw left in this context. gl_current() invalidates the shadow so texture uploads, copies, clears, the present
 * pass and FSR can bind what they like. Queries and writes through GL_COPY_WRITE_BUFFER leave draw bindings
 * alone. Replaying all of them after each buffer update defeats the cache in scenes with many particles.
 * BIOSHOCK_R10_DEBUG bit 28 sends everything again (A/B). */
#define DRAW_UBO_BINDINGS 128
#define DRAW_UNITS 64
static struct {
    int valid;
    GLuint program, ib;
    const void *layout;
    GLuint vb[16]; GLintptr vb_at[16]; GLsizei vb_stride[16];
    GLuint ubo[DRAW_UBO_BINDINGS]; GLintptr ubo_at[DRAW_UBO_BINDINGS]; GLsizeiptr ubo_size[DRAW_UBO_BINDINGS];
    GLenum tex_target[DRAW_UNITS]; GLuint tex[DRAW_UNITS], sampler[DRAW_UNITS], sampler_set[DRAW_UNITS];
    GLenum active;
} draw_shadow;
static int draw_shadow_off = -1;

static void draw_shadow_forget(void) { memset(&draw_shadow, 0, sizeof draw_shadow); }

static void draw_active_texture(GLuint unit)
{
    if (draw_shadow.active != GL_TEXTURE0 + unit) { glActiveTexture(GL_TEXTURE0 + unit); draw_shadow.active = GL_TEXTURE0 + unit; }
}

static void gl_current_preserve_bindings(void)
{
    if (gt.started) return;  /* the worker has the context */
    if (egl_context == EGL_NO_CONTEXT || eglGetCurrentContext() == egl_context) return;
    EGLSurface s = egl_surface != EGL_NO_SURFACE ? egl_surface : egl_pbuffer;
    if (!eglMakeCurrent(egl_display, s, s, egl_context)) void_fatal("[r10] GL context acquire failed %04X", eglGetError());
}

static void gl_current(void)
{
    draw_shadow.valid = 0;
    gl_current_preserve_bindings();
}

/* threads.c calls this when the guest thread gives up the machine. */
void d3d_gl_thread_release(void)
{
    if (gt.started) return;
    if (egl_context == EGL_NO_CONTEXT || eglGetCurrentContext() != egl_context) return;
    if (!eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
        void_fatal("[r10] GL context release failed %04X", eglGetError());
}
void d3d_gl_thread_acquire(void) {}

static void window_leave(void *unused)
{
    (void)unused;
    eglMakeCurrent(egl_display, egl_pbuffer, egl_pbuffer, egl_context);
    if (egl_surface != EGL_NO_SURFACE) eglDestroySurface(egl_display, egl_surface);
    egl_surface = EGL_NO_SURFACE;
}

typedef struct { void *window; EGLint error; } window_args;   /* error: 0 when presenting into it */
static void window_enter(void *p)
{
    window_args *a = (window_args *)p;
    egl_surface = eglCreateWindowSurface(egl_display, egl_config, (EGLNativeWindowType)a->window, NULL);
    if (egl_surface == EGL_NO_SURFACE || !eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
        a->error = eglGetError();
        if (!a->error) a->error = EGL_BAD_SURFACE;
        R10_LOG("GLES: window surface failed %04X", a->error);
        eglMakeCurrent(egl_display, egl_pbuffer, egl_pbuffer, egl_context);
        egl_surface = EGL_NO_SURFACE;
        return;
    }
    a->error = 0;
    if (gt.started && __atomic_load_n(&gt.swap_error, __ATOMIC_ACQUIRE) != EGL_CONTEXT_LOST) __atomic_store_n(&gt.swap_error, 0, __ATOMIC_RELEASE);   /* that of the old surface */
    egl_vsync_paced = eglSwapInterval(egl_display, r10_swap_interval()) == EGL_TRUE;
    eglQuerySurface(egl_display, egl_surface, EGL_WIDTH, &gt.width);
    eglQuerySurface(egl_display, egl_surface, EGL_HEIGHT, &gt.height);
}

/* Take up the activity's current window if it changed; without one the game waits here. */
static int follow_window(void)
{
    if (!void_android_window_current) return egl_surface != EGL_NO_SURFACE;
    uint32_t serial;
    void *window = void_android_window_current(&serial, 0);
    if (serial == egl_window_serial && egl_surface != EGL_NO_SURFACE) return 1;
    gt_call(window_leave, NULL);
    egl_vsync_paced = 0;
    egl_window_serial = serial;
    if (void_android_window_ack) void_android_window_ack(serial);
    if (!window) {
        R10_LOG("GLES: surface gone, the game waits for the activity");
        void_blocking_begin_reason(MACHINE_PRESENT_WAIT);
        window = void_android_window_current(&serial, 1);
        void_blocking_end();
        egl_window_serial = serial;
    }
    window_args entered = { window, 0 };
    gt_call(window_enter, &entered);
    if (entered.error) {
        EGLint error = entered.error;
        if (void_android_window_ack) void_android_window_ack(serial);
        /* A lost context ends the start; a window the driver refuses before the first frame means OpenGL ES did
           not start (one that went away meanwhile, EGL_BAD_NATIVE_WINDOW, is no failure: the next one tries). */
        if (error == EGL_CONTEXT_LOST) r10_renderer_failed(1, "eglMakeCurrent: EGL_CONTEXT_LOST");
        if (!r10_renderer_has_presented() && error != EGL_BAD_NATIVE_WINDOW) {
            char reason[96];
            snprintf(reason, sizeof reason, "eglCreateWindowSurface: EGL error %04X", (unsigned)error);
            r10_renderer_failed(0, reason);
        }
        return 0;
    }
    R10_LOG("GLES: presenting into a new window surface");
    if (void_android_window_ack) void_android_window_ack(serial);
    return 1;
}

/* ------------------------------------------------------------------ backend objects */
typedef struct gl_res {
    GLuint id;                   /* buffer or texture */
    GLuint scaled;               /* spare backing of a scaled swap-chain buffer */
    struct gl_view *views;
    GLenum target;
    GLenum internal, format, type;
    int compressed, decoded, convert;   /* decoded: BC stored as RGBA8; convert: CPU conversion of uploads */
    int converted;               /* the converted pack's blocks (r10_pack.c) or transcoded ones: ASTC 4x4 or ETC2 RGBA8 EAC */
    int base_level, max_level;   /* the levels the last bound view selected */
    uint64_t slice_version;      /* dynamic buffers: the version whose ring slice is current */
    uint32_t slice_offset, slice_lo, slice_hi;   /* ring offset of the slice and the bytes copied into it */
    uint32_t slice_generation;
    uint64_t slice_serial;
    uint32_t clean_lo, clean_hi;  /* bytes known current since the last writable Unmap */
    uint32_t cb_offset; uint64_t cb_version, cb_data_version; uint32_t cb_generation;   /* uploaded and CPU constant-buffer versions */
    uint8_t *data;               /* constant buffers of DEFAULT usage: the bytes UpdateSubresource wrote */
    uint8_t *verify_data;        /* QA: bytes supplied for a dedicated dynamic VB/IB */
    struct dyn_store *dyn;       /* persistent backings; NULL uses the legacy buffer or the stream ring */
    uint32_t gpu_bound;          /* a draw bound this buffer since its previous CPU write */
    int stale;                   /* written by the game without a known range: draws copy what they read (dyn_fresh) */
    uint64_t *fresh;             /* one bit a page: copied since then */
    const uint8_t *bytes;        /* static vertex buffers: the mapping that r10_scene_dirty.c reads */
    uint64_t bytes_after;        /* the place in the worker's ring behind the last write into this buffer */
} gl_res;

typedef struct gl_view { GLuint tex; GLenum target; int level, layer, layers, base, levels; int depth_stencil; struct gl_view *next; } gl_view;
/* id: the game's sampler; raw: sRGB decode off; nearest: NEAREST min and mag. linear: min, mag or mip. */
typedef struct gl_sampler { GLuint id, raw, nearest; int compare, linear; } gl_sampler;
typedef struct gl_shader {
    GLuint id[2], icb;  /* ordinary and fragment-discard variants */
    int uses_vertex_id, texture_cb0, compile_failed[2], has_program;
    GLenum texture_targets[];  /* indexed by the shader library's combined samplers */
} gl_shader;

typedef struct gl_program {
    r10_shader *vs, *ps;
    uint64_t vs_hash, ps_hash;
    GLuint id;
    int clip;                    /* 1: the fragment-discard variant (draw_clips) */
    struct gl_program *next;
} gl_program;

#define PROGRAM_BUCKETS 4096
static gl_program *programs[PROGRAM_BUCKETS];
/* Only released programs enter this bounded cache. Active programs keep the original object lifetime,
 * so a busy scene cannot thrash an arbitrary active-program limit. No shader-object pointers survive
 * retirement; the executable's GLSL/interface and clip mode are fixed by the library and this context. */
#define RETIRED_PROGRAM_MAX 256u
static struct retired_program { uint64_t vs, ps, age; GLuint id; int clip; } retired_programs[RETIRED_PROGRAM_MAX];
static uint32_t retired_program_count;
static uint64_t retired_program_clock, retired_program_hits, retired_program_kept, retired_program_evicted;
static uint64_t active_program_hits;
static uint64_t foreground_compiles, foreground_compile_ns, foreground_links, foreground_link_ns;
static uint64_t foreground_binaries, foreground_binary_ns;
static uint64_t foreground_link_call_ns, foreground_binary_load_ns;
static int program_reuse = -1, program_audit;

static int program_reuse_enabled(void)
{
    if (program_reuse < 0) {
        const char *reuse = getenv("BIOSHOCK_R10_GLES_REUSE"), *audit = getenv("BIOSHOCK_R10_PIPE_AUDIT");
        program_reuse = reuse && *reuse == '1'; /* BS2: off until measured on a phone (BS1 has it on) */
        program_audit = audit && *audit && *audit != '0';
    }
    return program_reuse;
}

static void delete_game_program(GLuint id)
{
    if (!id) return;
    /* A deleted GL name can be recycled while the old executable is still bound. */
    if (draw_shadow.program == id) draw_shadow_forget();
    glDeleteProgram(id);
}

static GLuint take_retired_program(uint64_t vs, uint64_t ps, int clip)
{
    if (!program_reuse_enabled()) return 0;
    for (uint32_t i = 0; i < retired_program_count; ++i) {
        if (retired_programs[i].vs != vs || retired_programs[i].ps != ps || retired_programs[i].clip != clip) continue;
        GLuint id = retired_programs[i].id;
        retired_programs[i] = retired_programs[--retired_program_count];
        ++retired_program_hits;
        return id;
    }
    return 0;
}

static GLuint find_active_program(uint64_t vs, uint64_t ps, int clip)
{
    if (!program_reuse_enabled()) return 0;
    /* Equivalent live D3D objects use the same immutable executable. Their per-draw
     * constants and resources remain bindings, not mutable program uniforms. */
    for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
        for (gl_program *p = programs[b]; p; p = p->next)
            if (p->id && p->vs_hash == vs && p->ps_hash == ps && p->clip == clip) {
                ++active_program_hits;
                return p->id;
            }
    return 0;
}

static int program_has_active_owner(GLuint id)
{
    for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
        for (gl_program *p = programs[b]; p; p = p->next)
            if (p->id == id) return 1;
    return 0;
}

static void retire_program(gl_program *p)
{
    if (!p->id) return;
    if (program_has_active_owner(p->id)) return;
    if (!program_reuse_enabled()) { delete_game_program(p->id); return; }
    for (uint32_t i = 0; i < retired_program_count; ++i) {
        if (retired_programs[i].vs != p->vs_hash || retired_programs[i].ps != p->ps_hash || retired_programs[i].clip != p->clip) continue;
        /* Equivalent live shader objects may have made two programs. Keep one executable. */
        retired_programs[i].age = ++retired_program_clock;
        delete_game_program(p->id);
        return;
    }
    uint32_t slot = retired_program_count;
    if (slot == RETIRED_PROGRAM_MAX) {
        slot = 0;
        for (uint32_t i = 1; i < retired_program_count; ++i)
            if (retired_programs[i].age < retired_programs[slot].age) slot = i;
        delete_game_program(retired_programs[slot].id);
        ++retired_program_evicted;
    } else ++retired_program_count;
    retired_programs[slot] = (struct retired_program){p->vs_hash, p->ps_hash, ++retired_program_clock, p->id, p->clip};
    ++retired_program_kept;
}

static void release_game_programs(void)
{
    for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
        while (programs[b]) {
            gl_program *p = programs[b]; programs[b] = p->next;
            if (p->id && !program_has_active_owner(p->id)) delete_game_program(p->id);
            free(p);
        }
    while (retired_program_count) delete_game_program(retired_programs[--retired_program_count].id);
}

static void report_program_reuse(uint64_t frame)
{
    int enabled = program_reuse_enabled();
    if (frame % 300 == 0) {
        R10_LOG("GLES program reuse frame %llu: %llu hits, %llu kept, %llu evicted, %u retired live; enabled %d (%llu active, %llu retired)",
                (unsigned long long)frame, (unsigned long long)(active_program_hits + retired_program_hits),
                (unsigned long long)retired_program_kept, (unsigned long long)retired_program_evicted, retired_program_count, enabled,
                (unsigned long long)active_program_hits, (unsigned long long)retired_program_hits);
        R10_LOG("GLES foreground work frame %llu: compile %llu/%.3f ms; link %llu/%.3f ms; cached-program %llu/%.3f ms; link-call %.3f ms; binary-load %.3f ms",
                (unsigned long long)frame, (unsigned long long)foreground_compiles, foreground_compile_ns / 1e6,
                (unsigned long long)foreground_links, foreground_link_ns / 1e6,
                (unsigned long long)foreground_binaries, foreground_binary_ns / 1e6,
                foreground_link_call_ns / 1e6, foreground_binary_load_ns / 1e6);
    }
}
static GLuint null_fragment[2];
static char *clip_fragment_test;  /* library-wide varying and discard, shared by both GL contexts */
static GLuint vao, draw_fbo, read_fbo;
static GLuint cb0_textures[2];   /* one texture buffer per shader stage */
static GLuint present_program, present_vs, present_fs;
static GLint present_rect_loc, present_curve_loc;

typedef struct fbo_entry {
    uint64_t key[9];
    GLuint fbo;
    struct fbo_entry *next;
} fbo_entry;
#define FBO_BUCKETS 512
static fbo_entry *fbos[FBO_BUCKETS];

/* ------------------------------------------------------------------ the ring */
#define RING_SEGMENTS 4u
#define RING_SEGMENT (24u << 20)
static GLuint ring_buffer;
static uint8_t *ring_map, *ring_verify;
static GLsync ring_fence[RING_SEGMENTS];
static uint32_t ring_segment, ring_used, ring_generation = 1;
static uint32_t ring_draw_segments;   /* slices prepared for a draw that has not been issued yet */
static GLint ubo_align = 256;

static int ring_init(r10_device *d)
{
    glGenBuffers(1, &ring_buffer);
    glBindBuffer(GL_COPY_WRITE_BUFFER, ring_buffer);
    GLsizeiptr size = (GLsizeiptr)RING_SEGMENTS * RING_SEGMENT;
    if (caps.buffer_storage) {
        GLbitfield access = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        if (d->stream_fix || d->verify_stream) access |= GL_MAP_READ_BIT;
        caps.BufferStorage(GL_COPY_WRITE_BUFFER, size, NULL, access);
        ring_map = (uint8_t *)glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, size, access);
    }
    if (!ring_map) {
        R10_LOG("GLES: no persistent mapping; uploads use glBufferSubData");
        if (caps.buffer_storage && (d->stream_fix || d->verify_stream)) {
            /* A failed map may leave immutable storage on the name. */
            glDeleteBuffers(1, &ring_buffer);
            glGenBuffers(1, &ring_buffer);
            glBindBuffer(GL_COPY_WRITE_BUFFER, ring_buffer);
        }
        if (d->verify_stream && !(ring_verify = calloc(1, size))) return 0;
        glBufferData(GL_COPY_WRITE_BUFFER, size, ring_verify, GL_STREAM_DRAW);
    }
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &ubo_align);
    if (ubo_align < 16) ubo_align = 16;
    if (caps.max_uniform_block < 4096 * 16) {
        GLint alignment = 0;
        glGetIntegerv(GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT, &alignment);
        if (alignment > ubo_align) ubo_align = alignment;
        glGenTextures(2, cb0_textures);
    }
    return 1;
}

static void ring_next_segment(void)
{
    ring_fence[ring_segment] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ring_segment = (ring_segment + 1) % RING_SEGMENTS;
    ring_used = 0;
    ++ring_generation;
    if (ring_fence[ring_segment]) {
        uint64_t wait_start = r10_now_ns();
        void_machine_lend_begin();   /* the audio producer may render meanwhile (threads.c, Loans) */
        GLenum r = glClientWaitSync(ring_fence[ring_segment], GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull);
        void_machine_lend_end();
        if (r10_dev) r10_dev->stats.wait_us += (uint32_t)((r10_now_ns() - wait_start) / 1000);
        if (r == GL_TIMEOUT_EXPIRED || r == GL_WAIT_FAILED) {
            R10_LOG("GLES: ring wait %04X", r);
            if (r10_dev && r10_dev->stream_fix) glFinish();
        }
        glDeleteSync(ring_fence[ring_segment]);
        ring_fence[ring_segment] = 0;
    }
}

/* Room for `bytes` (aligned); returns the ring offset. */
static uint32_t ring_alloc(uint32_t bytes, uint32_t align)
{
    if (bytes > RING_SEGMENT) return UINT32_MAX;
    uint32_t at = (ring_used + align - 1) & ~(align - 1);
    if (at + bytes > RING_SEGMENT) {
        if (ring_draw_segments & (1u << ((ring_segment + 1) % RING_SEGMENTS))) return UINT32_MAX;
        ring_next_segment(); at = 0;
    }
    ring_used = at + bytes;
    return ring_segment * RING_SEGMENT + at;
}

static void ring_write(uint32_t offset, const void *data, uint32_t bytes)
{
    if (ring_map) memcpy(ring_map + offset, data, bytes);
    else {
        glBindBuffer(GL_COPY_WRITE_BUFFER, ring_buffer);
        glBufferSubData(GL_COPY_WRITE_BUFFER, offset, bytes, data);
        if (ring_verify) memcpy(ring_verify + offset, data, bytes);
    }
}

/* ------------------------------------------------------------------ helpers */
static gl_res *res_be(r10_resource *r) { return (gl_res *)r->be; }

static GLenum tex_target(const r10_resource *r)
{
    if (r->desc.dim == R10_DIM_TEXTURE3D) return GL_TEXTURE_3D;
    if (r->desc.misc & D3D10_RESOURCE_MISC_TEXTURECUBE) return r->desc.layers > 6 ? GL_TEXTURE_CUBE_MAP_ARRAY : GL_TEXTURE_CUBE_MAP;
    return r->desc.layers > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
}

static int format_usable(const r10_format *f)
{
    if (!f->gl_internal) return 0;
    if (f->kind == R10_FMT_BC) {
        /* Per format: the sRGB S3TC formats have an extension of their own, and BC1 can come alone. */
        if (f->bc > 3) return caps.rgtc;
        if (f->srgb && !caps.s3tc_srgb) return 0;
        return f->bc == 1 ? caps.s3tc || caps.dxt1 : caps.s3tc;
    }
    if (f->gl_internal == 0x805B || f->gl_internal == 0x822C || f->gl_internal == 0x822A || f->gl_internal == 0x8F9B ||
        f->gl_internal == 0x8F99 || f->gl_internal == 0x8F98) return caps.norm16;
    return 1;
}

/* Converts `w x h` texels of a subresource to what the texture stores; returns the data to upload
 * (`owned` must be freed) and its row pitch. */
static const void *convert_upload(r10_resource *r, gl_res *g, const void *data, uint32_t w, uint32_t h, uint32_t pitch,
                                  void **owned, uint32_t *out_pitch)
{
    const r10_format *f = r->fmt;
    *owned = NULL;
    *out_pitch = pitch;
    if (g->decoded == 2) {
        uint8_t *rg = (uint8_t *)malloc((size_t)w * h * 2);
        r10_bc5_to_rg8((const uint8_t *)data, w, h, pitch, rg, w * 2);
        *owned = rg;
        *out_pitch = w * 2;
        return rg;
    }
    if (g->decoded) {
        uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
        r10_bc_decode(f->bc, f->dxgi == 81 || f->dxgi == 84, (const uint8_t *)data, w, h, pitch, rgba, w * 4);
        *owned = rgba;
        *out_pitch = w * 4;
        return rgba;
    }
    if (f->gl_swizzle == 1) {           /* BGRA -> RGBA */
        uint8_t *out = (uint8_t *)malloc((size_t)w * h * 4);
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t *s = (const uint8_t *)data + (size_t)y * pitch;
            uint8_t *d = out + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; ++x) {
                d[4 * x] = s[4 * x + 2]; d[4 * x + 1] = s[4 * x + 1]; d[4 * x + 2] = s[4 * x];
                d[4 * x + 3] = f->gl_alpha_one ? 255 : s[4 * x + 3];
            }
        }
        *owned = out;
        *out_pitch = w * 4;
        return out;
    }
    if (f->gl_swizzle == 2) {           /* B5G5R5A1 -> RGBA8 */
        uint8_t *out = (uint8_t *)malloc((size_t)w * h * 4);
        for (uint32_t y = 0; y < h; ++y) {
            const uint16_t *s = (const uint16_t *)((const uint8_t *)data + (size_t)y * pitch);
            uint8_t *d = out + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; ++x) {
                uint16_t v = s[x];
                uint32_t b = v & 31, gg = (v >> 5) & 31, rr = (v >> 10) & 31;
                d[4 * x] = (uint8_t)(rr << 3 | rr >> 2); d[4 * x + 1] = (uint8_t)(gg << 3 | gg >> 2);
                d[4 * x + 2] = (uint8_t)(b << 3 | b >> 2); d[4 * x + 3] = (v & 0x8000) ? 255 : 0;
            }
        }
        *owned = out;
        *out_pitch = w * 4;
        return out;
    }
    return data;
}

static uint8_t *pack_compressed_slices(const void *data, uint32_t pitch, uint32_t slice, uint32_t bw,
                                       uint32_t bh, uint32_t depth, uint32_t block)
{
    size_t row_bytes = (size_t)bw * block;
    size_t slice_bytes = (size_t)bh * row_bytes;
    uint8_t *packed = malloc(slice_bytes * depth ? slice_bytes * depth : 1);
    if (!packed) return NULL;
    if (!slice) slice = (uint32_t)((size_t)pitch * bh);
    for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t row = 0; row < bh; ++row)
            memcpy(packed + (size_t)z * slice_bytes + (size_t)row * row_bytes,
                   (const uint8_t *)data + (size_t)z * slice + (size_t)row * pitch, row_bytes);
    return packed;
}

static uint32_t late_clear_count;            /* clears that wait for their pass: see late_clear */
static GLuint depth_copy_watch;
static void late_clears_now(void);
static void late_clears_of(const r10_resource *r);
static void late_clears_drop(const r10_resource *r);
static int depth_copy_unread(r10_device *d, r10_resource *dst, r10_resource *src, GLuint tex);
static void depth_copy_used(const r10_resource *r);
static void depth_copy_gone(const r10_resource *r);
static void upload_level(r10_resource *r, gl_res *g, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h,
                         uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    uint32_t mip = sub % r->desc.mips, layer = sub / r->desc.mips;
    uint32_t lw, lh, ld;
    r10_subresource_size(r, sub, &lw, &lh, &ld);
    glBindTexture(g->target, g->id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (g->compressed) {
        /* Whole blocks: Direct3D boxes of BC textures are block aligned. The converted pack's blocks are 16 bytes. */
        uint32_t block = g->converted ? R10_PACK_BLOCK_BYTES : r->fmt->bytes;
        uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        uint32_t slices = g->target == GL_TEXTURE_3D ? depth : 1;
        size_t bytes = (size_t)bw * bh * block * slices;
        uint8_t *packed = pack_compressed_slices(data, pitch, slice, bw, bh, slices, block);
        if (!packed) { R10_LOG("GLES: compressed texture upload allocation failed"); return; }
        uint32_t uw = x + w > lw ? lw - x : w, uh = y + h > lh ? lh - y : h;
        if (gt.on) {
            int cube = g->target == GL_TEXTURE_CUBE_MAP, volume = !cube && g->target != GL_TEXTURE_2D;
            gt_texels(&(gt_a_texels){ .target = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : g->target, .format = g->internal, .level = (GLint)mip,
                .x = (GLint)x, .y = (GLint)y, .z = (GLint)(g->target == GL_TEXTURE_3D ? z : layer), .w = (GLsizei)uw, .h = (GLsizei)uh,
                .d = (GLsizei)slices, .bytes = (GLsizei)bytes, .volume = volume, .compressed = 1, .data = packed, .held = bytes });
            return;
        }
        if (g->target == GL_TEXTURE_CUBE_MAP)
            glCompressedTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, (GLint)mip, (GLint)x, (GLint)y, (GLsizei)uw, (GLsizei)uh, g->internal, (GLsizei)bytes, packed);
        else if (g->target == GL_TEXTURE_2D)
            glCompressedTexSubImage2D(GL_TEXTURE_2D, (GLint)mip, (GLint)x, (GLint)y, (GLsizei)uw, (GLsizei)uh, g->internal, (GLsizei)bytes, packed);
        else
            glCompressedTexSubImage3D(g->target, (GLint)mip, (GLint)x, (GLint)y, (GLint)(g->target == GL_TEXTURE_3D ? z : layer), (GLsizei)uw, (GLsizei)uh, (GLsizei)slices, g->internal, (GLsizei)bytes, packed);
        free(packed);
        return;
    }
    for (uint32_t k = 0; k < depth; ++k) {
        void *owned;
        uint32_t row_pitch;
        const uint8_t *src = (const uint8_t *)data + (size_t)k * slice;
        uint32_t uw = w, uh = h;
        if (g->decoded) { uw = (x + w > lw ? lw - x : w); uh = (y + h > lh ? lh - y : h); }
        const void *pixels = convert_upload(r, g, src, g->decoded ? w : w, g->decoded ? h : h, pitch, &owned, &row_pitch);
        uint32_t texel = g->decoded == 2 ? 2 : g->decoded || r->fmt->gl_swizzle ? 4 : r->fmt->bytes;
        if (gt.on) {
            int cube = g->target == GL_TEXTURE_CUBE_MAP, volume = !cube && g->target != GL_TEXTURE_2D;
            size_t held = uh ? (size_t)row_pitch * (uh - 1) + (size_t)uw * texel : 0;      /* the last row may end with the texels */
            if (!owned) {                        /* the caller's memory */
                if (!(owned = malloc(held ? held : 1))) { R10_LOG("GLES: texture upload allocation failed"); return; }
                memcpy(owned, pixels, held);
            }
            gt_texels(&(gt_a_texels){ .target = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : g->target, .format = g->format, .type = g->type,
                .level = (GLint)mip, .x = (GLint)x, .y = (GLint)y, .z = (GLint)(g->target == GL_TEXTURE_3D ? z + k : layer),
                .row = (GLint)(row_pitch / texel), .w = (GLsizei)uw, .h = (GLsizei)uh, .d = 1, .volume = volume, .data = owned, .held = held });
            continue;
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(row_pitch / texel));
        if (g->target == GL_TEXTURE_CUBE_MAP)
            glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, (GLint)mip, (GLint)x, (GLint)y, (GLsizei)uw, (GLsizei)uh, g->format, g->type, pixels);
        else if (g->target == GL_TEXTURE_2D)
            glTexSubImage2D(GL_TEXTURE_2D, (GLint)mip, (GLint)x, (GLint)y, (GLsizei)uw, (GLsizei)uh, g->format, g->type, pixels);
        else
            glTexSubImage3D(g->target, (GLint)mip, (GLint)x, (GLint)y, (GLint)(g->target == GL_TEXTURE_3D ? z + k : layer), (GLsizei)uw, (GLsizei)uh, 1, g->format, g->type, pixels);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        free(owned);
    }
}

/* ------------------------------------------------------------------ init */
static GLuint compile_sources(GLenum stage, GLsizei count, const char *const *sources, const char *what)
{
    GLuint s = glCreateShader(stage);
    glShaderSource(s, count, sources, NULL);
    void_machine_lend_begin();
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    void_machine_lend_end();
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        R10_LOG("GLES: %s does not compile: %s", what, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint compile(GLenum stage, const char *text, const char *what)
{
    return compile_sources(stage, 1, &text, what);
}

/* The packer appends the fallback body inside an inactive GLSL block. Clip VS also carry the
 * shared fragment test. Splitting restores the exact ordinary shader on hardware and QA paths. */
static char *clip_stage_body(char *text, int vertex, char **fragment_test)
{
    const char *begin = vertex ? "\n#if 0 // BS_CLIP_FALLBACK\n" : "\n#if 0 // BS_CLIP_FRAGMENT\n";
    static const char divider[] = "\n// BS_CLIP_VERTEX\n", end[] = "\n#endif\n";
    char *body = strstr(text, begin);
    if (!body) return NULL;
    *body = 0;
    body += strlen(begin);
    char *fragment = body;
    if (vertex) {
        body = strstr(fragment, divider);
        if (!body) return NULL;
        *body = 0;
        body += sizeof divider - 1;
    }
    size_t size = strlen(body);
    if (size < sizeof end - 1 || strcmp(body + size - (sizeof end - 1), end)) return NULL;
    body[size - (sizeof end - 1)] = 0;
    if (fragment_test) *fragment_test = fragment;
    return body;
}

static const char *init_clip_distance(void)
{
    if (caps.clip_distance) return "hardware";
    if (r10_env_int("BIOSHOCK_R10_DEBUG", 0, 0, INT32_MAX) & R10_DEBUG_NO_CLIP_FALLBACK)
        return "disabled by QA";
    /* All clip VS in a pack carry the same fragment interface, including for depth-only draws. */
    uint32_t count = r10_shaderlib_count();
    for (uint32_t i = 0; i < count; ++i) {
        const r10_lib_shader *s = r10_shaderlib_shader(i);
        if (s->type != 1 || !(s->flags & R10_LIB_CLIP_DISTANCE)) continue;
        char *text = r10_shaderlib_glsl(s), *fragment = NULL;
        if (text && clip_stage_body(text, 1, &fragment)) clip_fragment_test = strdup(fragment);
        free(text);
        return clip_fragment_test ? "fragment discard" : "fragment fallback unavailable in shader library";
    }
    return "no clip-writing vertex shaders";
}

static GLuint compile_null_fragment(int clip)
{
    static const char original[] = "#version 320 es\nvoid main() {}\n";
    if (!clip) return compile(GL_FRAGMENT_SHADER, original, "null fragment shader");
    const char *sources[] = { "#version 320 es\n", clip_fragment_test, "\nvoid main() { bs_clip_test(); }\n" };
    return compile_sources(GL_FRAGMENT_SHADER, 3, sources, "clipped null fragment shader");
}

static char program_cache_dir[1100];
static uint64_t program_driver_key;
static struct {
    pthread_t thread;
    int started;
    char cache[1100], profile[1100];
    uint64_t driver, library, binary_library;
} prune_job;

static void *prune_worker(void *unused)
{
    (void)unused;
    r10_background_thread_setup();
    unsigned binaries = prune_job.cache[0] ? r10_prune_es_libraries(prune_job.cache, prune_job.driver, prune_job.binary_library, 0) : 0;
    unsigned journals = r10_prune_es_libraries(prune_job.profile, 0, prune_job.library, 1);
    if (binaries || journals) R10_LOG("GLES: pruned %u obsolete binaries and %u journals", binaries, journals);
    return NULL;
}

/* ShaderCache marker files, same lookup as r10-es-off. Read once at init. Any one of them
 * turns the program-binary cache off so a rewritten shader cannot load or store a stale binary. */
static int diag_highp, diag_invariant, diag_noclip, diag_lequal;
static int diag_nof32fix, diag_nofeedback, diag_rgba16f;
static int diag_trace;                  /* ShaderCache/r10-es-trace: read back two frames, else untouched */
static int nanclamp_keep, nanclamp_log;  /* kill switch and opt-in per-shader diagnostics */
static int trace_capture;               /* this frame is 900 or 1500 after the first map-load frame */
static int diag_world;                 /* set at the end of the first frame that drew a light pass */
static unsigned diag_frame_light;      /* EQUAL, or additive with the depth test, in this frame */
static unsigned diag_draw_logs;
static int draw_clip;                  /* the current draw runs the fragment-discard variant */
static unsigned diag_pass_additive, diag_pass_equal, diag_pass_discardvs;
static unsigned diag_presents;

/* Pass readback. Off (no marker) leaves trace_capture at 0: the draw path only tests that flag. */
typedef struct trace_unit { int bound; char fmt[48]; int w, h; } trace_unit;
static trace_unit trace_live[4];
static struct {
    int open, kind;             /* kind: 0 colour, 1 depth-only, 2 multisample (no read) */
    int as_float, w, h;
    GLuint fbo;
    unsigned draws;
    char rt[48], blend[32];
    uint64_t vs, ps;
    int cb_ok;
    float cb[8];
    trace_unit unit[4];
} trace_pass;
static void trace_note_unit(GLuint unit, GLuint tex, const r10_view *v);
static void trace_fbo(r10_device *d, GLuint fbo);

/* Link lines stop after 16. One summary is printed at the end of warm_programs, or at 256 loads
 * when that warm pass did not run. Mismatches move a load from ok to rejected. */
static unsigned binary_loads, binary_ok, binary_rejected;
static unsigned binary_link_logs, binary_mismatch_logs;
static int binary_summary_done, binary_warm_active, binary_sampler_skip_logged;

static void binary_log_summary(void)
{
    if (binary_summary_done) return;
    binary_summary_done = 1;
    R10_LOG("GLES BINARY loads=%u ok=%u rejected=%u", binary_loads, binary_ok, binary_rejected);
}

static void binary_maybe_summary(void)
{
    if (!binary_summary_done && !binary_warm_active && binary_loads >= 256)
        binary_log_summary();
}

static void binary_reject(GLuint program, const char *path, int ubo, int want, int got)
{
    glDeleteProgram(program);
    if (path) unlink(path);
    if (binary_ok) --binary_ok;
    ++binary_rejected;
    if (binary_mismatch_logs < 16) {
        R10_LOG("GLES BINARY mismatch %s ubo=%d want=%d got=%d", path ? path : "", ubo, want, got);
        ++binary_mismatch_logs;
    }
}

static int gl_uniform_is_sampler(GLenum type)
{
    static const GLenum kinds[] = {
        GL_SAMPLER_2D, GL_SAMPLER_3D, GL_SAMPLER_CUBE, GL_SAMPLER_2D_SHADOW,
        GL_SAMPLER_2D_ARRAY, GL_SAMPLER_2D_ARRAY_SHADOW, GL_SAMPLER_CUBE_SHADOW,
        GL_SAMPLER_2D_MULTISAMPLE, GL_SAMPLER_2D_MULTISAMPLE_ARRAY,
        GL_SAMPLER_CUBE_MAP_ARRAY, GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW, GL_SAMPLER_BUFFER,
        GL_INT_SAMPLER_2D, GL_INT_SAMPLER_3D, GL_INT_SAMPLER_CUBE, GL_INT_SAMPLER_2D_ARRAY,
        GL_INT_SAMPLER_2D_MULTISAMPLE, GL_INT_SAMPLER_2D_MULTISAMPLE_ARRAY,
        GL_INT_SAMPLER_CUBE_MAP_ARRAY, GL_INT_SAMPLER_BUFFER,
        GL_UNSIGNED_INT_SAMPLER_2D, GL_UNSIGNED_INT_SAMPLER_3D, GL_UNSIGNED_INT_SAMPLER_CUBE,
        GL_UNSIGNED_INT_SAMPLER_2D_ARRAY, GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE,
        GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE_ARRAY, GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY,
        GL_UNSIGNED_INT_SAMPLER_BUFFER,
    };
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; ++i)
        if (kinds[i] == type) return 1;
    return 0;
}

static void binary_uniform_base_name(char *name)
{
    size_t n = strlen(name);
    if (n >= 3 && name[n - 3] == '[' && name[n - 2] == '0' && name[n - 1] == ']')
        name[n - 3] = 0;
}

/* r10_lib_combined.unit is the GLSL layout(binding) of bs_vs_tT_sS / bs_ps_tT_sS (bs_shaderc.cpp). */
static int binary_sampler_unit(const r10_lib_shader *lib, const char *uniform, int *unit)
{
    if (!lib || !lib->combined_count || !r10_lib) return 0;
    const r10_lib_combined *combined = (const r10_lib_combined *)r10_lib_at(lib->combined);
    for (uint32_t i = 0; i < lib->combined_count; ++i) {
        char expect[48];
        snprintf(expect, sizeof expect, lib->type ? "bs_vs_t%d_s%d" : "bs_ps_t%d_s%d",
                 (int)combined[i].texture, (int)combined[i].sampler);
        if (strcmp(expect, uniform) != 0) continue;
        *unit = (int)combined[i].unit;
        return 1;
    }
    return 0;
}

static int binary_stage_ubos_ok(GLuint program, const r10_lib_shader *lib, const char *path)
{
    if (!lib || !lib->ubo_count || !r10_lib) return 1;
    const r10_lib_ubo *ubos = (const r10_lib_ubo *)r10_lib_at(lib->ubos);
    for (uint32_t i = 0; i < lib->ubo_count; ++i) {
        char block[32];
        snprintf(block, sizeof block, "%s%u", lib->type ? "bs_vs_cb" : "bs_ps_cb", (unsigned)ubos[i].slot);
        GLuint index = glGetUniformBlockIndex(program, block);
        GLint got = -1;
        if (index != GL_INVALID_INDEX)
            glGetActiveUniformBlockiv(program, index, GL_UNIFORM_BLOCK_BINDING, &got);
        if (index == GL_INVALID_INDEX || got != (GLint)ubos[i].binding) {
            binary_reject(program, path, (int)ubos[i].slot, (int)ubos[i].binding, (int)got);
            return 0;
        }
    }
    return 1;
}

/* Sampler units live on r10_lib_combined. A program whose library entries have none (only the runtime
 * BS_CB0_UNIT texture, for example) skips that check once per process. */
static int binary_samplers_ok(GLuint program, const r10_lib_shader *vs, const r10_lib_shader *ps, const char *path)
{
    int carried = (vs && vs->combined_count) || (ps && ps->combined_count);
    GLint count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    for (GLint i = 0; i < count; ++i) {
        char name[128];
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(program, (GLuint)i, (GLsizei)sizeof name, NULL, &size, &type, name);
        if (size < 1 || !gl_uniform_is_sampler(type)) continue;
        if (!carried) {
            if (!binary_sampler_skip_logged) {
                binary_sampler_skip_logged = 1;
                R10_LOG("GLES BINARY sampler units absent; skipping sampler check");
            }
            return 1;
        }
        binary_uniform_base_name(name);
        int unit = -1;
        if (!binary_sampler_unit(vs, name, &unit) && !binary_sampler_unit(ps, name, &unit))
            continue;
        GLint loc = glGetUniformLocation(program, name);
        GLint got = -1;
        if (loc >= 0) glGetUniformiv(program, loc, &got);
        if (loc < 0 || got != unit) {
            binary_reject(program, path, -1, unit, (int)got);
            return 0;
        }
    }
    return 1;
}

/* Returns 1 when every declared block binding matches. On mismatch the program is deleted and the
 * cache file is removed so the source link rewrites it. */
static int binary_bindings_ok(GLuint program, const r10_lib_shader *vs, const r10_lib_shader *ps, const char *path)
{
    if (!binary_stage_ubos_ok(program, vs, path)) return 0;
    if (!binary_stage_ubos_ok(program, ps, path)) return 0;
    return binary_samplers_ok(program, vs, ps, path);
}

static GLuint load_program_binary(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    uint32_t header[2];
    GLuint program = 0;
    if (fread(header, sizeof header, 1, file) == 1 && header[1] && header[1] <= 8 * 1024 * 1024) {
        void *data = malloc(header[1]);
        if (data && fread(data, 1, header[1], file) == header[1]) {
            program = glCreateProgram();
            glProgramBinary(program, header[0], data, (GLsizei)header[1]);
            GLint linked = 0;
            glGetProgramiv(program, GL_LINK_STATUS, &linked);
            ++binary_loads;
            if (linked) ++binary_ok;
            else ++binary_rejected;
            if (binary_link_logs < 16) {
                R10_LOG("GLES BINARY linked %d %s", linked, path);
                ++binary_link_logs;
            }
            if (!linked) { glGetError(); glDeleteProgram(program); program = 0; }
        }
        free(data);
    }
    fclose(file);
    return program;
}

static void save_program_binary(GLuint program, const char *path)
{
    GLint capacity = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &capacity);
    if (capacity <= 0 || capacity > 8 * 1024 * 1024) return;
    void *data = malloc((size_t)capacity);
    if (!data) return;
    GLsizei length = 0;
    GLenum format;
    glGetProgramBinary(program, capacity, &length, &format, data);
    if (length > 0) {
        char draft[1400];
        int n = snprintf(draft, sizeof draft, "%s.XXXXXX", path);
        int fd = n > 0 && n < (int)sizeof draft ? mkstemp(draft) : -1;
        if (fd >= 0) {
            FILE *file = fdopen(fd, "wb");
            uint32_t header[] = { format, (uint32_t)length };
            if (file) {
                int ok = fwrite(header, sizeof header, 1, file) == 1 && fwrite(data, 1, length, file) == (size_t)length;
                if (!fclose(file) && ok) rename(draft, path);
            } else close(fd);
            unlink(draft);
        }
    }
    free(data);
}

static GLuint link_program(GLuint vs, GLuint fs, const char *what, const char *cache)
{
    GLuint p = glCreateProgram();
    if (cache) glProgramParameteri(p, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        R10_LOG("GLES: %s does not link: %s", what, log);
        glDeleteProgram(p);
        return 0;
    }
    glDetachShader(p, vs);
    glDetachShader(p, fs);
    return p;
}

static const char present_vs_text[] =
    "#version 320 es\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    uv = vec2(p.x, 1.0 - p.y);\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char present_fs_text[] =
    "#version 320 es\n"
    "precision highp float;\n"
    "in vec2 uv;\n"
    "layout(binding = 0) uniform highp sampler2D image;\n"
    "uniform vec4 rect;\n"
    /* Display gamma ramp of the game's brightness page, the same curve as shaders/present.frag. */
    "uniform vec4 curve[6];\n"
    "layout(location = 0) out vec4 color;\n"
    "float ramp(float x) {\n"
    "    float at = sqrt(clamp(x, 0.0, 1.0)) * 23.0;\n"
    "    int i = min(int(at), 22);\n"
    "    float x0 = float(i * i), x1 = float((i + 1) * (i + 1));\n"
    "    return mix(curve[i >> 2][i & 3], curve[(i + 1) >> 2][(i + 1) & 3], (at * at - x0) / (x1 - x0));\n"
    "}\n"
    "void main() {\n"
    "    vec3 c = texture(image, rect.xy + uv * rect.zw).rgb;\n"
    "    if (curve[0].x < -1.5) c = pow(c, vec3(-2.0 - curve[0].x));\n"
    "    else if (curve[0].x >= 0.0) c = vec3(ramp(c.r), ramp(c.g), ramp(c.b));\n"
    "    color = vec4(c, 1.0);\n"
    "}\n";
extern void r10_gamma_curve(float out[24]);   /* r10_dxgi.c */

void void_native_worker_offload_begin(void);    /* threads.c */
void void_native_worker_affinity_end(void);

/* The GL driver's threads are born inside EGL initialisation on the calling guest thread, pinned to the guest
 * machine's prime core: they get the big cores beside it instead (see vk_init). */
static int diag_ident(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int diag_marker(const char *name)
{
    char path[1120];
    int n = snprintf(path, sizeof path, "%s/%s", program_cache_dir, name);
    return n > 0 && n < (int)sizeof path && !access(path, F_OK);
}

/* Clip emulation stays (name-matched varyings). The helper's discard is removed, so a light
 * fragment is no longer killed by a negative clip distance. */
static void diag_strip_clip_discard(void)
{
    char *p;
    if (!diag_noclip || !clip_fragment_test) return;
    p = clip_fragment_test;
    while ((p = strstr(p, "discard")) != NULL) {
        int left = p == clip_fragment_test || !diag_ident((unsigned char)p[-1]);
        int right = !diag_ident((unsigned char)p[7]);
        if (left && right) memmove(p, p + 7, strlen(p + 7) + 1);
        else p += 7;
    }
}

static int diag_prec_type(const char *s)
{
    static const char *const types[] = {
        "float", "vec2", "vec3", "vec4",
        "mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4", "mat4x2", "mat4x3", "mat4x4",
        "mat2", "mat3", "mat4",
        "ivec2", "ivec3", "ivec4", "uvec2", "uvec3", "uvec4",
        "int", "uint",
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; ++i) {
        size_t n = strlen(types[i]);
        if (strncmp(s, types[i], n) == 0 && !diag_ident((unsigned char)s[n])) return 1;
    }
    return 0;
}

/* After the leading preprocessor block (#version, #extension, and the #ifdef that wraps it). */
static size_t diag_insert_at(const char *s)
{
    const char *p = s;
    while (*p) {
        const char *q = p;
        while (*q == ' ' || *q == '\t') ++q;
        if (*q == '\n' || *q == '\r') {
            p = (*q == '\r' && q[1] == '\n') ? q + 2 : q + 1;
            continue;
        }
        if (*q == '#') {
            const char *nl = strchr(q, '\n');
            if (!nl) return strlen(s);
            p = nl + 1;
            continue;
        }
        return (size_t)(p - s);
    }
    return (size_t)(p - s);
}

/* highp: mediump/lowp float and int qualifiers become highp, and a missing default precision is
 * inserted once. invariant: `invariant gl_Position;` once per VS. A second copy is a compile error,
 * and es_fixup already emits one, so an existing declaration is left in place. */
static char *diag_rewrite_source(const char *body, int vertex)
{
    int prec = diag_highp, inv = diag_invariant && vertex;
    size_t n, at, extra_n;
    char *out, *w;
    const char *p;
    char extra[128];
    if ((!prec && !inv) || !body) return NULL;
    n = strlen(body);
    out = (char *)malloc(n * 2 + 160);
    if (!out) return NULL;
    w = out;
    for (p = body; *p;) {
        int word = p == body || !diag_ident((unsigned char)p[-1]);
        int low = word && strncmp(p, "lowp", 4) == 0 && !diag_ident((unsigned char)p[4]);
        int med = word && strncmp(p, "mediump", 7) == 0 && !diag_ident((unsigned char)p[7]);
        if (prec && (low || med)) {
            const char *q = p + (low ? 4 : 7);
            while (*q == ' ' || *q == '\t') ++q;
            if (diag_prec_type(q)) {
                memcpy(w, "highp", 5);
                w += 5;
                p += low ? 4 : 7;
                continue;
            }
        }
        *w++ = *p++;
    }
    *w = 0;
    extra[0] = 0;
    if (prec && !strstr(out, "precision highp float")) strcat(extra, "precision highp float;\n");
    if (prec && !strstr(out, "precision highp int")) strcat(extra, "precision highp int;\n");
    at = diag_insert_at(out);
    if (extra[0] == 0 && inv) {
        const char *q = out + at;
        for (;;) {
            const char *s = q;
            while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') ++s;
            if (strncmp(s, "precision ", 10) != 0) break;
            s = strchr(s, '\n');
            if (!s) { q += strlen(q); break; }
            q = s + 1;
        }
        at = (size_t)(q - out);
    }
    if (inv && !strstr(out, "invariant gl_Position")) strcat(extra, "invariant gl_Position;\n");
    extra_n = strlen(extra);
    if (extra_n) {
        memmove(out + at + extra_n, out + at, strlen(out + at) + 1);
        memcpy(out + at, extra, extra_n);
    }
    return out;
}

static int gles_init_inner(r10_device *d);
static void warm_programs(void);
static void release_warm_programs(void);
static void gl_warm_stop(void);
static void gl_journal_close(void);
static void egl_context_back(void)
{
    if (gt.started) return;
    gl_current();
}
static int gles_init(r10_device *d)
{
    void_native_worker_offload_begin();
    int ok = gles_init_inner(d);
    /* 1, 2 (default on a Mali-G51: 2) = the GL calls run on a host thread of their own (r10_gles_thread.h), 0 = on the game's thread as before. The ring must be mapped:
     * without GL_EXT_buffer_storage every constant buffer would be an upload. */
    int worker = ok ? r10_env_int("BIOSHOCK_R10_GLES_WORKER", caps.mali_g51 ? 2 : 0, 0, 2) : 0;
    if (worker) {
        gt.pace = worker > 1;
        int on = ring_map && gt_start();
        if (!on) { egl_context_back(); }
        R10_LOG("GLES: calls run on %s", on ? "a thread of their own" : "the game's thread (the worker did not start)");
    }
    void_native_worker_affinity_end();
    return ok;
}

static int gles_init_inner(r10_device *d)
{
    (void)d;
    egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(egl_display, NULL, NULL)) {
        EGLint error = eglGetError();
        R10_LOG("GLES: eglInitialize failed %04X", error);
        r10_start_error("eglInitialize: EGL error %04X", (unsigned)error);
        return 0;
    }
    uint32_t serial = 0;
    void *window = void_android_window_current ? void_android_window_current(&serial, 1) : NULL;
    window_mode = window != NULL;
    egl_window_serial = serial;
    const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                             EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE };
    EGLint n = 0;
    if (!eglChooseConfig(egl_display, attrs, &egl_config, 1, &n) || !n) {
        R10_LOG("GLES: no EGL config");
        r10_start_error("eglChooseConfig: no OpenGL ES 3 RGBA8888 configuration");
        return 0;
    }
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2, EGL_NONE };
    egl_context = eglCreateContext(egl_display, egl_config, EGL_NO_CONTEXT, ctx);
    if (egl_context == EGL_NO_CONTEXT) {
        EGLint error = eglGetError();
        R10_LOG("GLES: no OpenGL ES 3.2 context (%04X)", error);
        r10_start_error("eglCreateContext: no OpenGL ES 3.2 context (EGL error %04X)", (unsigned)error);
        return 0;
    }
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    egl_pbuffer = eglCreatePbufferSurface(egl_display, egl_config, pb);
    if (window) egl_surface = eglCreateWindowSurface(egl_display, egl_config, (EGLNativeWindowType)window, NULL);
    EGLSurface s = egl_surface != EGL_NO_SURFACE ? egl_surface : egl_pbuffer;
    if (!eglMakeCurrent(egl_display, s, s, egl_context)) {
        EGLint error = eglGetError();
        R10_LOG("GLES: eglMakeCurrent failed %04X", error);
        r10_start_error("eglMakeCurrent: EGL error %04X", (unsigned)error);
        return 0;
    }
    egl_vsync_paced = egl_surface != EGL_NO_SURFACE &&
                      eglSwapInterval(egl_display, r10_swap_interval()) == EGL_TRUE;
    if (void_android_window_ack) void_android_window_ack(serial);
    const char *ext = (const char *)glGetString(GL_EXTENSIONS), *gpu_name = (const char *)glGetString(GL_RENDERER);
    ext = ext ? ext : "";
    caps.adreno = gpu_name && strstr(gpu_name, "Adreno") != NULL;
    r10_transcode_default = !caps.adreno;
    caps.buffer_storage = strstr(ext, "GL_EXT_buffer_storage") != NULL;
    caps.BufferStorage = (PFNBUFFERSTORAGE)eglGetProcAddress("glBufferStorageEXT");
    if (!caps.BufferStorage) caps.buffer_storage = 0;
    caps.clip_distance = strstr(ext, "GL_EXT_clip_cull_distance") != NULL;
    caps.depth_clamp = strstr(ext, "GL_EXT_depth_clamp") != NULL;
    caps.s3tc = strstr(ext, "GL_EXT_texture_compression_s3tc") != NULL;
    caps.s3tc_srgb = strstr(ext, "GL_EXT_texture_compression_s3tc_srgb") != NULL;
    caps.dxt1 = strstr(ext, "GL_EXT_texture_compression_dxt1") != NULL;
    if (r10_env_int("BIOSHOCK_R10_GLES_NO_BC", 0, 0, 1)) {   /* QA: a GPU without S3TC as PowerVR, so that an Adreno shows the converted textures */
        caps.s3tc = caps.s3tc_srgb = caps.dxt1 = 0;
        r10_transcode_default = 1;
    }
    caps.rgtc = strstr(ext, "GL_EXT_texture_compression_rgtc") != NULL;
    caps.astc = strstr(ext, "GL_KHR_texture_compression_astc_ldr") != NULL;
    caps.astc_decode = strstr(ext, "GL_EXT_texture_compression_astc_decode_mode") != NULL && r10_transcode_on();
    /* The converted pack (r10_pack.c): ASTC with the extension, ETC2 is core in OpenGL ES 3.0. */
    r10_gles_backend.pack_formats = (caps.astc ? R10_PACK_ASTC : 0) | R10_PACK_ETC2;
    caps.norm16 = strstr(ext, "GL_EXT_texture_norm16") != NULL;
    caps.anisotropic = strstr(ext, "GL_EXT_texture_filter_anisotropic") != NULL;
    caps.srgb_decode = strstr(ext, "GL_EXT_texture_sRGB_decode") != NULL;
    caps.float_linear = strstr(ext, "GL_OES_texture_float_linear") != NULL;
    caps.color_buffer_float = strstr(ext, "GL_EXT_color_buffer_float") != NULL;
    caps.color_buffer_half_float = strstr(ext, "GL_EXT_color_buffer_half_float") != NULL;
    caps.float_blend = strstr(ext, "GL_EXT_float_blend") != NULL;
    const char *renderer = (const char *)glGetString(GL_RENDERER), *version = (const char *)glGetString(GL_VERSION);
    caps.mali = renderer && strstr(renderer, "Mali") != NULL;
    const char *g51 = renderer ? strstr(renderer, "Mali-G51") : NULL;
    int mali_g51 = caps.mali_g51 = g51 && (g51[8] < '0' || g51[8] > '9');
    caps.emulate_base_vertex = renderer && (strstr(renderer, "Mali-T") || mali_g51);
    if (strstr(ext, "GL_EXT_disjoint_timer_query") && !(mali_g51 && version && strstr(version, "r18p0")))
        gl_query_u64 = (PFNGETQUERYU64)eglGetProcAddress("glGetQueryObjectui64vEXT");
    if (caps.emulate_base_vertex) R10_LOG("GLES: using vertex buffer offsets for indexed base vertices");
    if (caps.anisotropic) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &caps.max_anisotropy);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &caps.max_units);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &caps.max_draw_buffers);
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &caps.max_uniform_block);
    r10_gles_backend.bc_supported = caps.s3tc;
    const char *clip_mode = init_clip_distance();
    R10_LOG("GLES: %s / %s / %s; buffer storage %d, clip distance %d (%s), depth clamp %d, S3TC %d (sRGB %d, DXT1 %d), RGTC %d, ASTC %d, units %d",
            (const char *)glGetString(GL_VENDOR), renderer, version, caps.buffer_storage, caps.clip_distance, clip_mode, caps.depth_clamp,
            caps.s3tc, caps.s3tc_srgb, caps.dxt1, caps.rgtc, caps.astc, caps.max_units);
    R10_LOG("GLES EXT float_linear=%d cbf=%d cbhf=%d float_blend=%d",
            caps.float_linear, caps.color_buffer_float, caps.color_buffer_half_float, caps.float_blend);
    if (void_android_gpu_strings) void_android_gpu_strings(renderer, version);
    GLint program_binary_formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &program_binary_formats);
    const char *profile = void_data_dir();
    program_cache_dir[0] = 0;
    if (profile &&
        !void_files_cache_directory(profile, "ShaderCache", program_cache_dir, sizeof program_cache_dir)) {
        program_cache_dir[0] = 0;
        R10_LOG("GLES: could not create the program binary cache directory");
    }
    diag_highp = diag_invariant = diag_noclip = diag_lequal = 0;
    diag_nof32fix = diag_nofeedback = diag_rgba16f = diag_trace = 0;
    nanclamp_keep = nanclamp_log = 0;
    if (program_cache_dir[0]) {
        nanclamp_keep = diag_marker("r10-es-nanclamp");
        nanclamp_log = diag_marker("r10-es-nanclamp-log");
        diag_highp = diag_marker("r10-es-highp");
        diag_invariant = diag_marker("r10-es-invariant");
        diag_noclip = diag_marker("r10-es-noclip");
        diag_lequal = diag_marker("r10-es-lequal");
        diag_nof32fix = diag_marker("r10-es-nof32fix");
        diag_nofeedback = diag_marker("r10-es-nofeedback");
        diag_rgba16f = diag_marker("r10-es-rgba16f");
        diag_trace = diag_marker("r10-es-trace");
        if (diag_marker("r10-es-off")) {
            program_cache_dir[0] = 0;
            R10_LOG("GLES BINARY cache disabled by r10-es-off");
        }
    }
    /* A rewritten shader must not load or store a binary built from the packed source. */
    if (!program_binary_formats || diag_highp || diag_invariant || diag_noclip || diag_lequal) program_cache_dir[0] = 0;
    R10_LOG("GLES nanclamp rewrite=%s", nanclamp_keep ? "off" : "on");
    R10_LOG("GLES DIAG highp=%d invariant=%d noclip=%d lequal=%d",
            diag_highp, diag_invariant, diag_noclip, diag_lequal);
    R10_LOG("GLES FIX f32=%d nof32fix=%d nofeedback=%d rgba16f=%d",
            !caps.float_linear && !diag_nof32fix, diag_nof32fix, diag_nofeedback, diag_rgba16f);
    R10_LOG("GLES TRACE on=%d", diag_trace);
    diag_strip_clip_discard();
    program_driver_key = 1469598103934665603ull;
    const char *const driver[] = { renderer, version };
    for (unsigned i = 0; i < sizeof driver / sizeof *driver; ++i)
        for (const unsigned char *c = (const unsigned char *)driver[i]; c && *c; ++c)
            program_driver_key = (program_driver_key ^ *c) * 1099511628211ull;
    const GLint shader_caps[] = { caps.max_uniform_block, caps.max_units, caps.clip_distance };
    for (unsigned i = 0; i < sizeof shader_caps / sizeof *shader_caps; ++i)
        program_driver_key = (program_driver_key ^ (uint32_t)shader_caps[i]) * 1099511628211ull;
    if (r10_shadow_detail(R10_TONEMAP_PS)) program_driver_key ^= 0x5D;   /* its own binaries */
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenFramebuffers(1, &draw_fbo);
    glGenFramebuffers(1, &read_fbo);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (!ring_init(d)) return 0;
    null_fragment[0] = compile_null_fragment(0);
    if (clip_fragment_test && !(null_fragment[1] = compile_null_fragment(1))) return 0;
    present_vs = compile(GL_VERTEX_SHADER, present_vs_text, "present vertex shader");
    present_fs = compile(GL_FRAGMENT_SHADER, present_fs_text, "present fragment shader");
    present_program = present_vs && present_fs ? link_program(present_vs, present_fs, "present program", NULL) : 0;
    if (!present_program) return 0;
    present_rect_loc = glGetUniformLocation(present_program, "rect");
    present_curve_loc = glGetUniformLocation(present_program, "curve");
    uint64_t library = r10_shaderlib_key();
    if (profile && library && strlen(profile) < sizeof prune_job.profile) {
        snprintf(prune_job.cache, sizeof prune_job.cache, "%s", program_cache_dir);
        snprintf(prune_job.profile, sizeof prune_job.profile, "%s", profile);
        prune_job.driver = program_driver_key;
        prune_job.library = library;
        prune_job.binary_library = library ^ (nanclamp_keep ? 0x4e434c414d503100ull : 0x4e434c414d503101ull);
        prune_job.started = !pthread_create(&prune_job.thread, NULL, prune_worker, NULL);
    }
    warm_programs();
    return 1;
}

static void gles_shutdown(r10_device *d)
{
    (void)d;
    gt_stop();
    gl_warm_stop();
    if (prune_job.started) { pthread_join(prune_job.thread, NULL); prune_job.started = 0; }
    gl_journal_close();
    release_warm_programs();
    gl_current();
    release_game_programs();
    if (null_fragment[1]) {
        gl_current();
        glDeleteShader(null_fragment[1]);
        null_fragment[1] = 0;
    }
    free(clip_fragment_test);
    clip_fragment_test = NULL;
    free(ring_verify);
    ring_verify = NULL;
}

/* ------------------------------------------------------------------ resources */
static void texture_create(r10_resource *r, gl_res *g);
static void forget_fbos_of(GLuint tex);

/* 1 when the static vertex buffer got storage that stays mapped for reading. */
typedef struct { r10_resource *r; gl_res *g; const void *bytes; int ok; } mapped_args;
static void mapped_buffer(void *p)
{
    mapped_args *a = (mapped_args *)p;
    r10_resource *r = a->r;
    gl_res *g = a->g;            /* bound to GL_COPY_WRITE_BUFFER */
    for (int i = 0; i < 8 && glGetError(); ++i) {}
    caps.BufferStorage(GL_COPY_WRITE_BUFFER, r->desc.width, a->bytes,
                       GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT | GL_DYNAMIC_STORAGE_BIT_EXT);
    if (glGetError()) return;
    g->bytes = (const uint8_t *)glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, r->desc.width, GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT);
    if (!g->bytes) for (int i = 0; i < 8 && glGetError(); ++i) {}
    a->ok = 1;
}

static int gles_resource_create(r10_device *d, r10_resource *r, const uint32_t *init)
{
    (void)d;
    gl_current();
    gl_res *g = (gl_res *)calloc(1, sizeof *g);
    if (!g) return 0;
    r->be = g;
    if (r->desc.dim == R10_DIM_BUFFER) {
        int streamed = r->desc.usage == D3D10_USAGE_DYNAMIC || (r->desc.bind & D3D10_BIND_CONSTANT_BUFFER);
        if (r->desc.usage == D3D10_USAGE_STAGING) return 1;
        if ((r->desc.bind & D3D10_BIND_CONSTANT_BUFFER) && r->desc.usage != D3D10_USAGE_DYNAMIC) {
            g->data = (uint8_t *)calloc(1, r->desc.width);
            if (!g->data) return 0;
            if (init && init[0]) memcpy(g->data, GPTR(init[0]), r->desc.width);
        }
        if (streamed) return 1;   /* a dynamic buffer gets its GL buffer at its first static upload */
        glGenBuffers(1, &g->id);
        glBindBuffer(GL_COPY_WRITE_BUFFER, g->id);
        /* r10_scene_dirty.c reads the vertices of static buffers: a mapping that stays needs no wait for the GPU. */
        if (r10_scene_dirty_reads() && (r->desc.bind & D3D10_BIND_VERTEX_BUFFER) && r->desc.width && caps.buffer_storage && caps.BufferStorage) {
            mapped_args a = { r, g, init && init[0] ? GPTR(init[0]) : NULL, 0 };
            gt_call(mapped_buffer, &a);
            if (a.ok) return 1;
            glDeleteBuffers(1, &g->id);
            glGenBuffers(1, &g->id);
            glBindBuffer(GL_COPY_WRITE_BUFFER, g->id);
        }
        glBufferData(GL_COPY_WRITE_BUFFER, r->desc.width, init && init[0] ? GPTR(init[0]) : NULL, GL_STATIC_DRAW);
        return 1;
    }
    if (r->desc.usage == D3D10_USAGE_STAGING) return 1;
    texture_create(r, g);
    if (init) {
        for (uint32_t s = 0; s < r->subresources; ++s) {
            const uint32_t *sd = init + 3 * s;
            if (!sd[0]) continue;
            uint32_t w, h, dd;
            r10_subresource_size(r, s, &w, &h, &dd);
            upload_level(r, g, s, 0, 0, 0, w, h, dd, GPTR(sd[0]), sd[1], sd[2]);
        }
    }
    return 1;
}

static void target_zero(const r10_resource *r, const gl_res *g);
/* The GL texture of a resource for its current storage (gles_resource_create, gles_resource_store). */
static void texture_create(r10_resource *r, gl_res *g)
{
    const r10_format *f = r->fmt;
    g->target = tex_target(r);
    g->compressed = g->decoded = g->convert = g->converted = 0;
    g->base_level = 0;
    if (f->kind == R10_FMT_BC && r->converted) {
        /* The converted pack's blocks (r10_pack.c): COMPRESSED_[SRGB8_ALPHA8_]ASTC_4x4 or [S]RGBA8_ETC2_EAC. */
        int etc2 = !r->transcoded && r10_pack_family() == R10_PACK_ETC2;
        g->internal = etc2 ? (f->srgb ? 0x9279u : 0x9278u) : (f->srgb ? 0x93D0u : 0x93B0u);
        g->format = g->type = 0;
        g->compressed = g->converted = 1;
    } else if (f->kind == R10_FMT_BC && !format_usable(f)) {
        g->decoded = 1;
        g->internal = f->srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8; g->format = GL_RGBA; g->type = GL_UNSIGNED_BYTE;
        if (f->bc == 5 && f->dxgi != 84 && r10_transcode_on()) { g->decoded = 2; g->internal = GL_RG8; g->format = GL_RG; }
    } else if (!format_usable(f)) {
        /* 16-bit normalized formats without GL_EXT_texture_norm16: a float format of the same channels. */
        g->internal = f->bytes == 8 ? GL_RGBA16F : f->bytes == 4 ? GL_RG16F : GL_R16F;
        g->format = f->bytes == 8 ? GL_RGBA : f->bytes == 4 ? GL_RG : GL_RED;
        g->type = GL_HALF_FLOAT;
        g->convert = 1;
        R10_LOG("GLES: %s stored as half float", f->name);
    } else {
        g->internal = f->gl_internal; g->format = f->gl_format; g->type = f->gl_type;
        g->compressed = f->kind == R10_FMT_BC;
    }
    /* Marker r10-es-rgba16f: the HDR target is R11G11B10_FLOAT. Store those render targets as RGBA16F. */
    if (diag_rgba16f && f->gl_internal == GL_R11F_G11F_B10F && (r->desc.bind & D3D10_BIND_RENDER_TARGET)) {
        g->internal = GL_RGBA16F;
        g->format = GL_RGBA;
        g->type = GL_HALF_FLOAT;
        static int logged;
        if (!logged++) R10_LOG("GLES: R11G11B10_FLOAT render target stored as RGBA16F");
    }
    glGenTextures(1, &g->id);
    glBindTexture(g->target, g->id);
    GLsizei levels = (GLsizei)r->desc.mips;
    if (g->target == GL_TEXTURE_3D)
        glTexStorage3D(g->target, levels, g->internal, (GLsizei)r->desc.width, (GLsizei)r->desc.height, (GLsizei)r->desc.depth);
    else if (g->target == GL_TEXTURE_2D_ARRAY || g->target == GL_TEXTURE_CUBE_MAP_ARRAY)
        glTexStorage3D(g->target, levels, g->internal, (GLsizei)r->desc.width, (GLsizei)r->desc.height, (GLsizei)r->desc.layers);
    else
        glTexStorage2D(g->target, levels, g->internal, (GLsizei)r->desc.width, (GLsizei)r->desc.height);
    GLenum e = gt_storage_error(r->desc.width, r->desc.height, g->internal, (uint32_t)levels);
    if (e) { R10_LOG("GLES: texture storage %ux%u %s levels %d: error %04X", r->desc.width, r->desc.height, f->name, levels, e); }
    else target_zero(r, g);
    /* ASTC filters as RGBA16F unless told that 8 bits are enough (sRGB formats always are). */
    if (caps.astc_decode && g->internal == 0x93B0u) glTexParameteri(g->target, 0x8F69 /* TEXTURE_ASTC_DECODE_PRECISION_EXT */, GL_RGBA8);
    glTexParameteri(g->target, GL_TEXTURE_MAX_LEVEL, levels - 1);
    g->max_level = levels - 1;
    if (f->gl_r_to_a) {
        glTexParameteri(g->target, GL_TEXTURE_SWIZZLE_R, GL_ZERO); glTexParameteri(g->target, GL_TEXTURE_SWIZZLE_G, GL_ZERO);
        glTexParameteri(g->target, GL_TEXTURE_SWIZZLE_B, GL_ZERO); glTexParameteri(g->target, GL_TEXTURE_SWIZZLE_A, GL_RED);
    } else if (f->gl_alpha_one) glTexParameteri(g->target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
    if (f->kind == R10_FMT_DEPTH) glTexParameteri(g->target, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
}

/* A converted texture leaves the pack (r10_pack.c): a new GL texture for its storage. GL keeps the old one
 * for the commands already given; views take the new name where they are bound (bind_textures). */
static int gles_resource_store(r10_device *d, r10_resource *r)
{
    (void)d;
    gl_res *g = res_be(r);
    if (!g || r->desc.dim == R10_DIM_BUFFER || r->desc.usage == D3D10_USAGE_STAGING) return 0;
    gl_current();
    late_clears_of(r);
    depth_copy_used(r);
    late_clears_drop(r);
    depth_copy_gone(r);
    if (g->id) { forget_fbos_of(g->id); glDeleteTextures(1, &g->id); g->id = 0; }
    texture_create(r, g);
    return g->id != 0;
}

static void forget_fbos_of(GLuint tex)
{
    for (unsigned b = 0; b < FBO_BUCKETS; ++b)
        for (fbo_entry **p = &fbos[b]; *p;) {
            int uses = 0;
            for (int i = 0; i < 9; ++i) if ((GLuint)((*p)->key[i] >> 32) == tex && tex) uses = 1;
            if (uses) { fbo_entry *e = *p; *p = e->next; glDeleteFramebuffers(1, &e->fbo); free(e); }
            else p = &(*p)->next;
        }
}

/* Never-discarded dynamic VB/IB. The stream ring reserves a slice of the full buffer per version, and
 * these buffers are >= 8 MiB and rewritten every frame, so that reservation does not fit. Storage is a
 * persistently mapped buffer; NO_OVERWRITE copies the written span and does not sync: r10_gles_buffer_reuse()
 * looks for a span that draws in flight still read. */
#define DYN_SLOTS 6u
#define DYN_TURNS 3u                 /* the slots that WRITE_DISCARD takes in turn */
struct dyn_store {
    GLuint id[DYN_SLOTS];
    uint8_t *map[DYN_SLOTS];
    GLsync fence[DYN_SLOTS];
    uint32_t slot, bytes;
    int fallback;
    int rounds;                      /* r10_gles_buffer_reuse() has changed slots: they may be busy without a fence of their own */
    uint64_t used[DYN_SLOTS];        /* the last picture (frame + 1) whose draws read the slot */
    r10_spans written;               /* the bytes of the present round, r10_reuse.h */
};
static uint32_t dyn_live;
static uint64_t dyn_bytes;

enum { UP_DVB, UP_DIB, UP_CB, UP_SUB, UP_TEX, UP_BUF, UP_N };
static struct { uint64_t calls, req, full, sent, sub, gpu; } up_count[UP_N];
static __thread int up_from_sub;

int r10_gles_upload_legacy(void)
{
    static int legacy = -1;
    if (legacy < 0) {
        const char *e = getenv("BIOSHOCK_R10_UPLOAD");
        legacy = e && !strcmp(e, "legacy");
        R10_LOG("upload mode=%s", legacy ? "legacy" : "persist");
    }
    return legacy;
}

void r10_gles_upload_mark_subresource(int on) { up_from_sub = on ? 1 : 0; }

static int upload_kind(const r10_resource *r)
{
    if (up_from_sub) return UP_SUB;
    if (!r || r->desc.dim != R10_DIM_BUFFER) return UP_TEX;
    if (r->desc.bind & D3D10_BIND_CONSTANT_BUFFER) return UP_CB;
    if (r->desc.usage == D3D10_USAGE_DYNAMIC && (r->desc.bind & D3D10_BIND_INDEX_BUFFER) &&
        !(r->desc.bind & D3D10_BIND_VERTEX_BUFFER)) return UP_DIB;
    if (r->desc.usage == D3D10_USAGE_DYNAMIC && (r->desc.bind & D3D10_BIND_VERTEX_BUFFER)) return UP_DVB;
    return UP_BUF;
}

static int dynamic_geom(const r10_resource *r)
{
    return r && r->desc.dim == R10_DIM_BUFFER && r->desc.usage == D3D10_USAGE_DYNAMIC && r->desc.bind &&
        !(r->desc.bind & ~(uint32_t)(D3D10_BIND_VERTEX_BUFFER | D3D10_BIND_INDEX_BUFFER));
}

static void upload_add(r10_device *d, const r10_resource *r, uint64_t req, uint64_t sent, uint64_t sub, int gpu)
{
    int k = upload_kind(r);
    up_count[k].calls++;
    up_count[k].req += req;
    up_count[k].full += r && r->desc.dim == R10_DIM_BUFFER ? r->desc.width : req;
    up_count[k].sent += sent;
    up_count[k].sub += sub;
    if (gpu) up_count[k].gpu++;
    if (d && sent) d->stats.uploads_kb += (uint32_t)(sent >> 10);
}

void r10_gles_upload_tick(uint64_t now)
{
    static uint64_t last;
    if (!last) { last = now ? now : 1; return; }
    if (!now || now - last < 5000000000ull) return;
    double dt = (double)(now - last) / 1e9;
    last = now;
    static const char *names[UP_N] = { "dvb", "dib", "cb", "sub", "tex", "buf" };
    char line[768];
    int n = snprintf(line, sizeof line, "upload f=%llu %s %.1fs dyn=%u/%.1fMiB",
                     (unsigned long long)(r10_dev ? r10_dev->frame : 0),
                     r10_gles_upload_legacy() ? "legacy" : "persist", dt, dyn_live, (double)dyn_bytes / 1048576.0);
    int any = 0;
    for (int k = 0; k < UP_N && n > 0 && (size_t)n < sizeof line; ++k) {
        if (!up_count[k].calls) continue;
        any = 1;
        n += snprintf(line + n, sizeof line - (size_t)n,
                      " %s c=%llu req=%.2f full=%.2f sent=%.2f sub=%.2f gpu=%llu",
                      names[k], (unsigned long long)up_count[k].calls,
                      (double)up_count[k].req / 1048576.0, (double)up_count[k].full / 1048576.0,
                      (double)up_count[k].sent / 1048576.0, (double)up_count[k].sub / 1048576.0,
                      (unsigned long long)up_count[k].gpu);
    }
    if (!any && n > 0 && (size_t)n < sizeof line) n += snprintf(line + n, sizeof line - (size_t)n, " quiet");
    R10_LOG("%s", line);
    memset(up_count, 0, sizeof up_count);
}

static int dyn_alloc_run(struct dyn_store *s, uint32_t slot, const void *initial);
typedef struct { struct dyn_store *s; uint32_t slot; const void *initial; int ok; } dyn_args;
static void dyn_alloc_call(void *p) { dyn_args *a = (dyn_args *)p; a->ok = dyn_alloc_run(a->s, a->slot, a->initial); }
static int dyn_alloc(struct dyn_store *s, uint32_t slot, const void *initial)
{
    dyn_args a = { s, slot, initial, 0 };
    gt_call(dyn_alloc_call, &a);
    return a.ok;
}
static int dyn_alloc_run(struct dyn_store *s, uint32_t slot, const void *initial)
{
    glGenBuffers(1, &s->id[slot]);
    if (!s->id[slot]) return 0;
    glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[slot]);
    if (!s->fallback && caps.buffer_storage && caps.BufferStorage) {
        for (int i = 0; i < 8 && glGetError(); ++i) {}
        GLbitfield access = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        caps.BufferStorage(GL_COPY_WRITE_BUFFER, (GLsizeiptr)s->bytes, NULL, access);
        GLenum err = glGetError();
        void *map = err ? NULL : glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, (GLsizeiptr)s->bytes, access);
        if (map) {
            s->map[slot] = (uint8_t *)map;
            if (initial) memcpy(map, initial, s->bytes);
            return 1;
        }
        glDeleteBuffers(1, &s->id[slot]);
        s->id[slot] = 0;
        s->map[slot] = NULL;
        glGenBuffers(1, &s->id[slot]);
        if (!s->id[slot]) return 0;
        glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[slot]);
        s->fallback = 1;
        static int logged;
        if (!logged++) R10_LOG("upload persistent map unavailable; NO_OVERWRITE uses unsynchronized map");
    }
    glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)s->bytes, initial, GL_DYNAMIC_DRAW);
    s->map[slot] = NULL;
    return 1;
}

/* Bytes copied by glBufferSubData, if the unsynchronized map was refused. */
static uint32_t dyn_write(struct dyn_store *s, uint32_t slot, uint32_t offset, uint32_t bytes, const void *data)
{
    if (!s || !s->id[slot] || !bytes || !data || (uint64_t)offset + bytes > s->bytes) return 0;
    if (s->map[slot]) {
        memcpy(s->map[slot] + offset, data, bytes);
        return 0;
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[slot]);
    void *p = glMapBufferRange(GL_COPY_WRITE_BUFFER, (GLintptr)offset, (GLsizeiptr)bytes,
                               GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
    if (p) {
        memcpy(p, data, bytes);
        glUnmapBuffer(GL_COPY_WRITE_BUFFER);
        return 0;
    }
    glBufferSubData(GL_COPY_WRITE_BUFFER, (GLintptr)offset, (GLsizeiptr)bytes, data);
    return bytes;
}

/* BIOSHOCK_R10_GLES_LAZY (1; 0 = the whole buffer at once. PowerVR copied 5-21 GiB in 5 s without it; Adreno 735, the same hall: 60.8 -> 4.4 MiB a picture,
 * mean 36.7 -> 41.8 fps in 5 and 4 runs): a WRITE_DISCARD, or a NO_OVERWRITE Unmap that does not say what
 * it wrote, used to copy the whole 8 MiB stream buffer, 58 MB a picture in Fontaine's hall. The draws know what they read: after such an
 * Unmap they copy the pages of the shadow they need, each page once. */
#define FRESH_PAGE 4096u

static int gles_lazy(const r10_resource *r, const gl_res *g)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_GLES_LAZY", 1, 0, 1);
    return on && g && g->dyn && r->shadow && r->desc.width >= 65536 && !g->verify_data;
}

static int dyn_stale(const r10_resource *r, gl_res *g)
{
    size_t words = (r->desc.width / FRESH_PAGE + 64) / 64;
    if (!g->fresh && !(g->fresh = (uint64_t *)malloc(words * 8))) return 0;
    memset(g->fresh, 0, words * 8);
    g->stale = 1;
    return 1;
}

int r10_gles_buffer_defer(r10_device *d, r10_resource *r)
{
    if (d->be != &r10_gles_backend) return 0;
    gl_res *g = r && r->be ? (gl_res *)r->be : NULL;
    if (!gles_lazy(r, g) || !dyn_stale(r, g)) return 0;
    upload_add(d, r, r->desc.width, 0, 0, g->gpu_bound);
    return 1;
}

static void dyn_fresh(r10_resource *r, gl_res *g, uint32_t lo, uint32_t hi)
{
    if (hi > r->desc.width) hi = r->desc.width;
    if (lo >= hi) return;
    const uint8_t *src = (const uint8_t *)GPTR(r->shadow);
    uint32_t sent = 0;
    for (uint32_t p = lo / FRESH_PAGE, last = (hi - 1) / FRESH_PAGE; p <= last; ++p) {
        if (g->fresh[p >> 6] >> (p & 63) & 1) continue;
        uint32_t first = p;
        do { g->fresh[p >> 6] |= 1ull << (p & 63); ++p; } while (p <= last && !(g->fresh[p >> 6] >> (p & 63) & 1));
        uint32_t at = first * FRESH_PAGE, end = p * FRESH_PAGE;
        if (end > r->desc.width) end = r->desc.width;
        dyn_write(g->dyn, g->dyn->slot, at, end - at, src + at);
        sent += end - at;
    }
    if (!sent) return;
    int k = upload_kind(r);
    up_count[k].sent += sent;
    if (r10_dev) r10_dev->stats.uploads_kb += sent >> 10;
}

/* One fence a picture, from the first round of a NO_OVERWRITE buffer on: which pictures the GPU has finished. */
#define PICTURE_FENCES 8u
static struct {
    int on;
    unsigned in, out;
    GLsync sync[PICTURE_FENCES];
    uint64_t number[PICTURE_FENCES], done;       /* frame + 1 */
} pictures;
/* BIOSHOCK_R10_GLES_STREAM_SYNC: 0 = written in place without a look (pte70), 1 (default) = other storage while the GPU reads, 2 = only counted */
static struct { uint64_t maps, rounds, same, busy, waits, wait_ns, logged; } round_stats;

static int pictures_pop(uint64_t ns)
{
    if (pictures.in == pictures.out) return 0;
    unsigned at = pictures.out % PICTURE_FENCES;
    GLenum r = glClientWaitSync(pictures.sync[at], ns ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, ns);
    if (r == GL_TIMEOUT_EXPIRED && !ns) return 0;
    if (r == GL_TIMEOUT_EXPIRED || r == GL_WAIT_FAILED) glFinish();
    glDeleteSync(pictures.sync[at]);
    pictures.done = pictures.number[at];
    ++pictures.out;
    return 1;
}

/* Behind the last draw of a picture, before its swap: the fence cuts no render pass. */
static void pictures_end(const r10_device *d)
{
    if (!pictures.on) return;
    while (pictures_pop(0)) {}
    if (pictures.in - pictures.out == PICTURE_FENCES) pictures_pop(2000000000ull);
    unsigned at = pictures.in % PICTURE_FENCES;
    if (!(pictures.sync[at] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0))) return;
    pictures.number[at] = d->frame + 1;
    ++pictures.in;
}

/* Until the GPU is done with all draws of picture `number` so far. */
static void pictures_wait(r10_device *d, uint64_t number)
{
    uint64_t start = r10_now_ns();
    void_machine_lend_begin();
    while (pictures.done < number && pictures_pop(2000000000ull)) {}
    if (pictures.done < number) {                /* it is still being drawn, or it had no fence */
        GLsync now = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        GLenum r = now ? glClientWaitSync(now, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull) : GL_WAIT_FAILED;
        if (r == GL_TIMEOUT_EXPIRED || r == GL_WAIT_FAILED) glFinish();
        if (now) glDeleteSync(now);
    }
    void_machine_lend_end();
    ++round_stats.waits;
    round_stats.wait_ns += r10_now_ns() - start;
    d->stats.wait_us += (uint32_t)((r10_now_ns() - start) / 1000);
}

/* Pages of a written span that the draws need not copy again. */
static void dyn_written(const r10_resource *r, gl_res *g, uint32_t x, uint32_t w)
{
    if (!x && w == r->desc.width) { g->stale = 0; return; }
    uint32_t last = x + w == r->desc.width ? (r->desc.width + FRESH_PAGE - 1) / FRESH_PAGE : (x + w) / FRESH_PAGE;
    for (uint32_t p = (x + FRESH_PAGE - 1) / FRESH_PAGE; p < last; ++p) g->fresh[p >> 6] |= 1ull << (p & 63);
}

/* Storage that no draw in flight reads. The draws bring what they need of the shadow (dyn_fresh). */
static void dyn_next_round(r10_device *d, r10_resource *r, gl_res *g)
{
    struct dyn_store *s = g->dyn;
    if (s->fallback && s->map[s->slot]) pictures_wait(d, s->used[s->slot]);      /* the last storage that could be mapped */
    else if (s->fallback) {
        glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[s->slot]);
        glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)s->bytes, NULL, GL_DYNAMIC_DRAW);       /* the GPU keeps the old */
    } else {
        uint8_t exists[DYN_SLOTS];
        for (uint32_t i = 0; i < DYN_SLOTS; ++i) exists[i] = s->id[i] != 0;
        uint32_t next = r10_slot_pick(s->bytes > (4u << 20) ? 4u : DYN_SLOTS, s->slot, exists, s->used, pictures.done);
        if (!s->id[next]) {
            if (dyn_alloc(s, next, NULL)) dyn_bytes += s->bytes;
            else next = s->slot;                 /* no memory: wait and stay */
        }
        if (s->used[next] > pictures.done) pictures_wait(d, s->used[next]);
        s->slot = next;
        s->used[next] = 0;
        s->rounds = 1;
        g->id = s->id[next];
    }
    g->gpu_bound = 0;
    if (r->desc.width >= 65536 && !g->verify_data && dyn_stale(r, g)) return;
    g->stale = 0;
    dyn_write(s, s->slot, 0, s->bytes, GPTR(r->shadow));
}

void r10_gles_buffer_reuse(r10_device *d, r10_resource *r, uint32_t lo, uint32_t hi)
{
    static int mode = -1;
    if (mode < 0) {
        mode = r10_env_int("BIOSHOCK_R10_GLES_STREAM_SYNC", 1, 0, 2);
        R10_LOG("GLES: NO_OVERWRITE buffers, stream sync mode %d (0 off, 1 other storage while the GPU reads, 2 count only)", mode);
    }
    gl_res *g = mode && r->be ? (gl_res *)r->be : NULL;
    if (!g || !g->dyn || !r->shadow) return;
    struct dyn_store *s = g->dyn;
    ++round_stats.maps;
    if (!r10_spans_hit(&s->written, lo, hi)) { r10_spans_add(&s->written, lo, hi); return; }
    gl_current_preserve_bindings();
    pictures.on = 1;
    while (pictures_pop(0)) {}
    ++round_stats.rounds;
    s->written.count = 0;
    r10_spans_add(&s->written, lo, hi);
    if (s->used[s->slot] > pictures.done) {
        ++round_stats.busy;
        if (s->used[s->slot] == d->frame + 1) ++round_stats.same;
        if (mode == 1) dyn_next_round(d, r, g);
    }
    if (d->frame - round_stats.logged < 600) return;
    R10_LOG("GLES stream sync mode %d: %llu pictures, %llu maps, %llu rounds, %llu while the GPU still read the old bytes (%llu in the same picture), "
            "%llu waits %.1f ms, %.1f MiB of storage", mode, (unsigned long long)(d->frame - round_stats.logged), (unsigned long long)round_stats.maps,
            (unsigned long long)round_stats.rounds, (unsigned long long)round_stats.busy, (unsigned long long)round_stats.same,
            (unsigned long long)round_stats.waits, (double)round_stats.wait_ns / 1e6, (double)dyn_bytes / 1048576.0);
    memset(&round_stats, 0, sizeof round_stats);
    round_stats.logged = d->frame;
}

static void dyn_release(gl_res *g)
{
    struct dyn_store *s = g->dyn;
    if (!s) return;
    for (uint32_t i = 0; i < DYN_SLOTS; ++i) {
        if (!s->id[i]) continue;
        if (s->fence[i]) glDeleteSync(s->fence[i]);
        if (s->map[i]) {
            glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[i]);
            glUnmapBuffer(GL_COPY_WRITE_BUFFER);
        }
        glDeleteBuffers(1, &s->id[i]);
        if (dyn_bytes >= s->bytes) dyn_bytes -= s->bytes;
    }
    if (dyn_live) --dyn_live;
    free(s);
    g->dyn = NULL;
    g->id = 0;
}

static void dyn_rotate(gl_res *g, const void *shadow)
{
    struct dyn_store *s = g->dyn;
    if (!s) return;
    g->stale = 0;                /* the new storage takes the whole shadow */
    s->written.count = 0;
    if (s->fallback) {
        /* The GPU keeps the orphaned storage. The new store is not in a draw yet. */
        glBindBuffer(GL_COPY_WRITE_BUFFER, s->id[0]);
        glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)s->bytes, NULL, GL_DYNAMIC_DRAW);
        s->map[0] = NULL;
        s->slot = 0;
        g->id = s->id[0];
        g->gpu_bound = 0;
        if (shadow) dyn_write(s, 0, 0, s->bytes, shadow);
        return;
    }
    if (s->fence[s->slot]) glDeleteSync(s->fence[s->slot]);
    s->fence[s->slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    uint32_t next = (s->slot + 1) % DYN_TURNS;
    if (s->rounds && s->id[next] && s->used[next] > pictures.done && r10_dev) pictures_wait(r10_dev, s->used[next]);
    if (!s->id[next]) {
        if (!dyn_alloc(s, next, shadow)) {
            static int logged;
            if (!logged++) R10_LOG("upload discard backing alloc failed");
            /* No other storage: the old one is written again, so every draw that reads it has to end first. */
            glFinish();
            if (shadow) dyn_write(s, s->slot, 0, s->bytes, shadow);
            return;
        }
        dyn_bytes += s->bytes;
    } else {
        if (s->fence[next]) {
            GLenum wr = glClientWaitSync(s->fence[next], GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull);
            glDeleteSync(s->fence[next]);
            s->fence[next] = 0;
            if (wr == GL_TIMEOUT_EXPIRED || wr == GL_WAIT_FAILED) glFinish();
        }
        if (shadow) dyn_write(s, next, 0, s->bytes, shadow);
    }
    s->slot = next;
    s->used[next] = 0;
    g->id = s->id[s->slot];
    g->gpu_bound = 0;
}

int r10_gles_buffer_persist(const r10_resource *r)
{
    const gl_res *g = r && r->be ? (const gl_res *)r->be : NULL;
    return g && g->dyn != NULL;
}

void r10_gles_buffer_discard(r10_device *d, r10_resource *r)
{
    gl_res *g = r && r->be ? (gl_res *)r->be : NULL;
    if (!g || !g->dyn || r10_gles_upload_legacy()) return;
    gl_current_preserve_bindings();
    const void *shadow = r->shadow ? (const void *)GPTR(r->shadow) : NULL;
    int gpu = g->gpu_bound, lazy = gles_lazy(r, g);
    dyn_rotate(g, lazy ? NULL : shadow);
    if (lazy && !dyn_stale(r, g)) { dyn_write(g->dyn, g->dyn->slot, 0, r->desc.width, shadow); lazy = 0; }
    upload_add(d, r, r->desc.width, shadow && !lazy ? r->desc.width : 0, 0, gpu);
}

/* 1: the write landed in persistent storage or an unsynchronized map. 0: caller uses glBufferSubData. */
static int persist_update(r10_device *d, gl_res *g, r10_resource *r, uint32_t x, uint32_t w, const void *data)
{
    if (!r->desc.width || x > r->desc.width || w > r->desc.width - x) return 0;
    if (!g->dyn) {
        struct dyn_store *s = (struct dyn_store *)calloc(1, sizeof *s);
        if (!s) return 0;
        s->bytes = r->desc.width;
        s->fallback = !caps.buffer_storage || !caps.BufferStorage;
        const void *all = r->shadow ? (const void *)GPTR(r->shadow) : NULL;
        if (!dyn_alloc(s, 0, all)) { free(s); return 0; }
        g->dyn = s;
        g->id = s->id[0];
        ++dyn_live;
        dyn_bytes += s->bytes;
        uint64_t sent = all ? s->bytes : 0;
        uint64_t sub = 0;
        if (!all && data && w) sub = dyn_write(s, 0, x, w, data), sent = w;
        if (g->verify_data) {
            if (all) memcpy(g->verify_data, all, s->bytes);
            else if (data && w) memcpy(g->verify_data + x, data, w);
        }
        upload_add(d, r, w ? w : s->bytes, sent, sub, 0);
        static unsigned n;
        if (n < 4) {
            ++n;
            R10_LOG("upload buffer %u bytes map=%d fallback=%d", s->bytes, s->map[0] != NULL, s->fallback);
        }
        return 1;
    }
    int gpu = g->gpu_bound;
    g->gpu_bound = 0;
    uint32_t sub = (data && w) ? dyn_write(g->dyn, g->dyn->slot, x, w, data) : 0;
    if (g->stale && data && w) dyn_written(r, g, x, w);
    if (g->verify_data && data && w) memcpy(g->verify_data + x, data, w);
    upload_add(d, r, w, w, sub, gpu);
    return 1;
}

static void gles_resource_destroy(r10_device *d, r10_resource *r)
{
    (void)d;
    gl_res *g = res_be(r);
    if (!g) return;
    gl_current();
    if (r->desc.dim != R10_DIM_BUFFER) { late_clears_drop(r); depth_copy_gone(r); }
    if (r->desc.dim == R10_DIM_BUFFER) {
        if (g->dyn) dyn_release(g);
        else if (g->id) glDeleteBuffers(1, &g->id);
    }
    else if (g->id) { forget_fbos_of(g->id); glDeleteTextures(1, &g->id); }
    if (g->scaled) { forget_fbos_of(g->scaled); glDeleteTextures(1, &g->scaled); }
    free(g->data);
    free(g->verify_data);
    free(g->fresh);
    free(g);
    r->be = NULL;
}

static void legacy_buffer_update(r10_device *d, gl_res *g, r10_resource *r, uint32_t x, uint32_t w, const void *data)
{
    if (d->verify_stream && !g->verify_data && (!g->id || (!x && w == r->desc.width)) && r->desc.usage == D3D10_USAGE_DYNAMIC &&
        (r->desc.bind & (D3D10_BIND_VERTEX_BUFFER | D3D10_BIND_INDEX_BUFFER)))
        g->verify_data = calloc(1, r->desc.width);
    if (!g->id) {
        glGenBuffers(1, &g->id);
        glBindBuffer(GL_COPY_WRITE_BUFFER, g->id);
        const void *all = r->shadow ? GPTR(r->shadow) : NULL;
        glBufferData(GL_COPY_WRITE_BUFFER, r->desc.width, all ? all : g->verify_data, GL_STATIC_DRAW);
        if (all) {
            if (g->verify_data) memcpy(g->verify_data, all, r->desc.width);
            upload_add(d, r, w ? w : r->desc.width, r->desc.width, r->desc.width, g->gpu_bound);
            g->gpu_bound = 0;
            return;
        }
    }
    if (!g->id || !w || !data) return;
    glBindBuffer(GL_COPY_WRITE_BUFFER, g->id);
    glBufferSubData(GL_COPY_WRITE_BUFFER, x, w, data);
    g->bytes_after = gt.rec;
    if (g->verify_data) memcpy(g->verify_data + x, data, w);
    upload_add(d, r, w, w, w, g->gpu_bound);
    g->gpu_bound = 0;
}

static void gles_resource_update(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w,
                                 uint32_t h, uint32_t depth, const void *data, uint32_t row_pitch, uint32_t slice_pitch)
{
    gl_res *g = res_be(r);
    if (!g) return;
    if (r->desc.dim == R10_DIM_BUFFER) {
        if (g->data) {
            if (data && w) memcpy(g->data + x, data, w);
            ++g->cb_data_version;
            upload_add(d, r, w, w, 0, 0);
            return;
        }
        if (r->desc.bind & D3D10_BIND_CONSTANT_BUFFER) return;
        /* Only the scratch binding changes. The draw compares the actual backing name and offset
         * again, including after a stream rotation. Constant buffers above only touched CPU memory. */
        gl_current_preserve_bindings();
        if (d->verify_stream && !g->verify_data && dynamic_geom(r))
            g->verify_data = calloc(1, r->desc.width);
        if (dynamic_geom(r) && !r10_gles_upload_legacy() && persist_update(d, g, r, x, w, data)) return;
        legacy_buffer_update(d, g, r, x, w, data);
        return;
    }
    gl_current();
    late_clears_of(r);
    depth_copy_used(r);
    if (r->desc.usage == D3D10_USAGE_STAGING || !g->id || !w) return;
    uint64_t req = (uint64_t)(row_pitch ? row_pitch : 1) * (h ? h : 1) * (depth ? depth : 1);
    upload_add(d, r, req, req, 0, 0);
    upload_level(r, g, sub, x, y, z, w, h, depth, data, row_pitch, slice_pitch);
}

static GLuint fbo_for(const GLuint *colors, const int *levels, const int *layers, GLenum *targets, int count, GLuint depth,
                      int depth_level, int depth_layer, GLenum depth_target, int depth_stencil);

static int gles_resource_read(r10_device *d, r10_resource *r, uint32_t sub, void *out, uint32_t row_pitch, uint32_t slice_pitch)
{
    (void)d; (void)slice_pitch;
    /* Staging resources hold their bytes in the shadow already (copy() filled it). */
    (void)r; (void)sub; (void)out; (void)row_pitch;
    return 1;
}

/* Reads the w x h texels at x,y of a 2D subresource of a texture into memory in its Direct3D format. */
static int read_texture_box(r10_resource *src, uint32_t sub, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out,
                            uint32_t pitch)
{
    gl_res *g = res_be(src);
    if (!g || !g->id || g->compressed || g->decoded || src->fmt->kind == R10_FMT_DEPTH || !w || !h) return 0;
    uint32_t mip = sub % src->desc.mips, layer = sub / src->desc.mips;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    if (g->target == GL_TEXTURE_2D || g->target == GL_TEXTURE_CUBE_MAP)
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               g->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : GL_TEXTURE_2D, g->id, (GLint)mip);
    else
        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, g->id, (GLint)mip, (GLint)layer);
    uint32_t texel = src->fmt->gl_swizzle ? 4 : src->fmt->bytes;
    glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(pitch / texel));
    glReadPixels((GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, g->format, g->type, out);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    if (src->fmt->gl_swizzle == 1)
        for (uint32_t row = 0; row < h; ++row)
            for (uint32_t col = 0; col < w; ++col) { uint8_t *p = out + (size_t)row * pitch + 4 * col; uint8_t t = p[0]; p[0] = p[2]; p[2] = t; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    return 1;
}

/* BIOSHOCK_R10_GLES_BLIT: copies between colour textures of one format as a blit between two framebuffers, the same pixels.
 * 0 = glCopyImageSubData as before, 1 (default on a Mali) = copies of a part of a texture, 2 (default on a Mali-G51) = whole ones too: its
 * driver makes a whole copy a compute job of 9 ms (1170x540). A Mali-G51 (r18p0) answers
 * a glCopyImageSubData of a part with a stall (about 100 ms a picture in eglSwapBuffers); a render scale below 100 % makes every copy of
 * the scene such a part: 3.6 fps, with the blit 8.7 (Fontaine's hall, 75 %). */
static int copy_blit(void)
{
    static int mode = -1;
    if (mode < 0) mode = r10_env_int("BIOSHOCK_R10_GLES_BLIT", caps.mali_g51 ? 2 : caps.mali, 0, 2);
    return mode;
}

static int blit_texture(GLuint from, GLint from_level, GLint sx, GLint sy, GLuint to, GLint to_level, GLint x, GLint y, GLsizei w, GLsizei h, GLsizei dw, GLsizei dh, int whole, GLenum format)
{
    static GLuint fbo[2];
    static const GLenum color = GL_COLOR_ATTACHMENT0;
    GLint draw = 0, read = 0;
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (!fbo[0]) glGenFramebuffers(2, fbo);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, color, GL_TEXTURE_2D, from, from_level);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[1]);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, color, GL_TEXTURE_2D, to, to_level);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    if (whole) glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &color);
    glBlitFramebuffer(sx, sy, sx + w, sy + h, x, y, x + dw, y + dh, GL_COLOR_BUFFER_BIT,
                      dw == w && dh == h ? GL_NEAREST : GL_LINEAR);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    GLenum e = gt_hot_error(format);
    if (!e) return 1;
    static unsigned logged;
    if (logged++ < 8) R10_LOG("GLES: blit of %dx%d: error %04X, copied as before", (int)w, (int)h, e);
    return 0;
}

static void gles_copy(r10_device *d, r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, r10_resource *src,
                      uint32_t src_sub, const uint32_t *box)
{
    gl_current();
    gl_res *gs = res_be(src), *gd = res_be(dst);
    if (!gs || !gd) return;
    if (late_clear_count) { late_clears_of(src); late_clears_of(dst); }
    depth_copy_used(src);
    if (dst->desc.dim == R10_DIM_BUFFER) {
        uint32_t sx = box ? box[0] : 0, w = box ? box[3] - box[0] : src->desc.width;
        if (sx > src->desc.width || w > src->desc.width - sx || x > dst->desc.width || w > dst->desc.width - x) return;
        if (gs->stale) dyn_fresh(src, gs, sx, sx + w);
        const uint8_t *host = gs->data ? gs->data : src->shadow ? (const uint8_t *)GPTR(src->shadow) : src->host_copy;
        if (d->stream_fix && (dst->desc.bind & (D3D10_BIND_VERTEX_BUFFER | D3D10_BIND_INDEX_BUFFER)) &&
            (dst->desc.usage == D3D10_USAGE_DYNAMIC || dst->host_copy || dst->shadow)) {
            /* The range cache and future stream slices also consume this copy. */
            if (!w || (!dst->host_copy && !dst->shadow && !r10_resource_shadow(d, dst))) return;
            uint8_t *copy = dst->shadow ? (uint8_t *)GPTR(dst->shadow) : dst->host_copy;
            if (host) memmove(copy + x, host + sx, w);
            else {
                if (!gs->id) return;
                glBindBuffer(GL_COPY_READ_BUFFER, gs->id);
                const void *mapped = glMapBufferRange(GL_COPY_READ_BUFFER, sx, w, GL_MAP_READ_BIT);
                if (!mapped) return;
                memcpy(copy + x, mapped, w);
                glUnmapBuffer(GL_COPY_READ_BUFFER);
            }
            if (dst->host_copy && dst->host_copy != copy) memcpy(dst->host_copy + x, copy + x, w);
            if (!dst->discards || (gd && gd->dyn)) gles_resource_update(d, dst, 0, x, 0, 0, w, 1, 1, copy + x, w, w);
            ++dst->version;
            return;
        }
        if (gs->id && gd->id && !(d->stream_fix && src->discards)) {
            glBindBuffer(GL_COPY_READ_BUFFER, gs->id); glBindBuffer(GL_COPY_WRITE_BUFFER, gd->id);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, sx, x, w);
            gd->bytes_after = gt.rec;
            if (gd->verify_data && w) {
                const void *mapped = glMapBufferRange(GL_COPY_WRITE_BUFFER, x, w, GL_MAP_READ_BIT);
                if (mapped) { memcpy(gd->verify_data + x, mapped, w); glUnmapBuffer(GL_COPY_WRITE_BUFFER); }
                else { free(gd->verify_data); gd->verify_data = NULL; }
            }
        } else if (host) {
            if (dst->shadow) memcpy(GPTR(dst->shadow + x), host + sx, w);
            if (dst->host_copy) memcpy(dst->host_copy + x, host + sx, w);
            gles_resource_update(d, dst, 0, x, 0, 0, w, 1, 1, host + sx, w, w);
        }
        return;
    }
    uint32_t w, h, dd;
    r10_subresource_size(src, src_sub, &w, &h, &dd);
    uint32_t sx = 0, sy = 0, sz = 0;
    if (box) { sx = box[0]; sy = box[1]; sz = box[2]; w = box[3] - box[0]; h = box[4] - box[1]; dd = box[5] - box[2]; }
    if (dst->desc.usage == D3D10_USAGE_STAGING) {
        /* GPU -> CPU: the staging texture's shadow receives the texels (Map READ returns them), never more than
         * its level holds at x,y. */
        if (!dst->shadow && !r10_resource_shadow(d, dst)) return;
        if (src->desc.usage == D3D10_USAGE_STAGING && src->shadow) {
            uint32_t bytes = src->sub_slice[src_sub] < dst->sub_slice[dst_sub] ? src->sub_slice[src_sub] : dst->sub_slice[dst_sub];
            memcpy(GPTR(dst->shadow + dst->sub_offset[dst_sub]), GPTR(src->shadow + src->sub_offset[src_sub]), bytes);
            return;
        }
        uint32_t lw, lh, ld;
        r10_subresource_size(dst, dst_sub, &lw, &lh, &ld);
        if (x >= lw || y >= lh || dst->fmt->block != 1) return;
        if (w > lw - x) w = lw - x;
        if (h > lh - y) h = lh - y;
        uint8_t *at = (uint8_t *)GPTR(dst->shadow + dst->sub_offset[dst_sub]) + (size_t)y * dst->sub_pitch[dst_sub] + (size_t)x * dst->fmt->bytes;
        read_texture_box(src, src_sub, sx, sy, w, h, at, dst->sub_pitch[dst_sub]);
        return;
    }
    if (src->desc.usage == D3D10_USAGE_STAGING) {
        if (!src->shadow) return;
        const uint8_t *base = (const uint8_t *)GPTR(src->shadow + src->sub_offset[src_sub]);
        uint32_t pitch = src->sub_pitch[src_sub];
        const uint8_t *at = base + (size_t)(sy / src->fmt->block) * pitch + (size_t)(sx / src->fmt->block) * src->fmt->bytes;
        upload_level(dst, gd, dst_sub, x, y, z, w, h, dd, at, pitch, src->sub_slice[src_sub]);
        return;
    }
    if (!gs->id || !gd->id) return;
    uint32_t smip = src_sub % src->desc.mips, slayer = src_sub / src->desc.mips;
    uint32_t dmip = dst_sub % dst->desc.mips, dlayer = dst_sub / dst->desc.mips;
    if (src->desc.bind & D3D10_BIND_DEPTH_STENCIL && !box && !x && !y && !z && !src_sub && !dst_sub && src->desc.dim == R10_DIM_TEXTURE2D && dst->desc.dim == R10_DIM_TEXTURE2D &&
        src->desc.width == dst->desc.width && src->desc.height == dst->desc.height && src->desc.samples <= 1 && dst->desc.samples <= 1 && src->desc.mips == 1 && dst->desc.mips == 1 &&
        src->desc.layers == 1 && dst->desc.layers == 1 && gs->internal == gd->internal) { if (depth_copy_unread(d, dst, src, gd->id)) return; }
    else depth_copy_used(dst);
    GLenum st = gs->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP : gs->target;
    GLenum dt = gd->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP : gd->target;
    if (r10_copy_converts(src->fmt, dst->fmt) && st == GL_TEXTURE_2D && dt == GL_TEXTURE_2D && !gs->compressed && !gd->compressed) {
        static GLuint write_fbo;
        GLint bound = 0;
        GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        if (!write_fbo) glGenFramebuffers(1, &write_fbo);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gs->id, (GLint)smip);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, write_fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gd->id, (GLint)dmip);
        if (scissor) glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer((GLint)sx, (GLint)sy, (GLint)(sx + w), (GLint)(sy + h), (GLint)x, (GLint)y, (GLint)(x + w), (GLint)(y + h),
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)bound);
        GLenum blit_error = gt_hot_error(gd->internal | 0x10000u);
        if (!blit_error) return;
        static unsigned blit_logged;
        if (blit_logged++ < 8) R10_LOG("GLES: converting copy %s -> %s: error %04X", src->fmt->name, dst->fmt->name, blit_error);
        return;
    }
    if (copy_blit() && gs->id != gd->id && st == GL_TEXTURE_2D && dt == GL_TEXTURE_2D && gs->internal == gd->internal && !gs->compressed &&
        (src->desc.bind & D3D10_BIND_RENDER_TARGET) && gs->internal != GL_SRGB8_ALPHA8 && !src->fmt->is_int && src->fmt->block == 1) {
        uint32_t lw, lh, ld;
        r10_subresource_size(dst, dst_sub, &lw, &lh, &ld);
        int whole = !x && !y && w >= lw && h >= lh;
        if ((!whole || copy_blit() > 1) && blit_texture(gs->id, (GLint)smip, (GLint)sx, (GLint)sy, gd->id, (GLint)dmip, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, (GLsizei)w, (GLsizei)h, whole, gs->internal)) return;
    }
    glCopyImageSubData(gs->id, st, (GLint)smip, (GLint)sx, (GLint)sy, (GLint)(gs->target == GL_TEXTURE_3D ? sz : slayer),
                       gd->id, dt, (GLint)dmip, (GLint)x, (GLint)y, (GLint)(gd->target == GL_TEXTURE_3D ? z : dlayer),
                       (GLsizei)w, (GLsizei)h, (GLsizei)(gs->target == GL_TEXTURE_3D ? dd : 1));
    GLenum e = gt_hot_error(gs->internal | 0x20000u);
    if (e) {
        static unsigned logged;
        if (logged++ < 16) R10_LOG("GLES: copy %s -> %s %ux%u: error %04X", src->fmt->name, dst->fmt->name, w, h, e);
    }
}

static void gles_resolve(r10_device *d, r10_resource *dst, uint32_t dst_sub, r10_resource *src, uint32_t src_sub)
{
    gles_copy(d, dst, dst_sub, 0, 0, 0, src, src_sub, NULL);
}

static void gles_generate_mips(r10_device *d, r10_view *v)
{
    (void)d;
    gl_res *g = res_be(v->res);
    if (!g || !g->id || g->compressed) return;
    gl_current();
    late_clears_of(v->res);
    depth_copy_used(v->res);
    glBindTexture(g->target, g->id);
    glGenerateMipmap(g->target);
}

/* ------------------------------------------------------------------ views, samplers, shaders */
static int gles_view_create(r10_device *d, r10_view *v)
{
    (void)d;
    gl_view *gv = (gl_view *)calloc(1, sizeof *gv);
    if (!gv) return 0;
    gl_res *g = res_be(v->res);
    gv->tex = g ? g->id : 0;
    gv->target = g ? g->target : GL_TEXTURE_2D;
    gv->level = (int)v->first_mip;
    gv->layer = (int)v->first_layer;
    gv->layers = (int)v->layers;
    gv->base = (int)v->first_mip;
    gv->levels = (int)v->mips;
    gv->depth_stencil = v->fmt->stencil;
    if (g && v->res->is_backbuffer) { gv->next = g->views; g->views = gv; }
    v->be = gv;
    return 1;
}
static void gles_view_destroy(r10_device *d, r10_view *v)
{
    (void)d;
    if (v->res && v->res->is_backbuffer && v->res->be) {
        gl_view **link = &res_be(v->res)->views;
        while (*link && *link != v->be) link = &(*link)->next;
        if (*link) *link = (*link)->next;
    }
    free(v->be);
    v->be = NULL;
}

static GLenum gl_address(uint32_t a)
{
    switch (a) {
    case D3D10_TEXTURE_ADDRESS_MIRROR: return GL_MIRRORED_REPEAT;
    case D3D10_TEXTURE_ADDRESS_CLAMP: case D3D10_TEXTURE_ADDRESS_MIRROR_ONCE: return GL_CLAMP_TO_EDGE;
    case D3D10_TEXTURE_ADDRESS_BORDER: return GL_CLAMP_TO_BORDER;
    default: return GL_REPEAT;
    }
}
static GLenum gl_compare(uint32_t f)
{
    static const GLenum t[] = { GL_ALWAYS, GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    return f < 9 ? t[f] : GL_ALWAYS;
}

static int sampler_make(r10_state_object *s);
typedef struct { r10_state_object *s; int ok; } sampler_args;
static void sampler_run(void *p) { sampler_args *a = (sampler_args *)p; a->ok = sampler_make(a->s); }
static int gles_sampler_create(r10_device *d, r10_state_object *s)
{
    (void)d;
    gl_current();
    sampler_args a = { s, 0 };
    gt_call(sampler_run, &a);
    return a.ok;
}
static int sampler_make(r10_state_object *s)
{
    const r10_sampler_desc *sd = &s->d.sampler;
    gl_sampler *gs = (gl_sampler *)calloc(1, sizeof *gs);
    if (!gs) return 0;
    glGenSamplers(1, &gs->id);
    uint32_t max_anisotropy, f = r10_sampler_filter(sd, &max_anisotropy);
    int anisotropic = (f & 0x40) != 0, compare = (f & 0x80) != 0;
    int min_linear = (f & 0x10) != 0, mag_linear = (f & 0x04) != 0, mip_linear = (f & 0x01) != 0;
    if (anisotropic) min_linear = mag_linear = mip_linear = 1;
    glSamplerParameteri(gs->id, GL_TEXTURE_MIN_FILTER, min_linear ? (mip_linear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
                                                                  : (mip_linear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST));
    glSamplerParameteri(gs->id, GL_TEXTURE_MAG_FILTER, mag_linear ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(gs->id, GL_TEXTURE_WRAP_S, (GLint)gl_address(sd->address_u));
    glSamplerParameteri(gs->id, GL_TEXTURE_WRAP_T, (GLint)gl_address(sd->address_v));
    glSamplerParameteri(gs->id, GL_TEXTURE_WRAP_R, (GLint)gl_address(sd->address_w));
    glSamplerParameterf(gs->id, GL_TEXTURE_MIN_LOD, sd->min_lod);
    glSamplerParameterf(gs->id, GL_TEXTURE_MAX_LOD, sd->max_lod);
    glSamplerParameterfv(gs->id, GL_TEXTURE_BORDER_COLOR, sd->border);
    if (compare) {
        glSamplerParameteri(gs->id, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(gs->id, GL_TEXTURE_COMPARE_FUNC, (GLint)gl_compare(sd->comparison));
    }
    if (anisotropic && caps.anisotropic) {
        float a = (float)max_anisotropy;
        glSamplerParameterf(gs->id, GL_TEXTURE_MAX_ANISOTROPY_EXT, a < caps.max_anisotropy ? a : caps.max_anisotropy);
    }
    gs->compare = compare;
    gs->linear = min_linear || mag_linear || mip_linear;
    if (caps.srgb_decode) {
        glGenSamplers(1, &gs->raw);
        GLint v;
        static const GLenum params[] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R,
                                         GL_TEXTURE_COMPARE_MODE, GL_TEXTURE_COMPARE_FUNC };
        for (size_t i = 0; i < sizeof params / sizeof params[0]; ++i) { glGetSamplerParameteriv(gs->id, params[i], &v); glSamplerParameteri(gs->raw, params[i], v); }
        glSamplerParameterf(gs->raw, GL_TEXTURE_MIN_LOD, sd->min_lod);
        glSamplerParameterf(gs->raw, GL_TEXTURE_MAX_LOD, sd->max_lod);
        glSamplerParameterfv(gs->raw, GL_TEXTURE_BORDER_COLOR, sd->border);
        if (anisotropic && caps.anisotropic) { float a; glGetSamplerParameterfv(gs->id, GL_TEXTURE_MAX_ANISOTROPY_EXT, &a); glSamplerParameterf(gs->raw, GL_TEXTURE_MAX_ANISOTROPY_EXT, a); }
        glSamplerParameteri(gs->raw, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);
    }
    if (!compare && gs->linear) {
        glGenSamplers(1, &gs->nearest);
        glSamplerParameteri(gs->nearest, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glSamplerParameteri(gs->nearest, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glSamplerParameteri(gs->nearest, GL_TEXTURE_WRAP_S, (GLint)gl_address(sd->address_u));
        glSamplerParameteri(gs->nearest, GL_TEXTURE_WRAP_T, (GLint)gl_address(sd->address_v));
        glSamplerParameteri(gs->nearest, GL_TEXTURE_WRAP_R, (GLint)gl_address(sd->address_w));
        glSamplerParameterf(gs->nearest, GL_TEXTURE_MIN_LOD, sd->min_lod);
        glSamplerParameterf(gs->nearest, GL_TEXTURE_MAX_LOD, sd->max_lod);
        glSamplerParameterfv(gs->nearest, GL_TEXTURE_BORDER_COLOR, sd->border);
    }
    s->be = gs;
    return 1;
}
static void gles_sampler_destroy(r10_device *d, r10_state_object *s)
{
    (void)d;
    gl_sampler *gs = (gl_sampler *)s->be;
    if (gs) {
        gl_current();
        glDeleteSamplers(1, &gs->id);
        if (gs->raw) glDeleteSamplers(1, &gs->raw);
        if (gs->nearest) glDeleteSamplers(1, &gs->nearest);
        free(gs);
    }
    s->be = NULL;
}

/* Dynamic indexing can require a 64 KiB block even on a driver limited to 16 KiB. */
static int shader_texture_cb0(const r10_lib_shader *lib)
{
    return cb0_textures[lib->type] && lib->es_cb0_bytes > (uint32_t)caps.max_uniform_block;
}

static GLenum shader_texture_target(const r10_lib_shader *lib, int slot)
{
    const r10_lib_binding *bindings = r10_lib_at(lib->bindings);
    uint32_t binding = lib->type * 160u + 32u + (uint32_t)slot;
    for (uint32_t i = 0; slot >= 0 && i < lib->binding_count; ++i) {
        if (bindings[i].binding != binding) continue;
        switch (bindings[i].view_type) {
        case VK_IMAGE_VIEW_TYPE_CUBE: return GL_TEXTURE_CUBE_MAP;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: return GL_TEXTURE_CUBE_MAP_ARRAY;
        case VK_IMAGE_VIEW_TYPE_3D: return GL_TEXTURE_3D;
        case VK_IMAGE_VIEW_TYPE_1D_ARRAY: case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return GL_TEXTURE_2D_ARRAY;
        case VK_IMAGE_VIEW_TYPE_MAX_ENUM: return GL_TEXTURE_BUFFER;
        default: break;
        }
        break;
    }
    return GL_TEXTURE_2D;
}


static int emulate_program_clip(const r10_lib_shader *vs)
{
    return clip_fragment_test && (vs->flags & R10_LIB_CLIP_DISTANCE);
}

/* BIOSHOCK_R10_CLIP_LAZY (1, on an Adreno 0; 0 = every draw of a clip-writing vertex shader runs with the discard as before).
 * A driver without clip distances (every Mali on OpenGL ES) gets the clip plane as a discard in the pixel shader, half of all
 * draws of a level, the depth-only ones too: no early depth write, no hidden-pixel removal. The distance is always
 * dot(cb0[k], position); with the plane (0, 0, 0, w >= 0) no visible pixel has a negative one, and the ordinary program
 * draws the same picture. */
static int clip_lazy(void)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_CLIP_LAZY", !caps.adreno, 0, 1);
    return on;
}

/* The cb0 register of the clip plane, read from the vertex shader's text; -1: another form, always clipped. */
static int clip_register(const r10_lib_shader *lib)
{
    static int8_t *known;            /* 0: not read yet, -1, or the register */
    if (!known && !(known = (int8_t *)calloc(r10_shaderlib_count(), 1))) return -1;
    int8_t *k = &known[r10_shaderlib_index(lib)];
    if (*k) return *k;
    *k = -1;
    char *text = r10_shaderlib_glsl(lib), *cut = text ? strstr(text, "\n#if 0 // BS_CLIP") : NULL;
    if (cut) *cut = 0;
    char *write = text ? strstr(text, "gl_ClipDistance[0] = ") : NULL, out[24], plane[24], find[64];
    unsigned at = 0;
    if (write && !strstr(text, "gl_ClipDistance[1]") && sscanf(write, "gl_ClipDistance[0] = %20[a-z0-9];", out) == 1) {
        snprintf(find, sizeof find, "\n    %s = fma(", out);
        char *sum = strstr(text, find);
        if (sum && !strstr(sum + 1, find) && sscanf(sum + strlen(find), "%20[_0-9].w, ", plane) == 1) {
            snprintf(find, sizeof find, "vec4 %s = vec4(bs_c0(", plane);
            char *load = strstr(text, find);
            if (load && sscanf(load + strlen(find), "%u).x, ", &at) == 1 && at && at < 100) *k = (int8_t)at;
        }
    }
    free(text);
    if (*k < 0) R10_LOG("GLES: clip plane register of vs %016llx not found", (unsigned long long)lib->hash);
    return *k;
}

static int draw_clips(const r10_state *st, const r10_shader *vs)
{
    if (!vs->lib || !emulate_program_clip(vs->lib)) return 0;
    if (!clip_lazy()) return 1;
    int k = clip_register(vs->lib);
    r10_resource *cb = st->vs.cb[0];
    if (k < 0 || !cb || !cb->be || cb->desc.width < ((uint32_t)k + 1) * 16) return 1;
    const gl_res *g = (const gl_res *)cb->be;
    const uint8_t *data = g->data ? g->data : r10_buffer_shadow(cb);
    if (!data) return 1;
    float plane[4];
    memcpy(plane, data + k * 16, sizeof plane);
    return !(plane[0] == 0 && plane[1] == 0 && plane[2] == 0 && plane[3] >= 0);
}

/* W69 nanclamp text pass BEGIN: extracted verbatim by work/w69/test_nanclamp.py.
 * SPIRV-Cross NMin/NMax (NClamp is their composition) uses scalar ternaries or
 * vector boolean mix. Match the guards AND operands, keeping unrelated isnan
 * tests intact. The same pass also works inside spvN* helper function bodies. */
typedef struct nc_span { const char *b, *e; } nc_span;

static int nc_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int nc_ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

/* Comments and quoted preprocessor strings must not affect nesting or matching. */
static const char *nc_opaque(const char *p, const char *end)
{
    if (p == end) return p;
    if (*p == '"') {
        for (const char *q = p + 1; q < end; ++q) {
            if (*q == '\\' && q + 1 < end) ++q;
            else if (*q == '"') return q + 1;
        }
        return end;
    }
    if (end - p < 2 || *p != '/') return p;
    if (p[1] == '/') {
        const char *q = p + 2;
        while (q < end && *q != '\n') ++q;
        return q;
    }
    if (p[1] == '*') {
        const char *q = p + 2;
        while (end - q >= 2 && !(q[0] == '*' && q[1] == '/')) ++q;
        return end - q >= 2 ? q + 2 : end;
    }
    return p;
}

static const char *nc_skip(const char *p, const char *end)
{
    while (p < end && nc_space(*p)) ++p;
    return p;
}

/* Return the byte after a balanced group, never read beyond the source. */
static const char *nc_group(const char *p, const char *end)
{
    unsigned depth = 0;
    for (; p < end; ++p) {
        const char *q = nc_opaque(p, end);
        if (q != p) { p = q - 1; continue; }
        if (*p == '(' || *p == '[' || *p == '{') ++depth;
        else if (*p == ')' || *p == ']' || *p == '}') {
            if (!depth) return NULL;
            if (!--depth) return p + 1;
        }
    }
    return NULL;
}

static nc_span nc_trim(nc_span s)
{
    s.b = nc_skip(s.b, s.e);
    while (s.e > s.b && nc_space(s.e[-1])) --s.e;
    while (s.b < s.e && *s.b == '(' && nc_group(s.b, s.e) == s.e) {
        ++s.b; --s.e;
        s.b = nc_skip(s.b, s.e);
        while (s.e > s.b && nc_space(s.e[-1])) --s.e;
    }
    return s;
}

static int nc_equal(nc_span a, nc_span b)
{
    a = nc_trim(a); b = nc_trim(b);
    while (a.b < a.e && b.b < b.e) {
        /* Skip whitespace between tokens, not inside identifiers or numbers. */
        if (nc_space(*a.b) || nc_space(*b.b)) {
            a.b = nc_skip(a.b, a.e); b.b = nc_skip(b.b, b.e);
            continue;
        }
        if (*a.b++ != *b.b++) return 0;
    }
    return nc_skip(a.b, a.e) == a.e && nc_skip(b.b, b.e) == b.e;
}

static int nc_call(nc_span s, const char *name, nc_span *args, unsigned count)
{
    s = nc_trim(s);
    size_t n = strlen(name);
    if ((size_t)(s.e - s.b) < n || memcmp(s.b, name, n)) return 0;
    const char *p = nc_skip(s.b + n, s.e);
    if (p == s.e || *p != '(' || nc_group(p, s.e) != s.e) return 0;
    const char *start = ++p;
    unsigned depth = 0, at = 0;
    for (; p < s.e - 1; ++p) {
        const char *q = nc_opaque(p, s.e - 1);
        if (q != p) { p = q - 1; continue; }
        if (*p == '(' || *p == '[' || *p == '{') ++depth;
        else if (*p == ')' || *p == ']' || *p == '}') { if (!depth) return 0; --depth; }
        else if (*p == ',' && !depth) {
            if (at >= count) return 0;
            args[at++] = nc_trim((nc_span){start, p});
            start = p + 1;
        }
    }
    if (depth || at + 1 != count) return 0;
    args[at] = nc_trim((nc_span){start, p});
    for (unsigned i = 0; i < count; ++i) if (args[i].b == args[i].e) return 0;
    return 1;
}

static int nc_ternary(nc_span s, nc_span parts[3])
{
    s = nc_trim(s);
    const char *question = NULL;
    unsigned depth = 0, nested = 0;
    for (const char *p = s.b; p < s.e; ++p) {
        const char *q = nc_opaque(p, s.e);
        if (q != p) { p = q - 1; continue; }
        if (*p == '(' || *p == '[' || *p == '{') ++depth;
        else if (*p == ')' || *p == ']' || *p == '}') { if (!depth) return 0; --depth; }
        else if (!depth && *p == '?') {
            if (!question) question = p;
            else ++nested;
        } else if (!depth && *p == ':' && question) {
            if (nested) { --nested; continue; }
            parts[0] = nc_trim((nc_span){s.b, question});
            parts[1] = nc_trim((nc_span){question + 1, p});
            parts[2] = nc_trim((nc_span){p + 1, s.e});
            return 1;
        }
    }
    return 0;
}

/* Locate the scalar ternary's parenthesized false arm, without assuming that
 * operands are identifiers (swizzles, array indices and nested calls occur). */
static const char *nc_scalar_end(const char *p, const char *end)
{
    const char *q = nc_skip(p + 5, end);
    if (q == end || *q != '(' || !(q = nc_group(q, end))) return NULL;
    q = nc_skip(q, end);
    if (q == end || *q++ != '?') return NULL;
    unsigned nested = 0;
    for (; q < end; ++q) {
        const char *opaque = nc_opaque(q, end);
        if (opaque != q) { q = opaque - 1; continue; }
        if (*q == '(' || *q == '[' || *q == '{') {
            const char *group = nc_group(q, end);
            if (!group) return NULL;
            q = group - 1;
        } else if (*q == '?') ++nested;
        else if (*q == ':') {
            if (nested) { --nested; continue; }
            q = nc_skip(q + 1, end);
            return q < end && *q == '(' ? nc_group(q, end) : NULL;
        } else if (*q == ';') return NULL;
    }
    return NULL;
}

static int nc_match(nc_span s, int vector, nc_span *plain)
{
    nc_span a[3], b[3], x[1], y[1], op[2];
    if (vector) {
        if (!nc_call(s, "mix", a, 3) || !nc_call(a[0], "mix", b, 3) ||
            !nc_call(b[2], "isnan", x, 1) || !nc_call(a[2], "isnan", y, 1)) return -1;
        *plain = b[0];
    } else {
        if (!nc_ternary(s, a) || !nc_ternary(a[2], b) ||
            !nc_call(b[0], "isnan", x, 1) || !nc_call(a[0], "isnan", y, 1)) return -1;
        *plain = b[2];
    }
    /* Scalar: isnan(y) ? x : (isnan(x) ? y : op(x,y)).
     * Vector: mix(mix(op(x,y), y, isnan(x)), x, isnan(y)). */
    if (!nc_equal(a[1], x[0]) || !nc_equal(b[1], y[0])) return -1;
    int kind = nc_call(*plain, "min", op, 2) ? 0 : nc_call(*plain, "max", op, 2) ? 1 : -1;
    if (kind < 0 || !nc_equal(op[0], x[0]) || !nc_equal(op[1], y[0])) return -1;
    return kind + (vector ? 2 : 0);
}

static char *nanclamp_rewrite_source(const char *body, unsigned counts[4])
{
    char *text = strdup(body);
    if (!text) return NULL;
    char *end = text + strlen(text);
    for (char *p = text; p < end;) {
        const char *opaque = nc_opaque(p, end);
        if (opaque != p) { p = (char *)opaque; continue; }
        int vector = 0;
        const char *last = NULL;
        if (p == text || !nc_ident(p[-1])) {
            if (end - p >= 5 && !memcmp(p, "isnan", 5)) last = nc_scalar_end(p, end);
            else if (end - p >= 3 && !memcmp(p, "mix", 3)) {
                const char *q = nc_skip(p + 3, end);
                if (q < end && *q == '(') { last = nc_group(q, end); vector = 1; }
            }
        }
        nc_span plain;
        int kind = last ? nc_match((nc_span){p, last}, vector, &plain) : -1;
        if (kind < 0) { ++p; continue; }
        size_t length = (size_t)(plain.e - plain.b), removed = (size_t)(last - p) - length;
        memmove(p, plain.b, length);
        memmove(p + length, last, (size_t)(end - last) + 1);
        end -= removed;
        ++counts[kind];
        /* Rescan the replacement so composed NClamp and nested helpers are covered. */
    }
    return text;
}
/* W69 nanclamp text pass END */

/* BIOSHOCK_R10_FS_FAST: 1 = pixel shaders without "precise". The translation marks every sum and product, so the driver may neither
 * fuse nor reorder them; only the positions of the vertex shaders have to repeat bit by bit (depth EQUAL of the light passes).
 * + 2 = 16-bit floats everywhere, a wrong picture: the upper bound of what precision can give (QA). */
static int fs_fast(void)
{
    static int flags = -1;
    if (flags < 0) flags = r10_env_int("BIOSHOCK_R10_FS_FAST", 0, 0, 3);
    return flags;
}
static void fs_fast_rewrite(char *body)
{
    if (fs_fast() & 1) for (char *p = body; (p = strstr(p, "precise ")) != NULL; p += 8) memset(p, ' ', 8);
    if (fs_fast() & 2)       /* lowp is 16 bits on a Mali and has room in the text */
        for (char *p = body; (p = strstr(p, "highp ")) != NULL; p += 6)
            if (strncmp(p + 6, "int", 3) && strncmp(p + 6, "usampler", 8)) memcpy(p, "lowp  ", 6);
}

static GLuint compile_game_shader(const r10_lib_shader *lib, int clip)
{
    char *text = r10_shaderlib_glsl(lib);
    if (!text) return 0;
    if (r10_shadow_detail(lib->hash)) {   /* shaders/tonemap.frag, in the text of the library's program */
        static const char plain[] = "texture(bs_ps_t2_s2, r0.xyzx.xyz)", centred[] = "texture(bs_ps_t2_s2, r0.xyz * 0.9375 + 0.03125)";
        size_t grow = sizeof centred - sizeof plain, size = strlen(text) + 1;
        char *wide = (char *)realloc(text, size + 4 * grow);
        if (!wide) { free(text); return 0; }
        text = wide;
        unsigned places = 0;
        for (char *p = text; places < 4 && (p = strstr(p, plain)) != NULL; p += sizeof centred - 1, ++places) {
            memmove(p + sizeof centred - 1, p + sizeof plain - 1, strlen(p + sizeof plain - 1) + 1);
            memcpy(p, centred, sizeof centred - 1);
        }
        R10_LOG("shadow detail: tonemap text changed in %u places", places);
    }
    char *fallback = NULL;
    if (!lib->type || (lib->flags & R10_LIB_CLIP_DISTANCE))
        fallback = clip_stage_body(text, lib->type, NULL);
    const char *body = clip ? fallback : NULL;
    /* A PS with no interstage inputs can also use its ordinary body for fragment discard. */
    if (!body && (!clip || !lib->type)) {
        body = strchr(text, '\n');
        if (body) ++body;  /* the version is supplied below */
    }
    if (!body) { free(text); return 0; }
    if (!lib->type) fs_fast_rewrite((char *)body);
    char *rewritten = diag_rewrite_source(body, lib->type);
    if (rewritten) body = rewritten;
    unsigned nan_counts[4] = {0};
    char *nan_rewritten = nanclamp_keep ? NULL : nanclamp_rewrite_source(body, nan_counts);
    if (!nanclamp_keep && !nan_rewritten) { free(rewritten); free(text); return 0; }
    if (nan_rewritten) body = nan_rewritten;
    if (nanclamp_log)
        R10_LOG("GLES nanclamp %s %016llx clip=%d scalar_min=%u scalar_max=%u vector_min=%u vector_max=%u",
                lib->type ? "vs" : "ps", (unsigned long long)lib->hash, clip,
                nan_counts[0], nan_counts[1], nan_counts[2], nan_counts[3]);
    char defines[96];
    snprintf(defines, sizeof defines, "%s%s#define BS_CB0_UNIT %d\n",
             caps.clip_distance ? "#define BS_CLIP_DISTANCE\n" : "",
             shader_texture_cb0(lib) ? "#define BS_CB0_TEXTURE\n" : "", caps.max_units - 2 + lib->type);
    const char *sources[] = { "#version 320 es\n", defines, body, NULL, NULL, NULL, NULL };
    GLsizei count = 3;
    if (clip && !lib->type) {
        sources[2] = "#define main bs_unclipped_main\n";
        sources[3] = body;
        sources[4] = "\n#undef main\n";
        sources[5] = clip_fragment_test;
        sources[6] = "\nvoid main() { bs_clip_test(); bs_unclipped_main(); }\n";
        count = 7;
    }
    char what[64];
    snprintf(what, sizeof what, "%s %016llx", lib->type ? "vertex shader" : "pixel shader", (unsigned long long)lib->hash);
    uint64_t start = r10_now_ns();
    GLuint id = compile_sources(lib->type ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER, count, sources, what);
    if (!gl_warm_thread) {
        uint64_t elapsed = r10_now_ns() - start;
        ++foreground_compiles; foreground_compile_ns += elapsed;
        void_perf_add(VOID_PERF_SHADER_COMPILE, elapsed, 0);
    }
    free(nan_rewritten);
    free(rewritten);
    free(text);
    return id;
}

static int gles_shader_create(r10_device *d, r10_shader *s)
{
    (void)d;
    if (s->type > 1) return 0;
    gl_shader *gs = calloc(1, sizeof *gs + s->lib->combined_count * sizeof *gs->texture_targets);
    if (!gs) return 0;
    gs->texture_cb0 = shader_texture_cb0(s->lib);
    gs->uses_vertex_id = (s->lib->flags & R10_LIB_VERTEX_ID) != 0;
    const r10_lib_combined *combined = r10_lib_at(s->lib->combined);
    for (uint32_t i = 0; i < s->lib->combined_count; ++i)
        gs->texture_targets[i] = shader_texture_target(s->lib, combined[i].texture);
    if (s->lib->icb_size) {
        gl_current();
        glGenBuffers(1, &gs->icb);
        glBindBuffer(GL_UNIFORM_BUFFER, gs->icb);
        glBufferData(GL_UNIFORM_BUFFER, s->lib->icb_size, r10_lib_at(s->lib->icb), GL_STATIC_DRAW);
    }
    s->be = gs;
    return 1;
}

static void gles_shader_destroy(r10_device *d, r10_shader *s)
{
    (void)d;
    gl_shader *gs = (gl_shader *)s->be;
    if (!gs) return;
    if (gs->id[0] || gs->id[1] || gs->icb || gs->has_program) gl_current();
    if (gs->has_program)
        for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
            for (gl_program **p = &programs[b]; *p;) {
                if ((*p)->vs == s || (*p)->ps == s) { gl_program *e = *p; *p = e->next; retire_program(e); free(e); }
                else p = &(*p)->next;
            }
    for (unsigned i = 0; i < 2; ++i) if (gs->id[i]) glDeleteShader(gs->id[i]);
    if (gs->icb) {
        glDeleteBuffers(1, &gs->icb);
        /* Buffer deletion clears indexed bindings; a new shader can recycle its GL name. */
        draw_shadow_forget();
    }
    free(gs);
    s->be = NULL;
}

static int fs_fast(void);
static const char *program_cache_path(char path[1280], uint64_t vs, uint64_t ps, int clip)
{
    if (!program_cache_dir[0]) return NULL;
    uint64_t library = r10_shaderlib_key();
    /* W69 rewrite revision 1: neither mode may reuse pre-fix APK binaries.
     * Distinct keys also keep the kill switch independent of rewritten programs. */
    library ^= nanclamp_keep ? 0x4e434c414d503100ull : 0x4e434c414d503101ull;
    /* Give the discard variant a distinct build key without changing the driver key. Both
     * binaries then survive pruning across QA runs, and ordinary pairs share the same cache. */
    if (clip) library = ~library;
    library ^= (uint64_t)fs_fast() * 0x9e3779b97f4a7c15ull;   /* 0: the names of before */
    int n = snprintf(path, 1280,
        "%s/r10-es-%016llx-%016llx-%016llx-%016llx.bin", program_cache_dir,
        (unsigned long long)program_driver_key, (unsigned long long)library,
        (unsigned long long)vs, (unsigned long long)ps);
    return n > 0 && n < 1280 ? path : NULL;
}

/* A prepared program is handed off to the normal shader lifetime on its first draw. */
static struct warm_program { r10_warm_pair shader; GLuint id; int clip; } warmed[R10_WARM_MAX];
static uint32_t warmed_count;
static int record_warm_programs;

/* A bounded, library-keyed journal of actual GLES first uses. Render thread only. */
#define GL_JOURNAL_SLOTS (R10_WARM_MAX * 2u)
static r10_warm_pair gl_journal[R10_WARM_MAX];
static uint32_t gl_journal_slots[GL_JOURNAL_SLOTS], gl_journal_count, gl_journal_records;
static FILE *gl_journal_file;
static uint64_t gl_journal_flush_at;
static int gl_journal_dirty;
static pthread_mutex_t gl_journal_lock = PTHREAD_MUTEX_INITIALIZER;

/* Called on pause by the activity thread as well as periodically by the renderer. */
static void gl_journal_flush_locked(void)
{
    if (!gl_journal_file || !__atomic_load_n(&gl_journal_dirty, __ATOMIC_RELAXED)) return;
    if (fflush(gl_journal_file)) { fclose(gl_journal_file); gl_journal_file = NULL; }
    __atomic_store_n(&gl_journal_dirty, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&gl_journal_flush_at, r10_now_ns(), __ATOMIC_RELAXED);
}
void r10_gles_journal_pause(void)
{
    pthread_mutex_lock(&gl_journal_lock);
    gl_journal_flush_locked();
    pthread_mutex_unlock(&gl_journal_lock);
}

static unsigned gl_pair_hash(r10_warm_pair p)
{
    uint64_t x = p.vs ^ (p.ps + 0x9e3779b97f4a7c15ull + (p.vs << 6) + (p.vs >> 2));
    return (unsigned)(x ^ (x >> 32)) & (GL_JOURNAL_SLOTS - 1);
}

static int gl_pair_insert(r10_warm_pair pair, r10_warm_pair *pairs, uint32_t *count, uint32_t *slots)
{
    unsigned i = gl_pair_hash(pair);
    while (slots[i]) {
        r10_warm_pair old = pairs[slots[i] - 1];
        if (old.vs == pair.vs && old.ps == pair.ps) return 0;
        i = (i + 1) & (GL_JOURNAL_SLOTS - 1);
    }
    if (*count >= R10_WARM_MAX) return 0;
    pairs[*count] = pair;
    slots[i] = ++*count;
    return 1;
}

static int gl_pair_valid(r10_warm_pair p)
{
    return r10_shaderlib_by_hash(p.vs, 1) && (!p.ps || r10_shaderlib_by_hash(p.ps, 0));
}

static void gl_journal_open_locked(void)
{
    uint64_t key = r10_shaderlib_key();
    if (!key || !void_data_dir()) return;
    char path[1200];
    int n = snprintf(path, sizeof path, "%s/r10-es-recipes-v1-%016llx.raw", void_data_dir(), (unsigned long long)key);
    if (n < 0 || (size_t)n >= sizeof path) return;
    uint8_t header[16] = "BS2GLR1";
    memcpy(header + 8, &key, sizeof key);
    FILE *f = r10_journal_open(path, header, sizeof header, sizeof(r10_warm_pair), R10_WARM_MAX, &gl_journal_records);
    if (!f) { R10_LOG("GLES: local warmup journal unavailable: %s", path); return; }
    int good = !fseek(f, sizeof header, SEEK_SET);
    r10_warm_pair pair;
    for (uint32_t i = 0; good && i < gl_journal_records; ++i) {
        if (fread(&pair, sizeof pair, 1, f) != 1) { good = 0; break; }
        if (!gl_pair_valid(pair)) {
            long end = (long)(sizeof header + (size_t)i * sizeof pair);
            good = !fseek(f, end, SEEK_SET) && !ftruncate(fileno(f), end);
            R10_LOG("GLES: discarded %u corrupt journal tail records", gl_journal_records - i);
            gl_journal_records = i;
            break;
        }
        gl_pair_insert(pair, gl_journal, &gl_journal_count, gl_journal_slots);
    }
    if (!good || fseek(f, 0, SEEK_END)) {
        fclose(f); gl_journal_count = gl_journal_records = 0;
        memset(gl_journal_slots, 0, sizeof gl_journal_slots); return;
    }
    gl_journal_file = f;
}

static void gl_journal_open(void)
{
    pthread_mutex_lock(&gl_journal_lock);
    gl_journal_open_locked();
    pthread_mutex_unlock(&gl_journal_lock);
}

static void gl_journal_record_locked(r10_warm_pair pair)
{
    if (!gl_journal_file || gl_journal_records >= R10_WARM_MAX || !gl_pair_valid(pair) ||
        !gl_pair_insert(pair, gl_journal, &gl_journal_count, gl_journal_slots)) return;
    if (fwrite(&pair, sizeof pair, 1, gl_journal_file) != 1) {
        fclose(gl_journal_file);
        gl_journal_file = NULL;
    } else { ++gl_journal_records; __atomic_store_n(&gl_journal_dirty, 1, __ATOMIC_RELAXED); }
}

static void gl_journal_record(r10_warm_pair pair)
{
    pthread_mutex_lock(&gl_journal_lock);
    gl_journal_record_locked(pair);
    pthread_mutex_unlock(&gl_journal_lock);
}

static void gl_journal_close(void)
{
    pthread_mutex_lock(&gl_journal_lock);
    if (gl_journal_file) fclose(gl_journal_file);
    gl_journal_file = NULL;
    __atomic_store_n(&gl_journal_dirty, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&gl_journal_flush_at, 0, __ATOMIC_RELAXED);
    gl_journal_count = gl_journal_records = 0;
    memset(gl_journal_slots, 0, sizeof gl_journal_slots);
    pthread_mutex_unlock(&gl_journal_lock);
}

static void release_warm_programs(void)
{
    if (!warmed_count) return;
    gl_current();
    while (warmed_count) glDeleteProgram(warmed[--warmed_count].id);
}

static GLuint take_warm_program(uint64_t vs, uint64_t ps, int clip)
{
    for (uint32_t i = 0; i < warmed_count; ++i) {
        if (warmed[i].shader.vs == vs && warmed[i].shader.ps == ps && warmed[i].clip == clip) {
            GLuint id = warmed[i].id;
            warmed[i] = warmed[--warmed_count];
            return id;
        }
    }
    return 0;
}

static GLuint warm_shader(const r10_lib_shader *lib, GLuint *stages, int clip, unsigned *compiled)
{
    GLuint *id = &stages[2 * r10_shaderlib_index(lib) + clip];
    if (!*id && (*id = compile_game_shader(lib, clip))) ++*compiled;
    return *id;
}

/* Background program binaries. The pairs of the recorded sessions (bs_warmup.bin: every level at both ends of the
 * graphics options) that have no binary in the profile's ShaderCache yet are compiled and linked by a worker with
 * its own context (not in the game's share group: only the saved binaries cross over) on the little cores at low
 * priority, and saved as program binaries;
 * a program the game needs later loads its binary (a few ms) instead of a first-sight compile and link on the
 * render thread (Mali-G52: 13 ms per shader, ~100 ms per link, seconds at a level start). Programs of the first
 * pairs whose binaries exist are still created at startup as before. BIOSHOCK_R10_WARM_THREADS=0 keeps the old
 * startup compile (4 s at most, QA); BIOSHOCK_R10_DEBUG bit 29 turns warming off. */
static struct {
    r10_warm_pair *pairs;
    uint32_t count;
    int stop;
    pthread_t thread;
    int started;
} gl_warm;

static uint32_t gl_warm_done, gl_warm_total;
static int gl_warm_running;

static int gles_warm_progress(uint32_t *done, uint32_t *total)
{
    int running = __atomic_load_n(&gl_warm_running, __ATOMIC_ACQUIRE);
    *total = __atomic_load_n(&gl_warm_total, __ATOMIC_RELAXED);
    *done = __atomic_load_n(&gl_warm_done, __ATOMIC_RELAXED);
    return running && *done < *total;
}

static void *gl_warm_worker(void *arg)
{
    (void)arg;
    gl_warm_thread = 1;
    r10_background_thread_setup();
    uint64_t start = r10_now_ns();
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2, EGL_NONE };
    const EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    EGLContext context = eglCreateContext(egl_display, egl_config, EGL_NO_CONTEXT, ctx);
    EGLSurface surface = context != EGL_NO_CONTEXT ? eglCreatePbufferSurface(egl_display, egl_config, pb) : EGL_NO_SURFACE;
    if (surface == EGL_NO_SURFACE || !eglMakeCurrent(egl_display, surface, surface, context)) {
        R10_LOG("GLES: background program worker has no context (%04X)", (unsigned)eglGetError());
        if (surface != EGL_NO_SURFACE) eglDestroySurface(egl_display, surface);
        if (context != EGL_NO_CONTEXT) eglDestroyContext(egl_display, context);
        free(gl_warm.pairs);
        gl_warm.pairs = NULL;
        __atomic_store_n(&gl_warm_running, 0, __ATOMIC_RELEASE);
        return NULL;
    }
    uint32_t stage_count = 2 * r10_shaderlib_count(), live = 0, made = 0, present = 0, failed = 0, i = 0;
    GLuint *stages = calloc(stage_count, sizeof *stages);
    GLuint null_fs[] = { compile_null_fragment(0), clip_fragment_test ? compile_null_fragment(1) : 0 };
    for (; stages && i < gl_warm.count && !__atomic_load_n(&gl_warm.stop, __ATOMIC_ACQUIRE);
            ++i, __atomic_add_fetch(&gl_warm_done, 1, __ATOMIC_RELAXED)) {
        r10_warm_pair pair = gl_warm.pairs[i];
        char path[1280];
        const r10_lib_shader *vs = r10_shaderlib_by_hash(pair.vs, 1), *ps = r10_shaderlib_by_hash(pair.ps, 0);
        if (!vs || (pair.ps && !ps)) continue;
        int clip = !clip_lazy() && emulate_program_clip(vs);
        const char *cache = program_cache_path(path, pair.vs, pair.ps, clip);
        if (!cache) break;
        if (!access(cache, F_OK)) { ++present; continue; }
        if (live >= 256) {   /* compiled stages keep driver memory: start the reuse cache over */
            for (uint32_t k = 0; k < stage_count; ++k) if (stages[k]) { glDeleteShader(stages[k]); stages[k] = 0; }
            live = 0;
        }
        GLuint v = warm_shader(vs, stages, clip, &live);
        GLuint f = ps ? warm_shader(ps, stages, clip, &live) : null_fs[clip];
        GLuint id = v && f ? link_program(v, f, "background program", cache) : 0;
        if (id) { save_program_binary(id, cache); glDeleteProgram(id); ++made; }
        else ++failed;
    }
    for (uint32_t k = 0; stages && k < stage_count; ++k) if (stages[k]) glDeleteShader(stages[k]);
    for (unsigned k = 0; k < 2; ++k) if (null_fs[k]) glDeleteShader(null_fs[k]);
    free(stages);
    glFinish();
    eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(egl_display, surface);
    eglDestroyContext(egl_display, context);
    R10_LOG("GLES: warmup finished %u/%u, %u cached, %u failed, %.1f ms, 1 thread%s",
            made, gl_warm.count, present, failed, (r10_now_ns() - start) / 1e6, i < gl_warm.count ? " (stopped)" : "");
    free(gl_warm.pairs);
    gl_warm.pairs = NULL;
    __atomic_store_n(&gl_warm_running, 0, __ATOMIC_RELEASE);
    return NULL;
}

/* Shutdown: the worker ends after the program it is making. */
static void gl_warm_stop(void)
{
    if (!gl_warm.started) return;
    __atomic_store_n(&gl_warm_running, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gl_warm.stop, 1, __ATOMIC_RELEASE);
    pthread_join(gl_warm.thread, NULL);
    gl_warm.started = 0;
}

static void warm_programs(void)
{
    r10_warmup seed;
    int debug = r10_env_int("BIOSHOCK_R10_DEBUG", 0, 0, INT32_MAX);
    record_warm_programs = (debug & R10_DEBUG_RECORD_WARMUP) != 0;
    gl_journal_open();
    int have_seed = r10_shaderlib_warmup(&seed);
    const char *env = getenv("BIOSHOCK_R10_WARM_THREADS");
    int background = !record_warm_programs && !(debug & R10_DEBUG_NO_WARMUP) && !(env && *env == '0') && program_cache_dir[0];
    /* Only this immutable copy crosses to the worker. Foreground misses link normally. */
    uint32_t total = (have_seed ? seed.pair_count : 0) + gl_journal_count;
    gl_warm.count = 0;
    uint32_t *slots = background && total ? calloc(GL_JOURNAL_SLOTS, sizeof *slots) : NULL;
    if (slots) gl_warm.pairs = malloc((size_t)R10_WARM_MAX * sizeof *gl_warm.pairs);
    if (gl_warm.pairs) {
        for (uint32_t i = 0; i < total; ++i) {
            r10_warm_pair pair;
            if (have_seed && i < seed.pair_count) memcpy(&pair, seed.pairs + i * sizeof pair, sizeof pair);
            else pair = gl_journal[i - (have_seed ? seed.pair_count : 0)];
            if (gl_pair_valid(pair)) gl_pair_insert(pair, gl_warm.pairs, &gl_warm.count, slots);
        }
    }
    free(slots);
    R10_LOG("GLES: warmup seed/local %u, accepted %u, dropped/duplicate %u", total, gl_warm.count, total - gl_warm.count);
    if (gl_warm.count) {
        __atomic_store_n(&gl_warm.stop, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gl_warm_done, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&gl_warm_total, gl_warm.count, __ATOMIC_RELAXED);
        __atomic_store_n(&gl_warm_running, 1, __ATOMIC_RELEASE);
        gl_warm.started = !pthread_create(&gl_warm.thread, NULL, gl_warm_worker, NULL);
        if (!gl_warm.started) {
            __atomic_store_n(&gl_warm_running, 0, __ATOMIC_RELEASE);
            free(gl_warm.pairs); gl_warm.pairs = NULL;
        }
    } else {
        free(gl_warm.pairs);
        gl_warm.pairs = NULL;
    }
    r10_shaderlib_warmup_release();
}

/* The parts of a program build that call GL, one struct for all: they run on the worker when there is one. */
typedef struct { const r10_lib_shader *vs, *ps; int clip; const char *cache, *what; GLuint vert, frag, id; uint64_t ns; } build_args;
static void build_shader(void *p) { build_args *a = (build_args *)p; a->id = compile_game_shader(a->vs, a->clip); }
static void build_load(void *p)
{
    build_args *a = (build_args *)p;
    uint64_t start = r10_now_ns();
    a->id = load_program_binary(a->cache);
    a->ns = r10_now_ns() - start;
    if (a->id && a->vs && !binary_bindings_ok(a->id, a->vs, a->ps, a->cache)) a->id = 0;
}
static void build_link(void *p)
{
    build_args *a = (build_args *)p;
    uint64_t start = r10_now_ns();
    a->id = link_program(a->vert, a->frag, a->what, a->cache);
    a->ns = r10_now_ns() - start;
    if (a->id && a->cache) save_program_binary(a->id, a->cache);
}

static GLuint shader_id(const r10_shader *s, gl_shader *gs, int clip)
{
    if (!gs->id[clip] && !gs->compile_failed[clip]) {
        build_args a = { .vs = s->lib, .clip = clip };
        gt_call(build_shader, &a);
        gs->id[clip] = a.id;
        gs->compile_failed[clip] = !gs->id[clip];
    }
    return gs->id[clip];
}

static gl_program *program_for(r10_shader *vs, r10_shader *ps, int clip)
{
    unsigned b = (unsigned)((((uintptr_t)vs >> 4) * 31u) ^ ((uintptr_t)ps >> 4)) % PROGRAM_BUCKETS;
    for (gl_program *p = programs[b]; p; p = p->next) if (p->vs == vs && p->ps == ps && p->clip == clip) return p;
    gl_shader *v = (gl_shader *)vs->be, *f = ps ? (gl_shader *)ps->be : NULL;
    if (!v || (ps && !f)) return NULL;
    gl_program *p = (gl_program *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->vs = vs; p->ps = ps; p->clip = clip;
    p->vs_hash = vs->hash; p->ps_hash = ps ? ps->hash : 0;
    v->has_program = 1;
    if (f) f->has_program = 1;
    p->id = find_active_program(p->vs_hash, p->ps_hash, clip);
    if (!p->id) p->id = take_retired_program(p->vs_hash, p->ps_hash, clip);
    if (!p->id) p->id = take_warm_program(p->vs_hash, p->ps_hash, clip);
    if (!p->id) {
        char path[1280];
        const char *cache = program_cache_path(path, vs->hash, ps ? ps->hash : 0, clip);
        if (cache) {
            uint64_t start = r10_now_ns();
            void_machine_lend_begin();
            build_args a = { .vs = !ps || ps->lib ? vs->lib : NULL, .ps = ps ? ps->lib : NULL, .cache = cache };
            gt_call(build_load, &a);
            p->id = a.id;
            uint64_t load_ns = a.ns;
            binary_maybe_summary();
            void_machine_lend_end();
            if (p->id) {
                uint64_t elapsed = r10_now_ns() - start;
                ++foreground_binaries; foreground_binary_ns += elapsed;
                foreground_binary_load_ns += load_ns;
                void_perf_add(VOID_PERF_PROGRAM_CACHE, elapsed, 0);
            }
        }
        if (!p->id) {
            GLuint vert = shader_id(vs, v, clip), frag = f ? shader_id(ps, f, clip) : null_fragment[clip];
            if (vert && frag) {
                char what[96];
                snprintf(what, sizeof what, "program %016llx + %016llx", (unsigned long long)vs->hash, (unsigned long long)(ps ? ps->hash : 0));
                uint64_t start = r10_now_ns();
                void_machine_lend_begin();
                build_args a = { .vert = vert, .frag = frag, .what = what, .cache = cache };
                gt_call(build_link, &a);
                p->id = a.id;
                foreground_link_call_ns += a.ns;
                void_machine_lend_end();
                uint64_t elapsed = r10_now_ns() - start;
                ++foreground_links; foreground_link_ns += elapsed;
                void_perf_add(VOID_PERF_PROGRAM_LINK, elapsed, 0);
            }
        }
        if (r10_dev) ++r10_dev->stats.pipelines;
    }
    if (p->id) gl_journal_record((r10_warm_pair){p->vs_hash, p->ps_hash});
    if ((record_warm_programs || program_audit) && r10_dev && p->id)
        R10_LOG("GLES first use frame %llu: vs %016llx ps %016llx; compile %llu/%.3f ms; link %llu/%.3f ms; cached-program %llu/%.3f ms; link-call %.3f ms; binary-load %.3f ms; reused %llu",
                (unsigned long long)r10_dev->frame, (unsigned long long)vs->hash, (unsigned long long)(ps ? ps->hash : 0),
                (unsigned long long)foreground_compiles, foreground_compile_ns / 1e6,
                (unsigned long long)foreground_links, foreground_link_ns / 1e6,
                (unsigned long long)foreground_binaries, foreground_binary_ns / 1e6,
                foreground_link_call_ns / 1e6, foreground_binary_load_ns / 1e6,
                (unsigned long long)(active_program_hits + retired_program_hits));
    p->next = programs[b];
    programs[b] = p;
    return p;
}

/* ------------------------------------------------------------------ framebuffers */
static GLuint fbo_for(const GLuint *colors, const int *levels, const int *layers, GLenum *targets, int count, GLuint depth,
                      int depth_level, int depth_layer, GLenum depth_target, int depth_stencil)
{
    uint64_t key[9] = { 0 };
    for (int i = 0; i < count; ++i)
        key[i] = (uint64_t)colors[i] << 32 | (uint64_t)(uint32_t)levels[i] << 16 | (uint64_t)(uint32_t)(layers[i] & 0xFFFF);
    key[8] = (uint64_t)depth << 32 | (uint64_t)(uint32_t)depth_level << 16 | (uint64_t)(uint32_t)(depth_layer & 0xFFFF);
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 9; ++i) { h ^= key[i]; h *= 1099511628211ull; }
    unsigned b = (unsigned)(h % FBO_BUCKETS);
    for (fbo_entry *e = fbos[b]; e; e = e->next) if (!memcmp(e->key, key, sizeof key)) return e->fbo;
    fbo_entry *e = (fbo_entry *)calloc(1, sizeof *e);
    if (!e) r10_renderer_failed(r10_renderer_has_presented(), "out of memory allocating a GLES framebuffer");
    memcpy(e->key, key, sizeof key);
    glGenFramebuffers(1, &e->fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, e->fbo);
    GLenum bufs[8];
    for (int i = 0; i < 8; ++i) bufs[i] = GL_NONE;
    for (int i = 0; i < count; ++i) {
        if (!colors[i]) continue;
        if (targets[i] == GL_TEXTURE_2D || targets[i] == GL_TEXTURE_CUBE_MAP)
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i,
                                   targets[i] == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layers[i] : GL_TEXTURE_2D,
                                   colors[i], levels[i]);
        else glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, colors[i], levels[i], layers[i]);
        bufs[i] = GL_COLOR_ATTACHMENT0 + i;
    }
    if (depth) {
        GLenum point = depth_stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        if (depth_target == GL_TEXTURE_2D || depth_target == GL_TEXTURE_CUBE_MAP)
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, point,
                                   depth_target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + depth_layer : GL_TEXTURE_2D,
                                   depth, depth_level);
        else glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, point, depth, depth_level, depth_layer);
    }
    glDrawBuffers(count ? count : 1, bufs);
    if (gt.on) { uint32_t *v = (uint32_t *)gt_push(gt_x_fbo_check, 8); v[0] = (uint32_t)count; v[1] = depth; }
    else {
        GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) R10_LOG("GLES: framebuffer incomplete %04X (%d colors, depth %u)", status, count, depth);
    }
    e->next = fbos[b];
    fbos[b] = e;
    return e->fbo;
}

static GLuint view_fbo(r10_view **rtv, uint32_t count, r10_view *dsv)
{
    GLuint colors[8]; int levels[8], layers[8]; GLenum targets[8];
    for (uint32_t i = 0; i < count; ++i) {
        gl_view *v = rtv[i] ? (gl_view *)rtv[i]->be : NULL;
        colors[i] = v ? v->tex : 0; levels[i] = v ? v->level : 0; layers[i] = v ? v->layer : 0;
        targets[i] = v ? v->target : GL_TEXTURE_2D;
    }
    gl_view *dv = dsv ? (gl_view *)dsv->be : NULL;
    return fbo_for(colors, levels, layers, targets, (int)count, dv ? dv->tex : 0, dv ? dv->level : 0, dv ? dv->layer : 0,
                   dv ? dv->target : GL_TEXTURE_2D, dv ? dv->depth_stencil : 0);
}

/* ------------------------------------------------------------------ clears that wait for their pass
 * BIOSHOCK_R10_GLES_CLEAR, 1 (default on Mali): Direct3D clears each target by itself. A framebuffer for every clear is a render pass for every
 * clear, and the pass that draws then loads what was just cleared back into the tiles: on a Mali-G51 a full-screen quad for the colour and one for
 * depth and stencil. A clear waits instead until its target is bound with others for a draw and happens there, before the first draw.
 * A colour target that is bound alone while a depth buffer of its size waits, or right behind a pass that had both, keeps the depth buffer beside it
 * (depth and stencil test stay off): the passes with and without it are one. Whoever reads, copies or writes a waiting target in another way
 * lets it be cleared first. 0 = every clear at once in a framebuffer of its own, as before. */
typedef struct { r10_resource *res; gl_view view; uint32_t flags; float color[4], depth; uint8_t stencil; } late_clear;   /* flags 0: a colour target */
static late_clear late_clears[4];
static gl_view beside;                       /* the depth buffer bound beside a colour target that Direct3D bound alone; tex 0: none */
static gl_view last_color, last_depth;       /* the targets of the last pass that had one of each */
static uint32_t clears_joined, clears_alone;
static GLuint bound_fbo = 0xFFFFFFFFu;

static int late_clears_on(void)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_GLES_CLEAR", caps.mali, 0, 1);
    return on;
}

static int same_level(const gl_view *a, const gl_view *b) { return a->tex == b->tex && a->level == b->level && a->layer == b->layer; }

/* The framebuffer is bound, the scissor test off. */
static void clear_attached(const late_clear *c, GLint index)
{
    if (!c->flags) {
        glColorMaski((GLuint)index, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearBufferfv(GL_COLOR, index, c->color);
        return;
    }
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    if ((c->flags & D3D10_CLEAR_DEPTH) && (c->flags & D3D10_CLEAR_STENCIL) && c->view.depth_stencil) glClearBufferfi(GL_DEPTH_STENCIL, 0, c->depth, c->stencil);
    else if (c->flags & D3D10_CLEAR_DEPTH) glClearBufferfv(GL_DEPTH, 0, &c->depth);
    else if ((c->flags & D3D10_CLEAR_STENCIL) && c->view.depth_stencil) { GLint s = c->stencil; glClearBufferiv(GL_STENCIL, 0, &s); }
}

static void clear_prepare(void);
/* Entry `i` in a framebuffer of its own. */
static void late_clear_now(uint32_t i)
{
    late_clear c = late_clears[i];
    late_clears[i] = late_clears[--late_clear_count];
    int none = 0;
    GLenum target = c.view.target;
    GLuint fbo = c.flags ? fbo_for(NULL, NULL, NULL, NULL, 0, c.view.tex, c.view.level, c.view.layer, target, c.view.depth_stencil)
                         : fbo_for(&c.view.tex, &c.view.level, &c.view.layer, &target, 1, 0, none, none, GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    bound_fbo = 0xFFFFFFFFu;
    clear_prepare();
    clear_attached(&c, 0);
    ++clears_alone;
    r10_dev->st.dirty |= R10_DIRTY_TARGETS | R10_DIRTY_SCISSOR | R10_DIRTY_VIEWPORT;
}
static void late_clears_now(void) { while (late_clear_count) late_clear_now(late_clear_count - 1); }
static void late_clears_of(const r10_resource *r)
{
    for (uint32_t i = late_clear_count; i-- > 0;) if (late_clears[i].res == r) late_clear_now(i);
}
/* The texture goes. */
static void late_clears_drop(const r10_resource *r)
{
    if (beside.tex) bound_fbo = 0xFFFFFFFFu;     /* the bound framebuffer may hold it: the next draw binds one without */
    beside.tex = last_depth.tex = 0;
    for (uint32_t i = late_clear_count; i-- > 0;) if (late_clears[i].res == r) late_clears[i] = late_clears[--late_clear_count];
}

/* 1: the clear waits. */
static int late_clear_add(const r10_view *v, uint32_t flags, const float *color, float depth, uint8_t stencil)
{
    const gl_view *gv = (const gl_view *)v->be;
    if (!late_clears_on() || !gv || !gv->tex || gv->target != GL_TEXTURE_2D || (!flags && v->fmt->is_int)) return 0;
    late_clear *c = NULL;
    for (uint32_t i = 0; i < late_clear_count; ++i) if (same_level(&late_clears[i].view, gv)) c = &late_clears[i];
    if (!c) {
        if (late_clear_count == 4) late_clears_now();
        c = &late_clears[late_clear_count++];
        *c = (late_clear){ .res = v->res, .view = *gv };
    }
    if (!flags) memcpy(c->color, color, sizeof c->color);
    if (flags & D3D10_CLEAR_DEPTH) c->depth = depth;
    if (flags & D3D10_CLEAR_STENCIL) c->stencil = stencil;
    c->flags |= flags;
    return 1;
}

/* Direct3D bound these targets: the depth buffer to bind with them, or NULL. */
static const gl_view *depth_beside(const r10_state *st)
{
    const r10_view *color = st->rtv_count == 1 ? st->rtv[0] : NULL;
    const gl_view *cv = color ? (const gl_view *)color->be : NULL;
    if (st->dsv || !cv || cv->target != GL_TEXTURE_2D) {
        const gl_view *dv = st->dsv ? (const gl_view *)st->dsv->be : NULL;
        beside.tex = last_depth.tex = 0;
        if (cv && cv->target == GL_TEXTURE_2D && dv && dv->target == GL_TEXTURE_2D) { last_color = *cv; last_depth = *dv; }
        return NULL;
    }
    if (last_depth.tex && same_level(&last_color, cv)) { beside = last_depth; return &beside; }
    beside.tex = last_depth.tex = 0;
    for (uint32_t i = 0; i < late_clear_count; ++i) {
        const late_clear *c = &late_clears[i];
        if (!c->flags || c->view.level || cv->level || c->res->desc.width != color->res->desc.width || c->res->desc.height != color->res->desc.height ||
            c->res->desc.samples > 1 || color->res->desc.samples > 1) continue;
        beside = last_depth = c->view;
        last_color = *cv;
        return &beside;
    }
    return NULL;
}

/* The draw's targets are bound. */
static void late_clears_bound(r10_device *d, const gl_view *depth)
{
    for (uint32_t i = late_clear_count; i-- > 0;) {
        const late_clear *c = &late_clears[i];
        GLint index = -1;
        if (c->flags) { if (depth && same_level(depth, &c->view)) index = 0; }
        else for (uint32_t k = 0; k < d->st.rtv_count && index < 0; ++k) {
            const gl_view *v = d->st.rtv[k] ? (const gl_view *)d->st.rtv[k]->be : NULL;
            if (v && same_level(v, &c->view)) index = (GLint)k;
        }
        if (index < 0) continue;
        clear_prepare();
        clear_attached(c, index);
        ++clears_joined;
        late_clears[i] = late_clears[--late_clear_count];
    }
}

/* Before the targets of a draw are bound: does it sample one that waits for its clear, or the depth buffer that stands beside? */
static void late_clears_sampled(r10_device *d)
{
    for (int s = 0; s < 2; ++s) {
        const r10_stage_state *stage = s ? &d->st.ps : &d->st.vs;
        const r10_shader *sh = stage->shader;
        if (!sh || !sh->lib) continue;
        const r10_lib_combined *c = (const r10_lib_combined *)r10_lib_at(sh->lib->combined);
        for (uint32_t i = 0; i < sh->lib->combined_count; ++i) {
            const r10_view *v = c[i].texture >= 0 ? stage->srv[c[i].texture] : NULL;
            if (!v || v->res->desc.dim == R10_DIM_BUFFER) continue;
            late_clears_of(v->res);
            const gl_res *g = res_be(v->res);
            if (last_depth.tex && g && g->id == last_depth.tex) {
                if (beside.tex) bound_fbo = 0xFFFFFFFFu;
                beside.tex = last_depth.tex = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ copies of the depth buffer that nobody reads
 * BIOSHOCK_R10_GLES_DEPTH_COPY, 1 (default on a Mali-G51): the game copies the whole depth buffer four times a picture for shaders that read depth
 * (shadows, soft particles, water), at fixed places whether something reads the copy before the next one replaces it or not. In Fontaine's hall one
 * of the four is read. Every copy ends the pass in its middle: tiles out, two full-screen quads for the copy, tiles back in.
 * The n-th copy of a picture is left out when nobody read the n-th copy in the last 30 pictures. If somebody does read one that was left out, it is
 * made at that moment, from the depth buffer as it is then, and the n-th copy is made again in every picture until 600 pictures in a row did not need
 * it: the loss is one picture in which that reader may see the depth of later draws. 0 = every copy, as before. */
#define DEPTH_COPIES 8u
static struct {
    r10_resource *src, *dst;
    uint64_t src_id, dst_id, frame;
    uint32_t number, last;                   /* copies in this picture; the number of the last one */
    int read, owed;                          /* the last one: somebody read it; it was left out */
    uint32_t unread[DEPTH_COPIES], enough[DEPTH_COPIES];
    uint32_t made, left_out, late;
} depth_copy;
/* depth_copy_watch: the copy's texture until the first read of it */

static void depth_copy_verdict(void)
{
    uint32_t n = depth_copy.last;
    if (n < DEPTH_COPIES) depth_copy.unread[n] = depth_copy.read ? 0 : depth_copy.unread[n] + 1;
    depth_copy.last = DEPTH_COPIES;
}

/* 1: this copy is left out. */
static int depth_copy_unread(r10_device *d, r10_resource *dst, r10_resource *src, GLuint tex)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_GLES_DEPTH_COPY", caps.mali_g51, 0, 1);
    if (!on) return 0;
    if (depth_copy.src != src || depth_copy.dst != dst || depth_copy.src_id != src->obj.id || depth_copy.dst_id != dst->obj.id) {
        memset(&depth_copy, 0, sizeof depth_copy);
        depth_copy.src = src; depth_copy.dst = dst; depth_copy.src_id = src->obj.id; depth_copy.dst_id = dst->obj.id;
        depth_copy.last = DEPTH_COPIES;
        for (uint32_t i = 0; i < DEPTH_COPIES; ++i) depth_copy.enough[i] = 30;
    }
    depth_copy_verdict();
    if (depth_copy.frame != d->frame) { depth_copy.frame = d->frame; depth_copy.number = 0; }
    uint32_t n = depth_copy.number++;
    depth_copy.last = n;
    depth_copy.read = 0;
    depth_copy.owed = n < DEPTH_COPIES && depth_copy.unread[n] >= depth_copy.enough[n];
    depth_copy_watch = tex;
    if (depth_copy.owed) ++depth_copy.left_out; else ++depth_copy.made;
    return depth_copy.owed;
}

/* Somebody reads the copy's texture. */
static void depth_copy_read(void)
{
    depth_copy_watch = 0;
    depth_copy.read = 1;
    if (!depth_copy.owed) return;
    depth_copy.owed = 0;
    const gl_res *from = res_be(depth_copy.src), *to = res_be(depth_copy.dst);
    if (from && to && from->id && to->id)
        glCopyImageSubData(from->id, GL_TEXTURE_2D, 0, 0, 0, 0, to->id, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)depth_copy.src->desc.width, (GLsizei)depth_copy.src->desc.height, 1);
    if (depth_copy.last < DEPTH_COPIES) depth_copy.enough[depth_copy.last] = 600;
    if (++depth_copy.late <= 16) R10_LOG("GLES: depth copy %u of the picture was left out and is read after all: made now", depth_copy.last);
}
static void depth_copy_used(const r10_resource *r) { if (depth_copy_watch && r == depth_copy.dst) depth_copy_read(); }
static void depth_copy_gone(const r10_resource *r) { if (r == depth_copy.src || r == depth_copy.dst) { depth_copy.src = depth_copy.dst = NULL; depth_copy_watch = 0; } }

/* Every 600 pictures. */
static void pass_stats(void)
{
    if (clears_joined || clears_alone || depth_copy.left_out)
        R10_LOG("GLES passes: clears %u in the pass that draws, %u alone; depth copies %u made, %u left out, %u of them made later", clears_joined, clears_alone,
                depth_copy.made, depth_copy.left_out, depth_copy.late);
    clears_joined = clears_alone = depth_copy.made = depth_copy.left_out = 0;
}

/* ------------------------------------------------------------------ draw state */
static GLenum gl_blend(uint32_t b)
{
    switch (b) {
    case D3D10_BLEND_ZERO: return GL_ZERO;
    case D3D10_BLEND_ONE: return GL_ONE;
    case D3D10_BLEND_SRC_COLOR: return GL_SRC_COLOR;
    case D3D10_BLEND_INV_SRC_COLOR: return GL_ONE_MINUS_SRC_COLOR;
    case D3D10_BLEND_SRC_ALPHA: return GL_SRC_ALPHA;
    case D3D10_BLEND_INV_SRC_ALPHA: return GL_ONE_MINUS_SRC_ALPHA;
    case D3D10_BLEND_DEST_ALPHA: return GL_DST_ALPHA;
    case D3D10_BLEND_INV_DEST_ALPHA: return GL_ONE_MINUS_DST_ALPHA;
    case D3D10_BLEND_DEST_COLOR: return GL_DST_COLOR;
    case D3D10_BLEND_INV_DEST_COLOR: return GL_ONE_MINUS_DST_COLOR;
    case D3D10_BLEND_SRC_ALPHA_SAT: return GL_SRC_ALPHA_SATURATE;
    case D3D10_BLEND_BLEND_FACTOR: return GL_CONSTANT_COLOR;
    case D3D10_BLEND_INV_BLEND_FACTOR: return GL_ONE_MINUS_CONSTANT_COLOR;
    default: return GL_ONE;
    }
}
static GLenum gl_blend_alpha(uint32_t b)
{
    if (b == D3D10_BLEND_SRC_COLOR) return GL_SRC_ALPHA;
    if (b == D3D10_BLEND_INV_SRC_COLOR) return GL_ONE_MINUS_SRC_ALPHA;
    if (b == D3D10_BLEND_DEST_COLOR) return GL_DST_ALPHA;
    if (b == D3D10_BLEND_INV_DEST_COLOR) return GL_ONE_MINUS_DST_ALPHA;
    if (b == D3D10_BLEND_BLEND_FACTOR) return GL_CONSTANT_ALPHA;
    if (b == D3D10_BLEND_INV_BLEND_FACTOR) return GL_ONE_MINUS_CONSTANT_ALPHA;
    return gl_blend(b);
}
static GLenum gl_blend_op(uint32_t op)
{
    switch (op) {
    case D3D10_BLEND_OP_SUBTRACT: return GL_FUNC_SUBTRACT;
    case D3D10_BLEND_OP_REV_SUBTRACT: return GL_FUNC_REVERSE_SUBTRACT;
    case D3D10_BLEND_OP_MIN: return GL_MIN;
    case D3D10_BLEND_OP_MAX: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}
static GLenum gl_stencil_op(uint32_t op)
{
    static const GLenum t[] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return op < 9 ? t[op] : GL_KEEP;
}

static const r10_blend_desc default_blend = { 0, { 0 }, D3D10_BLEND_ONE, D3D10_BLEND_ZERO, D3D10_BLEND_OP_ADD, D3D10_BLEND_ONE,
                                              D3D10_BLEND_ZERO, D3D10_BLEND_OP_ADD, { 15, 15, 15, 15, 15, 15, 15, 15 } };
static const r10_depth_desc default_depth = { 1, 1, D3D10_COMPARISON_LESS, 0, 0xFF, 0xFF, { 0, 0 },
                                              { 1, 1, 1, D3D10_COMPARISON_ALWAYS }, { 1, 1, 1, D3D10_COMPARISON_ALWAYS } };
static const r10_raster_desc default_raster = { D3D10_FILL_SOLID, D3D10_CULL_BACK, 0, 0, 0, 0, 1, 0, 0, 0 };

static struct {
    r10_state_object *blend, *depth, *raster;
    uint32_t stencil_ref;
    int valid;
} applied;

/* BIOSHOCK_R10_NOWRITE (1 on a Mali, 0 elsewhere): the engine draws the boxes of its occlusion queries (74 a picture in Fontaine's
 * hall) with the blend 0 x source + 1 x target. The same without a colour write: the GPU needs no pixel shader and no tile read. */
static int blend_keeps_target(const r10_device *d, const r10_blend_desc *b, int i, uint8_t *mask)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_NOWRITE", caps.mali, 0, 1);
    if (!on || !b->enable[i] || b->src != D3D10_BLEND_ZERO || b->dst != D3D10_BLEND_ONE || b->op != D3D10_BLEND_OP_ADD ||
        b->op_alpha != D3D10_BLEND_OP_ADD) return 0;
    int keeps = b->src_alpha == D3D10_BLEND_ZERO && b->dst_alpha == D3D10_BLEND_ONE, replaces = b->src_alpha == D3D10_BLEND_ONE && b->dst_alpha == D3D10_BLEND_ZERO;
    const r10_view *v = (uint32_t)i < d->st.rtv_count ? d->st.rtv[i] : NULL;
    if (!v || v->fmt->dxgi == 26 /* R11G11B10_FLOAT has no alpha */ || keeps) *mask = 0;
    else if (replaces) *mask &= 8;       /* the boxes write alpha only */
    else return 0;
    return 1;
}

static void apply_blend_state(r10_device *d)
{
    r10_state *st = &d->st;
    if (!applied.valid || applied.blend != st->blend || (st->dirty & R10_DIRTY_BLEND)) {
        const r10_blend_desc *b = st->blend ? &st->blend->d.blend : &default_blend;
        /* fbo_for maps holes to GL_NONE. gles_draw invalidates applied on every target
         * change, so a newly attached slot always gets its masks and blend parameters. */
        for (int i = 0; (uint32_t)i < st->rtv_count && i < caps.max_draw_buffers; ++i) {
            if (!st->rtv[i]) continue;
            uint8_t m = b->mask[i];
            int keeps = blend_keeps_target(d, b, i, &m);
            if (b->enable[i] && !keeps) {
                glEnablei(GL_BLEND, (GLuint)i);
                glBlendFuncSeparatei((GLuint)i, gl_blend(b->src), gl_blend(b->dst), gl_blend_alpha(b->src_alpha), gl_blend_alpha(b->dst_alpha));
                glBlendEquationSeparatei((GLuint)i, gl_blend_op(b->op), gl_blend_op(b->op_alpha));
            } else glDisablei(GL_BLEND, (GLuint)i);
            glColorMaski((GLuint)i, (m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0);
        }
        if (b->alpha_to_coverage) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        applied.blend = st->blend;
    }
    if (!applied.valid || (st->dirty & R10_DIRTY_BLEND_FACTOR))
        glBlendColor(st->blend_factor[0], st->blend_factor[1], st->blend_factor[2], st->blend_factor[3]);
}

static void apply_fixed_state(r10_device *d)
{
    r10_state *st = &d->st;
    apply_blend_state(d);
    if (!applied.valid || applied.depth != st->depth || applied.stencil_ref != st->stencil_ref) {
        const r10_depth_desc *z = st->depth ? &st->depth->d.depth : &default_depth;
        int has_depth = st->dsv != NULL;
        if (z->depth_enable && has_depth) {
            GLenum func = gl_compare(z->depth_func);
            if (diag_lequal && z->depth_func == D3D10_COMPARISON_EQUAL)
                func = gl_compare(D3D10_COMPARISON_LESS_EQUAL);
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(func);
        } else glDisable(GL_DEPTH_TEST);
        glDepthMask(z->depth_write_mask && has_depth ? GL_TRUE : GL_FALSE);
        if (z->stencil_enable && has_depth && st->dsv->fmt->stencil) {
            glEnable(GL_STENCIL_TEST);
            /* Direct3D's front faces are OpenGL's back faces' opposite only through glFrontFace (below). */
            glStencilFuncSeparate(GL_FRONT, gl_compare(z->front.func), (GLint)st->stencil_ref, z->stencil_read_mask);
            glStencilFuncSeparate(GL_BACK, gl_compare(z->back.func), (GLint)st->stencil_ref, z->stencil_read_mask);
            glStencilOpSeparate(GL_FRONT, gl_stencil_op(z->front.fail), gl_stencil_op(z->front.depth_fail), gl_stencil_op(z->front.pass));
            glStencilOpSeparate(GL_BACK, gl_stencil_op(z->back.fail), gl_stencil_op(z->back.depth_fail), gl_stencil_op(z->back.pass));
            glStencilMask(z->stencil_write_mask);
        } else glDisable(GL_STENCIL_TEST);
        applied.depth = st->depth;
        applied.stencil_ref = st->stencil_ref;
    }
    if (!applied.valid || applied.raster != st->raster) {
        const r10_raster_desc *r = st->raster ? &st->raster->d.raster : &default_raster;
        if (r->cull == D3D10_CULL_NONE) glDisable(GL_CULL_FACE);
        else { glEnable(GL_CULL_FACE); glCullFace(r->cull == D3D10_CULL_FRONT ? GL_FRONT : GL_BACK); }
        glFrontFace(r->front_ccw ? GL_CW : GL_CCW);
        if (r->depth_bias || r->slope_scaled_depth_bias != 0.0f) {
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(r->slope_scaled_depth_bias, (float)r->depth_bias);
        } else glDisable(GL_POLYGON_OFFSET_FILL);
        if (r->scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (caps.depth_clamp) { if (!r->depth_clip) glEnable(GL_DEPTH_CLAMP_EXT); else glDisable(GL_DEPTH_CLAMP_EXT); }
        applied.raster = st->raster;
    }
    applied.valid = 1;
}

/* Only the overlap with the old upload could include bytes an earlier draw is reading.
 * NO_OVERWRITE permits changes to the other bytes. Leave the identical ones untouched. */
static void refresh_stream(gl_res *g, const uint8_t *src, uint32_t lo, uint32_t hi)
{
    if (lo < g->slice_lo) lo = g->slice_lo;
    if (hi > g->slice_hi) hi = g->slice_hi;
    if (lo >= hi || (lo >= g->clean_lo && hi <= g->clean_hi)) return;
    if (!ring_map) {
        ring_write(g->slice_offset + lo, src + lo, hi - lo);
        return;
    }
    uint8_t *dst = ring_map + g->slice_offset;
    if (!memcmp(dst + lo, src + lo, hi - lo)) return;
    while (lo < hi) {
        while (lo < hi && dst[lo] == src[lo]) ++lo;
        uint32_t first = lo;
        while (lo < hi && dst[lo] != src[lo]) ++lo;
        if (first < lo) memcpy(dst + first, src + first, lo - first);
    }
}

/* Bytes [lo, hi) of a dynamic buffer into its ring slice; returns the ring offset of byte 0. */
static uint32_t stream_buffer(r10_resource *r, uint32_t lo, uint32_t hi)
{
    gl_res *g = res_be(r);
    const uint8_t *src = r10_buffer_shadow(r);
    if (!src) src = r->host_copy;
    if (hi > r->desc.width) hi = r->desc.width;
    if (lo >= hi) lo = hi = 0;
    int fix = r10_dev && r10_dev->stream_fix;
    int expired = fix ? g->slice_generation != ring_generation : g->slice_generation + RING_SEGMENTS - 1 <= ring_generation;
    if (g->slice_version != r->version || expired || g->slice_offset == UINT32_MAX) {
        g->slice_offset = ring_alloc(r->desc.width, 256);
        g->slice_version = r->version;
        g->slice_generation = ring_generation;
        g->slice_lo = g->slice_hi = 0;
        g->slice_serial = r->write_serial;
        g->clean_lo = 0; g->clean_hi = UINT32_MAX;
        if (g->slice_offset == UINT32_MAX) return UINT32_MAX;
    }
    if (src && hi > lo) {
        if (fix) {
            if (g->slice_serial != r->write_serial) {
                g->slice_serial = r->write_serial;
                g->clean_lo = g->clean_hi = 0;
            }
            refresh_stream(g, src, lo, hi);
            /* Disjoint draws leave the intervening bytes unverified in this write serial. */
            if (hi < g->clean_lo || lo > g->clean_hi) { g->clean_lo = lo; g->clean_hi = hi; }
            else {
                if (lo < g->clean_lo) g->clean_lo = lo;
                if (hi > g->clean_hi) g->clean_hi = hi;
            }
        }
        if (g->slice_hi <= g->slice_lo) { ring_write(g->slice_offset + lo, src + lo, hi - lo); g->slice_lo = lo; g->slice_hi = hi; }
        else {
            if (lo < g->slice_lo) { ring_write(g->slice_offset + lo, src + lo, g->slice_lo - lo); g->slice_lo = lo; }
            if (hi > g->slice_hi) { ring_write(g->slice_offset + g->slice_hi, src + g->slice_hi, hi - g->slice_hi); g->slice_hi = hi; }
        }
        if (r10_dev) r10_dev->stats.uploads_kb += (hi - lo) >> 10;
    }
    return g->slice_offset;
}

static void draw_bind_ubo(GLuint binding, GLuint buffer, GLintptr at, GLsizeiptr size)
{
    if (binding < DRAW_UBO_BINDINGS) {
        if (draw_shadow.ubo[binding] == buffer && draw_shadow.ubo_at[binding] == at && draw_shadow.ubo_size[binding] == size) return;
        draw_shadow.ubo[binding] = buffer; draw_shadow.ubo_at[binding] = at; draw_shadow.ubo_size[binding] = size;
    }
    glBindBufferRange(GL_UNIFORM_BUFFER, binding, buffer, at, size);
}

static void bind_constant_buffers(r10_stage_state *stage, const r10_shader *s)
{
    if (!s || !s->lib) return;
    const gl_shader *gs = (const gl_shader *)s->be;
    const r10_lib_ubo *ubos = (const r10_lib_ubo *)r10_lib_at(s->lib->ubos);
    for (uint32_t i = 0; i < s->lib->ubo_count; ++i) {
        uint32_t slot = ubos[i].slot, binding = ubos[i].binding;
        if (slot == 14 && s->lib->icb_size) {
            draw_bind_ubo(binding, gs->icb, 0, s->lib->icb_size);
            continue;
        }
        r10_resource *cb = slot < R10_CB_SLOTS ? stage->cb[slot] : NULL;
        if (!cb) continue;
        gl_res *g = res_be(cb);
        const uint8_t *data = g->data ? g->data : r10_buffer_shadow(cb);
        if (!data) continue;
        /* A constant buffer's bytes go into the ring once per version and ring segment. */
        /* CPU updates must not advance cb_version: it describes the immutable ring copy. */
        uint64_t version = g->data ? g->cb_data_version : cb->version;
        if (!g->cb_generation || g->cb_version != version || g->cb_generation + RING_SEGMENTS - 1 <= ring_generation) {
            uint32_t at = ring_alloc(cb->desc.width, (uint32_t)ubo_align);
            if (at == UINT32_MAX) continue;
            ring_write(at, data, cb->desc.width);
            up_count[UP_CB].calls++;
            up_count[UP_CB].req += cb->desc.width;
            up_count[UP_CB].full += cb->desc.width;
            up_count[UP_CB].sent += cb->desc.width;
            if (!ring_map) up_count[UP_CB].sub += cb->desc.width;
            if (r10_dev) r10_dev->stats.uploads_kb += cb->desc.width >> 10;
            g->cb_offset = at;
            g->cb_generation = ring_generation;
            g->cb_version = version;
        }
        if (slot == 0 && gs->texture_cb0) {
            GLuint unit = (GLuint)(caps.max_units - 2 + s->type);
            draw_active_texture(unit);
            glBindTexture(GL_TEXTURE_BUFFER, cb0_textures[s->type]);
            glTexBufferRange(GL_TEXTURE_BUFFER, GL_RGBA32UI, ring_buffer, g->cb_offset, cb->desc.width);
            if (unit < DRAW_UNITS) { draw_shadow.tex_target[unit] = GL_TEXTURE_BUFFER; draw_shadow.tex[unit] = cb0_textures[s->type]; }
        } else {
            draw_bind_ubo(binding, ring_buffer, g->cb_offset, cb->desc.width);
        }
    }
}

/* 32-bit float color. R11G11B10 and 16-bit float are filterable in OpenGL ES 3.0. */
static int gl_is_f32_color(GLenum internal)
{
    return internal == GL_R32F || internal == GL_RG32F || internal == GL_RGB32F || internal == GL_RGBA32F;
}

/* On when the driver has no OES_texture_float_linear, unless ShaderCache/r10-es-nof32fix is present. */
static int f32_fix_on(void)
{
    return !caps.float_linear && !diag_nof32fix;
}

enum { HZ_F32 = 0, HZ_DEPTH = 1, HZ_FB = 2, HZ_BLEND = 3, HZ_N = 4 };
static unsigned hz_draw[HZ_N];
static unsigned hz_logs;
static int hz_seen[HZ_N];
static struct { int kind; GLenum fmt; int unit; } hz_hit[8];
static int hz_hit_n;
static int err_cleared;
static unsigned err_logged;

static void hz_begin_draw(void)
{
    hz_hit_n = 0;
    for (int i = 0; i < HZ_N; ++i) hz_seen[i] = 0;
}

static void hz_note(int kind, GLenum fmt, int unit)
{
    if ((unsigned)kind >= HZ_N) return;
    hz_seen[kind] = 1;
    if (hz_logs + (unsigned)hz_hit_n >= 8 || hz_hit_n >= 8) return;
    hz_hit[hz_hit_n].kind = kind;
    hz_hit[hz_hit_n].fmt = fmt;
    hz_hit[hz_hit_n].unit = unit;
    ++hz_hit_n;
}

static void hz_commit(const r10_shader *vs, const r10_shader *ps)
{
    static const char *const name[] = { "f32linear", "depthlinear", "feedback", "f32blend" };
    for (int i = 0; i < HZ_N; ++i) if (hz_seen[i]) ++hz_draw[i];
    for (int i = 0; i < hz_hit_n && hz_logs < 8; ++i) {
        R10_LOG("GLES HAZARD %s fmt=0x%x unit=%d vs=%016llx ps=%016llx",
                name[hz_hit[i].kind], (unsigned)hz_hit[i].fmt, hz_hit[i].unit,
                (unsigned long long)(vs ? vs->hash : 0), (unsigned long long)(ps ? ps->hash : 0));
        ++hz_logs;
    }
    hz_hit_n = 0;
}

/* The bound draw targets. Sampling one of them is a feedback read. */
static int draw_attachment(GLuint tex)
{
    if (!tex || !r10_dev) return 0;
    const r10_state *st = &r10_dev->st;
    uint32_t n = st->rtv_count < R10_RT_SLOTS ? st->rtv_count : R10_RT_SLOTS;
    for (uint32_t i = 0; i < n; ++i) {
        gl_view *gv = st->rtv[i] ? (gl_view *)st->rtv[i]->be : NULL;
        if (gv && gv->tex == tex) return 1;
    }
    gl_view *dv = st->dsv ? (gl_view *)st->dsv->be : NULL;
    return dv && dv->tex == tex;
}

static void bind_textures(r10_stage_state *stage, const r10_shader *s)
{
    if (!s || !s->lib) return;
    const gl_shader *shader = s->be;
    const r10_lib_combined *c = (const r10_lib_combined *)r10_lib_at(s->lib->combined);
    for (uint32_t i = 0; i < s->lib->combined_count; ++i) {
        r10_view *v = c[i].texture >= 0 ? stage->srv[c[i].texture] : NULL;
        gl_view *gv = v ? (gl_view *)v->be : NULL;
        gl_res *vg = v ? res_be(v->res) : NULL;
        /* A texture that left the converted pack has a new name (gles_resource_store). */
        if (gv && vg && vg->id && gv->tex != vg->id && v->res->desc.dim != R10_DIM_BUFFER) { gv->tex = vg->id; gv->target = vg->target; }
        GLuint unit = c[i].unit;
        GLenum target = gv && gv->tex ? gv->target : shader->texture_targets[i];
        GLuint tex = gv && gv->tex ? gv->tex : 0;
        r10_state_object *smp = c[i].sampler >= 0 ? stage->sampler[c[i].sampler] : NULL;
        gl_sampler *gs = smp ? (gl_sampler *)smp->be : NULL;
        GLenum stored = vg && vg->internal ? vg->internal : (v && v->fmt ? v->fmt->gl_internal : 0);
        if (gs && gs->linear && tex && v) {
            if (gl_is_f32_color(stored)) hz_note(HZ_F32, stored, (int)unit);
            else if (v->fmt && v->fmt->kind == R10_FMT_DEPTH && !gs->compare) hz_note(HZ_DEPTH, stored, (int)unit);
        }
        if (tex && tex == depth_copy_watch) depth_copy_read();
        if (tex && draw_attachment(tex)) {
            hz_note(HZ_FB, stored, (int)unit);
            if (diag_nofeedback) tex = 0;   /* r10-es-nofeedback: do not sample a bound attachment */
        }
        if (trace_capture && unit < 4) trace_note_unit(unit, tex, v);
        int cached = unit < DRAW_UNITS && draw_shadow.tex_target[unit] == target && draw_shadow.tex[unit] == tex;
        if (!cached) {
            draw_active_texture(unit);
            /* A texture unit keeps independent bindings for 2D textures, cube maps and other targets. */
            glBindTexture(target, tex);
            if (unit < DRAW_UNITS) { draw_shadow.tex_target[unit] = target; draw_shadow.tex[unit] = tex; }
        }
        if (tex) {
            gl_res *g = res_be(v->res);
            int base = gv->base, max = gv->base + gv->levels - 1;
            if (g->base_level != base) { draw_active_texture(unit); glTexParameteri(gv->target, GL_TEXTURE_BASE_LEVEL, base); g->base_level = base; }
            if (g->max_level != max) { draw_active_texture(unit); glTexParameteri(gv->target, GL_TEXTURE_MAX_LEVEL, max); g->max_level = max; }
        }
        GLuint id = gs ? gs->id : 0;
        /* Depth compare-NONE is incomplete under LINEAR in GLES 3 core. 32F color is incomplete
         * without OES_texture_float_linear; the cached NEAREST twin is that filter. */
        if (gs && tex && v) {
            int depth = v->fmt && v->fmt->kind == R10_FMT_DEPTH && !gs->compare;
            int f32 = gl_is_f32_color(stored) && f32_fix_on();
            if (gs->nearest && (depth || f32)) id = gs->nearest;
            else if (gs->raw && v->res->fmt->srgb && void_bioshock_srgb_textures && !void_bioshock_srgb_textures() && !(r10_dev && r10_dev->soft_sprite)) id = gs->raw;
        }
        if (unit >= DRAW_UNITS || !draw_shadow.sampler_set[unit] || draw_shadow.sampler[unit] != id) {
            glBindSampler(unit, id);
            if (unit < DRAW_UNITS) { draw_shadow.sampler[unit] = id; draw_shadow.sampler_set[unit] = 1; }
        }
    }
}

static void vertex_format(uint32_t dxgi, GLint *size, GLenum *type, GLboolean *norm, int *integer)
{
    *integer = 0; *norm = GL_FALSE;
    switch (dxgi) {
    case 2: *size = 4; *type = GL_FLOAT; return;
    case 3: *size = 4; *type = GL_UNSIGNED_INT; *integer = 1; return;
    case 4: *size = 4; *type = GL_INT; *integer = 1; return;
    case 6: *size = 3; *type = GL_FLOAT; return;
    case 7: *size = 3; *type = GL_UNSIGNED_INT; *integer = 1; return;
    case 8: *size = 3; *type = GL_INT; *integer = 1; return;
    case 10: *size = 4; *type = GL_HALF_FLOAT; return;
    case 11: *size = 4; *type = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return;
    case 12: *size = 4; *type = GL_UNSIGNED_SHORT; *integer = 1; return;
    case 13: *size = 4; *type = GL_SHORT; *norm = GL_TRUE; return;
    case 14: *size = 4; *type = GL_SHORT; *integer = 1; return;
    case 16: *size = 2; *type = GL_FLOAT; return;
    case 17: *size = 2; *type = GL_UNSIGNED_INT; *integer = 1; return;
    case 18: *size = 2; *type = GL_INT; *integer = 1; return;
    case 24: *size = 4; *type = GL_UNSIGNED_INT_2_10_10_10_REV; *norm = GL_TRUE; return;
    case 28: *size = 4; *type = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return;
    case 30: *size = 4; *type = GL_UNSIGNED_BYTE; *integer = 1; return;
    case 31: *size = 4; *type = GL_BYTE; *norm = GL_TRUE; return;
    case 32: *size = 4; *type = GL_BYTE; *integer = 1; return;
    case 34: *size = 2; *type = GL_HALF_FLOAT; return;
    case 35: *size = 2; *type = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return;
    case 36: *size = 2; *type = GL_UNSIGNED_SHORT; *integer = 1; return;
    case 37: *size = 2; *type = GL_SHORT; *norm = GL_TRUE; return;
    case 38: *size = 2; *type = GL_SHORT; *integer = 1; return;
    case 41: *size = 1; *type = GL_FLOAT; return;
    case 42: *size = 1; *type = GL_UNSIGNED_INT; *integer = 1; return;
    case 43: *size = 1; *type = GL_INT; *integer = 1; return;
    case 49: *size = 2; *type = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return;
    case 54: *size = 1; *type = GL_HALF_FLOAT; return;
    case 87: *size = 4; *type = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return;   /* BGRA: no ES equivalent (see draw) */
    default: *size = 4; *type = GL_FLOAT; return;
    }
}

uint32_t r10_gles_vertex_bytes(uint32_t dxgi)
{
    GLint size; GLenum type; GLboolean norm; int integer;
    vertex_format(dxgi, &size, &type, &norm, &integer);
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return size;
    case GL_HALF_FLOAT: case GL_SHORT: case GL_UNSIGNED_SHORT: return 2 * size;
    case GL_UNSIGNED_INT_2_10_10_10_REV: return 4;
    default: return 4 * size;
    }
}

static const uint8_t *gles_stream_visible(r10_device *d, const r10_draw *dr, int slot)
{
    r10_state *st = &d->st;
    r10_resource *r = slot < 0 ? st->ib : st->vb[slot].buf;
    gl_res *g = res_be(r);
    GLuint buffer = slot < 0 ? draw_shadow.ib : draw_shadow.vb[slot];
    if (buffer != ring_buffer) {
        if (g->dyn) {
            for (uint32_t i = 0; i < DYN_SLOTS; ++i)
                if (g->dyn->id[i] == buffer && g->dyn->map[i]) return g->dyn->map[i];
        }
        return buffer == g->id ? g->verify_data : NULL;
    }
    const uint8_t *ring = ring_map ? ring_map : ring_verify;
    if (!ring) return NULL;
    GLintptr at = g->slice_offset;  /* IB was the last binding prepared */
    if (slot >= 0) {
        GLintptr offset = st->vb[slot].offset;
        if (caps.emulate_base_vertex && dr->indexed && dr->base_vertex > 0 && !((gl_shader *)st->vs.shader->be)->uses_vertex_id) {
            int shifts = 1;
            for (uint32_t i = 0; i < st->layout->count; ++i) {
                const r10_element *e = &st->layout->el[i];
                if (e->slot == (uint32_t)slot && e->instanced) shifts = d->stream_fix && !e->step;
            }
            if (shifts) offset += (GLintptr)dr->base_vertex * st->vb[slot].stride;
        }
        at = draw_shadow.vb_at[slot] - offset;
    }
    return at >= 0 && (uint64_t)at + r->desc.width <= RING_SEGMENTS * RING_SEGMENT ? ring + at : NULL;
}

static GLenum gl_mode(uint32_t topology)
{
    switch (topology) {
    case D3D10_PRIMITIVE_TOPOLOGY_POINTLIST: return GL_POINTS;
    case D3D10_PRIMITIVE_TOPOLOGY_LINELIST: return GL_LINES;
    case D3D10_PRIMITIVE_TOPOLOGY_LINESTRIP: return GL_LINE_STRIP;
    case D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: return GL_TRIANGLE_STRIP;
    default: return GL_TRIANGLES;
    }
}

/* BIOSHOCK_R10_GLES_ZERO (0): a new render target starts with zeros, as on Direct3D 10 (r10_vulkan.c transition() clears one that is
 * read before it was written). Tried for the too bright room behind the glass of Fontaine's hall on a Mali-G51: same picture. */
static void target_zero(const r10_resource *r, const gl_res *g)
{
    static int on = -1;
    if (on < 0) on = r10_env_int("BIOSHOCK_R10_GLES_ZERO", 0, 0, 1);
    if (!on || !(r->desc.bind & D3D10_BIND_RENDER_TARGET) || g->target != GL_TEXTURE_2D || r->fmt->is_int) return;
    GLuint fbo = 0;
    const float zero[4] = { 0 };
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    bound_fbo = 0xFFFFFFFFu;
    glDisable(GL_SCISSOR_TEST);
    applied.valid = 0;
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    unsigned cleared = 0;
    for (uint32_t m = 0; m < r->desc.mips; ++m) {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->id, (GLint)m);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) break;
        glClearBufferfv(GL_COLOR, 0, zero);
        ++cleared;
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    if (r10_dev) r10_dev->st.dirty |= R10_DIRTY_TARGETS | R10_DIRTY_SCISSOR | R10_DIRTY_VIEWPORT;
    static unsigned logged;
    if (logged++ < 24) R10_LOG("GLES: new target %ux%u %s cleared (%u levels)", r->desc.width, r->desc.height, r->fmt->name, cleared);
}

static uint32_t enabled_attribs;
static void gpu_timer_frame(r10_device *d, int end);

/* GPU times of one frame without timer queries (Mali-G51 r18p0 has none that work): r10-trace-now with the text "pass" or "draw"
 * ends every pass (every draw) with glFinish and logs how long that took. Vertex work and the store and load of the tiles are in it. */
static void trace_gpu(r10_device *d, int draw)
{
    if (__builtin_expect(r10_trace_gpu_frame != d->frame, 1) || (draw && r10_trace_gpu < 2)) return;
    static uint32_t draws;
    static uint64_t frame, vs, ps;       /* of the draw that is measured by the next call */
    static char name[96];
    uint64_t began = void_perf_now_ns();
    glFinish();
    double ms = (double)(void_perf_now_ns() - began) / 1e6;
    if (frame != d->frame) draws = 0;
    else if (d->stats.draws != draws || draw)
        R10_LOG("GPU %s %.2f ms draw %u..%u vs %016llx ps %016llx %s", draw ? "draw" : "pass", ms, draws, d->stats.draws,
                (unsigned long long)vs, (unsigned long long)ps, name);
    frame = d->frame;
    draws = d->stats.draws;
    vs = d->st.vs.shader ? d->st.vs.shader->hash : 0;
    ps = d->st.ps.shader ? d->st.ps.shader->hash : 0;
    const r10_view *c = d->st.rtv_count ? d->st.rtv[0] : NULL, *z = d->st.dsv;
    snprintf(name, sizeof name, "%s %ux%u%s", c ? c->fmt->name : z ? z->fmt->name : "-", c ? c->res->desc.width : z ? z->res->desc.width : 0,
             c ? c->res->desc.height : z ? z->res->desc.height : 0, z && c ? " +ds" : "");
}

static void bind_targets(r10_device *d)
{
    if (d->st.dsv) depth_copy_used(d->st.dsv->res);
    const gl_view *depth = late_clears_on() ? depth_beside(&d->st) : NULL, *color = depth ? (const gl_view *)d->st.rtv[0]->be : NULL;
    GLuint fbo = depth ? fbo_for(&color->tex, &color->level, &color->layer, (GLenum[]){ GL_TEXTURE_2D }, 1, depth->tex, depth->level, depth->layer, depth->target, depth->depth_stencil)
                       : view_fbo(d->st.rtv, d->st.rtv_count, d->st.dsv);
    if (fbo != bound_fbo) {
        trace_gpu(d, 0);
        if (trace_capture) trace_fbo(d, fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        bound_fbo = fbo;
    }
    if (late_clear_count) late_clears_bound(d, depth ? depth : d->st.dsv ? (const gl_view *)d->st.dsv->be : NULL);
}

static const char *diag_cmp_name(uint32_t f)
{
    switch (f) {
    case D3D10_COMPARISON_NEVER: return "NEVER";
    case D3D10_COMPARISON_LESS: return "LESS";
    case D3D10_COMPARISON_EQUAL: return "EQUAL";
    case D3D10_COMPARISON_LESS_EQUAL: return "LEQUAL";
    case D3D10_COMPARISON_GREATER: return "GREATER";
    case D3D10_COMPARISON_NOT_EQUAL: return "NOTEQUAL";
    case D3D10_COMPARISON_GREATER_EQUAL: return "GEQUAL";
    case D3D10_COMPARISON_ALWAYS: return "ALWAYS";
    default: return "OFF";
    }
}

static const char *diag_blend_name(uint32_t b)
{
    switch (b) {
    case D3D10_BLEND_ZERO: return "ZERO";
    case D3D10_BLEND_ONE: return "ONE";
    case D3D10_BLEND_SRC_COLOR: return "SRC_COLOR";
    case D3D10_BLEND_INV_SRC_COLOR: return "INV_SRC_COLOR";
    case D3D10_BLEND_SRC_ALPHA: return "SRC_ALPHA";
    case D3D10_BLEND_INV_SRC_ALPHA: return "INV_SRC_ALPHA";
    case D3D10_BLEND_DEST_ALPHA: return "DST_ALPHA";
    case D3D10_BLEND_INV_DEST_ALPHA: return "INV_DST_ALPHA";
    case D3D10_BLEND_DEST_COLOR: return "DST_COLOR";
    case D3D10_BLEND_INV_DEST_COLOR: return "INV_DST_COLOR";
    case D3D10_BLEND_SRC_ALPHA_SAT: return "SRC_ALPHA_SAT";
    case D3D10_BLEND_BLEND_FACTOR: return "BLEND_FACTOR";
    case D3D10_BLEND_INV_BLEND_FACTOR: return "INV_BLEND_FACTOR";
    default: return "?";
    }
}

/* Pixel cb0 slot 0, the light constants. Vertex cb0 is the fallback. */
static int diag_cb0(const r10_stage_state *stage, const r10_shader *s, float out[4])
{
    if (!s || !s->lib || !s->be) return 0;
    const r10_lib_ubo *ubos = (const r10_lib_ubo *)r10_lib_at(s->lib->ubos);
    int slot0 = 0;
    for (uint32_t i = 0; i < s->lib->ubo_count; ++i) if (ubos[i].slot == 0) slot0 = 1;
    if (!slot0 || !stage->cb[0] || !stage->cb[0]->be || stage->cb[0]->desc.width < 16) return 0;
    gl_res *g = (gl_res *)stage->cb[0]->be;
    const uint8_t *bytes = g->data ? g->data : r10_buffer_shadow(stage->cb[0]);
    if (!bytes) return 0;
    memcpy(out, bytes, sizeof(float) * 4);
    return 1;
}

/* r10-es-trace: frames 900 and 1500 after the first light frame (the loaded map). Each draw-FBO
 * change, and the moment before present, reads colour attachment 0 of the pass that just ended.
 * Depth-only passes are logged and not read. At most 120 pass lines per frame. */
static unsigned trace_after, trace_f, trace_lines, trace_pass_i, trace_read_fail;
static int trace_capped;

static int trace_float_internal(GLenum internal)
{
    return internal == GL_R16F || internal == GL_RG16F || internal == GL_RGBA16F ||
           internal == GL_R32F || internal == GL_RG32F || internal == GL_RGB32F || internal == GL_RGBA32F ||
           internal == GL_R11F_G11F_B10F;
}

static int trace_rgb0(const float p[4])
{
    return p[0] > -1e-4f && p[0] < 1e-4f && p[1] > -1e-4f && p[1] < 1e-4f &&
           p[2] > -1e-4f && p[2] < 1e-4f;
}

static void trace_view_size(const r10_view *v, int *w, int *h)
{
    *w = 0;
    *h = 0;
    if (!v || !v->res) return;
    if (v->res->desc.dim == R10_DIM_BUFFER) { *w = (int)v->res->desc.width; *h = 1; return; }
    uint32_t ww = v->res->desc.width >> v->first_mip, hh = v->res->desc.height >> v->first_mip;
    *w = ww ? (int)ww : 1;
    *h = hh ? (int)hh : 1;
}

static void trace_note_unit(GLuint unit, GLuint tex, const r10_view *v)
{
    if (unit >= 4) return;
    trace_unit *u = &trace_live[unit];
    memset(u, 0, sizeof *u);
    if (!tex) return;
    u->bound = 1;
    if (v && v->fmt && v->fmt->name) snprintf(u->fmt, sizeof u->fmt, "%s", v->fmt->name);
    else snprintf(u->fmt, sizeof u->fmt, "tex");
    trace_view_size(v, &u->w, &u->h);
}

static int trace_cb8(const r10_stage_state *stage, const r10_shader *s, float out[8])
{
    if (!s || !s->lib || !s->be) return 0;
    const r10_lib_ubo *ubos = (const r10_lib_ubo *)r10_lib_at(s->lib->ubos);
    uint32_t i;
    for (i = 0; i < s->lib->ubo_count; ++i) if (ubos[i].slot == 0) break;
    if (i == s->lib->ubo_count || !stage->cb[0] || !stage->cb[0]->be || stage->cb[0]->desc.width < 16) return 0;
    gl_res *g = (gl_res *)stage->cb[0]->be;
    const uint8_t *bytes = g->data ? g->data : r10_buffer_shadow(stage->cb[0]);
    if (!bytes) return 0;
    uint32_t n = stage->cb[0]->desc.width / (uint32_t)sizeof(float);
    if (n > 8) n = 8;
    memset(out, 0, sizeof(float) * 8);
    memcpy(out, bytes, n * sizeof(float));
    return 1;
}

/* READ is already the pass. Returns 1 when c/q were filled. used_float is 1 for a GL_FLOAT read. */
static int trace_sample(int w, int h, int as_float, float c[4], float q[4], int *used_float)
{
    int x, y, rw, rh, ix, iy, qx, qy, float_ok = 0;
    *used_float = 0;
    if (w < 1 || h < 1) return 0;
    x = w / 2 - 1; if (x < 0) x = 0;
    y = h / 2 - 1; if (y < 0) y = 0;
    rw = 3; if (x + rw > w) rw = w - x;
    rh = 3; if (y + rh > h) rh = h - y;
    ix = w / 2 - x; if (ix < 0) ix = 0; if (ix >= rw) ix = rw - 1;
    iy = h / 2 - y; if (iy < 0) iy = 0; if (iy >= rh) iy = rh - 1;
    qx = w / 4; if (qx < 0) qx = 0; if (qx >= w) qx = w - 1;
    qy = h / 4; if (qy < 0) qy = 0; if (qy >= h) qy = h - 1;
    if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    for (int i = 0; i < 8 && glGetError(); ++i) {}
    if (as_float) {
        float block[36], qq[4];
        memset(block, 0, sizeof block);
        glReadPixels(x, y, rw, rh, GL_RGBA, GL_FLOAT, block);
        GLenum e1 = glGetError();
        glReadPixels(qx, qy, 1, 1, GL_RGBA, GL_FLOAT, qq);
        GLenum e2 = glGetError();
        if (!e1 && !e2) {
            const float *p = block + (iy * rw + ix) * 4;
            c[0] = p[0]; c[1] = p[1]; c[2] = p[2]; c[3] = p[3];
            memcpy(q, qq, sizeof qq);
            float_ok = 1;
            *used_float = 1;
            if (!trace_rgb0(c) || !trace_rgb0(q)) return 1;
        }
    }
    unsigned char bytes[36], qb[4];
    memset(bytes, 0, sizeof bytes);
    glReadPixels(x, y, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
    GLenum e1 = glGetError();
    glReadPixels(qx, qy, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, qb);
    GLenum e2 = glGetError();
    if (!e1 && !e2) {
        unsigned char *p = bytes + (iy * rw + ix) * 4;
        float cu[4], qu[4];
        for (int i = 0; i < 4; ++i) cu[i] = p[i] / 255.0f;
        for (int i = 0; i < 4; ++i) qu[i] = qb[i] / 255.0f;
        if (!float_ok || !trace_rgb0(cu) || !trace_rgb0(qu)) {
            memcpy(c, cu, sizeof cu);
            memcpy(q, qu, sizeof qu);
            *used_float = 0;
        }
        return 1;
    }
    return float_ok;
}

static void trace_open(r10_device *d, GLuint fbo)
{
    const r10_state *st = &d->st;
    const r10_view *color = (st->rtv_count && st->rtv[0]) ? st->rtv[0] : NULL;
    const r10_format *fmt = color && color->fmt ? color->fmt : (st->dsv && st->dsv->fmt ? st->dsv->fmt : NULL);
    memset(&trace_pass, 0, sizeof trace_pass);
    trace_pass.open = 1;
    trace_pass.fbo = fbo;
    snprintf(trace_pass.rt, sizeof trace_pass.rt, "%s", fmt && fmt->name ? fmt->name : "none");
    snprintf(trace_pass.blend, sizeof trace_pass.blend, "OFF");
    if (color && color->res && color->fmt && color->fmt->kind != R10_FMT_DEPTH) {
        gl_res *g = color->res->be ? (gl_res *)color->res->be : NULL;
        GLenum internal = g && g->internal ? g->internal : color->fmt->gl_internal;
        trace_view_size(color, &trace_pass.w, &trace_pass.h);
        trace_pass.kind = color->res->desc.samples > 1 ? 2 : 0;
        trace_pass.as_float = trace_pass.kind == 0 && trace_float_internal(internal) && caps.color_buffer_float;
    } else {
        trace_pass.kind = 1;
        if (st->dsv) trace_view_size(st->dsv, &trace_pass.w, &trace_pass.h);
    }
}

static void trace_emit(void)
{
    float c[4], q[4];
    int used_float = 0, ok = 0;
    if (!trace_pass.open) return;
    trace_pass.open = 0;
    if (!trace_pass.draws) return;
    if (trace_lines >= 120) {
        if (!trace_capped) {
            trace_capped = 1;
            R10_LOG("GLES TRACE cap f=%u", trace_f);
        }
        ++trace_pass_i;
        return;
    }
    ++trace_lines;
    if (trace_pass.kind == 1) {
        R10_LOG("GLES TRACE f=%u pass=%u fbo=%u rt=%s %dx%d draws=%u blend=%s vs=%016llx ps=%016llx c=<depth> q=<depth>",
                trace_f, trace_pass_i, (unsigned)trace_pass.fbo, trace_pass.rt, trace_pass.w, trace_pass.h,
                trace_pass.draws, trace_pass.blend, (unsigned long long)trace_pass.vs, (unsigned long long)trace_pass.ps);
    } else if (trace_pass.kind == 2) {
        R10_LOG("GLES TRACE f=%u pass=%u fbo=%u rt=%s %dx%d draws=%u blend=%s vs=%016llx ps=%016llx c=<msaa> q=<msaa>",
                trace_f, trace_pass_i, (unsigned)trace_pass.fbo, trace_pass.rt, trace_pass.w, trace_pass.h,
                trace_pass.draws, trace_pass.blend, (unsigned long long)trace_pass.vs, (unsigned long long)trace_pass.ps);
    } else {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, trace_pass.fbo);
        glReadBuffer(trace_pass.fbo ? GL_COLOR_ATTACHMENT0 : GL_BACK);
        ok = trace_sample(trace_pass.w, trace_pass.h, trace_pass.as_float, c, q, &used_float);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        for (int i = 0; i < 8 && glGetError(); ++i) {}
        if (!ok) {
            ++trace_read_fail;
            R10_LOG("GLES TRACE f=%u pass=%u fbo=%u rt=%s %dx%d draws=%u blend=%s vs=%016llx ps=%016llx c=<err> q=<err>",
                    trace_f, trace_pass_i, (unsigned)trace_pass.fbo, trace_pass.rt, trace_pass.w, trace_pass.h,
                    trace_pass.draws, trace_pass.blend, (unsigned long long)trace_pass.vs, (unsigned long long)trace_pass.ps);
        } else {
            R10_LOG("GLES TRACE f=%u pass=%u fbo=%u rt=%s %dx%d draws=%u blend=%s vs=%016llx ps=%016llx c=<%.5g %.5g %.5g %.5g> q=<%.5g %.5g %.5g %.5g> rd=%c",
                    trace_f, trace_pass_i, (unsigned)trace_pass.fbo, trace_pass.rt, trace_pass.w, trace_pass.h,
                    trace_pass.draws, trace_pass.blend, (unsigned long long)trace_pass.vs, (unsigned long long)trace_pass.ps,
                    c[0], c[1], c[2], c[3], q[0], q[1], q[2], q[3], used_float ? 'f' : 'u');
        }
    }
    for (int u = 0; u < 4; ++u) {
        if (!trace_pass.unit[u].bound) continue;
        R10_LOG("GLES TRACE tex unit=%d fmt=%s %dx%d", u,
                trace_pass.unit[u].fmt[0] ? trace_pass.unit[u].fmt : "?", trace_pass.unit[u].w, trace_pass.unit[u].h);
    }
    if (trace_pass.cb_ok)
        R10_LOG("GLES TRACE cb ps0=<%.5g %.5g %.5g %.5g> <%.5g %.5g %.5g %.5g>",
                trace_pass.cb[0], trace_pass.cb[1], trace_pass.cb[2], trace_pass.cb[3],
                trace_pass.cb[4], trace_pass.cb[5], trace_pass.cb[6], trace_pass.cb[7]);
    else
        R10_LOG("GLES TRACE cb ps0=<none>");
    ++trace_pass_i;
}

static void trace_fbo(r10_device *d, GLuint fbo)
{
    if (!trace_capture) return;
    if (trace_pass.open && trace_pass.fbo == fbo) return;
    if (trace_pass.open) trace_emit();
    trace_open(d, fbo);
}

/* A clear of another target ends the pass. The clear's own target is opened on its next draw. */
static void trace_leave(GLuint fbo)
{
    if (!trace_capture || !trace_pass.open || trace_pass.fbo == fbo) return;
    trace_emit();
}

static void trace_note_draw(r10_device *d, const r10_shader *vs, const r10_shader *ps)
{
    const r10_state *st = &d->st;
    const r10_blend_desc *b = st->blend ? &st->blend->d.blend : &default_blend;
    if (!trace_capture) return;
    if (!trace_pass.open) trace_open(d, bound_fbo == 0xFFFFFFFFu ? 0 : bound_fbo);
    ++trace_pass.draws;
    if (b->enable[0])
        snprintf(trace_pass.blend, sizeof trace_pass.blend, "%s/%s", diag_blend_name(b->src), diag_blend_name(b->dst));
    else
        snprintf(trace_pass.blend, sizeof trace_pass.blend, "OFF");
    trace_pass.vs = vs ? vs->hash : 0;
    trace_pass.ps = ps ? ps->hash : 0;
    trace_pass.cb_ok = ps ? trace_cb8(&st->ps, ps, trace_pass.cb) : 0;
    memcpy(trace_pass.unit, trace_live, sizeof trace_pass.unit);
}

static void trace_log_backbuffer(r10_resource *bb)
{
    float c[4], q[4];
    int used_float = 0, w, h, ok;
    gl_res *g;
    if (!bb || bb->desc.dim == R10_DIM_BUFFER) return;
    g = bb->be ? (gl_res *)bb->be : NULL;
    if (!g || !g->id || !read_fbo) return;
    w = (int)bb->desc.width;
    h = (int)bb->desc.height;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->id, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    ok = trace_sample(w, h, trace_float_internal(g->internal) && caps.color_buffer_float, c, q, &used_float);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    for (int i = 0; i < 8 && glGetError(); ++i) {}
    if (!ok) R10_LOG("GLES TRACE f=%u bb rt=%s %dx%d c=<err> q=<err>", trace_f, bb->fmt && bb->fmt->name ? bb->fmt->name : "none", w, h);
    else R10_LOG("GLES TRACE f=%u bb rt=%s %dx%d c=<%.5g %.5g %.5g %.5g> q=<%.5g %.5g %.5g %.5g> rd=%c",
                 trace_f, bb->fmt && bb->fmt->name ? bb->fmt->name : "none", w, h,
                 c[0], c[1], c[2], c[3], q[0], q[1], q[2], q[3], used_float ? 'f' : 'u');
}

static void trace_finish_frame(r10_resource *bb)
{
    if (!trace_capture) return;
    if (trace_pass.open) trace_emit();
    trace_log_backbuffer(bb);
    R10_LOG("GLES TRACE end f=%u passes=%u read_fail=%u", trace_f, trace_pass_i, trace_read_fail);
    trace_capture = 0;
    trace_pass.open = 0;
}

static void trace_arm(int just_loaded)
{
    trace_capture = 0;
    trace_pass.open = 0;
    trace_lines = 0;
    trace_pass_i = 0;
    trace_capped = 0;
    trace_read_fail = 0;
    if (just_loaded) {
        trace_after = 0;
        R10_LOG("GLES TRACE map engine=%llu", (unsigned long long)(r10_dev ? r10_dev->frame : 0));
        return;
    }
    if (!diag_world) return;
    ++trace_after;
    if (trace_after == 300 || trace_after == 600 || trace_after == 1200)
        R10_LOG("GLES TRACE wait f=%u engine=%llu", trace_after, (unsigned long long)(r10_dev ? r10_dev->frame : 0));
    if (trace_after + 1 == 900 || trace_after + 1 == 1500) {
        trace_capture = 1;
        trace_f = trace_after + 1;
        R10_LOG("GLES TRACE begin f=%u engine=%llu", trace_f, (unsigned long long)(r10_dev ? r10_dev->frame : 0));
    }
}

static void diag_on_draw(r10_device *d, const r10_shader *vs, const r10_shader *ps)
{
    const r10_state *st = &d->st;
    const r10_depth_desc *z = st->depth ? &st->depth->d.depth : &default_depth;
    const r10_blend_desc *b = st->blend ? &st->blend->d.blend : &default_blend;
    int depth_on = z->depth_enable && st->dsv != NULL;
    int equal = depth_on && z->depth_func == D3D10_COMPARISON_EQUAL;
    int additive = b->enable[0] &&
        ((b->src == D3D10_BLEND_ONE && b->dst == D3D10_BLEND_ONE) ||
         (b->src == D3D10_BLEND_SRC_ALPHA && b->dst == D3D10_BLEND_ONE));
    if (equal) ++diag_pass_equal;
    if (additive) ++diag_pass_additive;
    if (draw_clip) ++diag_pass_discardvs;
    /* Menu quads are not depth-tested light passes. The first such frame is the loaded map. */
    if (equal || (additive && depth_on)) ++diag_frame_light;
    if (!diag_world || diag_draw_logs >= 12 || !(equal || additive)) return;
    uint32_t shown = z->depth_func;
    float cb[4] = { 0, 0, 0, 0 };
    const char *rt = "none";
    if (depth_on && diag_lequal && shown == D3D10_COMPARISON_EQUAL) shown = D3D10_COMPARISON_LESS_EQUAL;
    if (!(ps && diag_cb0(&st->ps, ps, cb)) && vs) diag_cb0(&st->vs, vs, cb);
    if (st->rtv_count && st->rtv[0] && st->rtv[0]->fmt && st->rtv[0]->fmt->name) rt = st->rtv[0]->fmt->name;
    R10_LOG("GLES DRAW vs=%016llx ps=%016llx depth=%s blend=%s/%s rt=%s cb0=<%.5g %.5g %.5g %.5g>",
            (unsigned long long)(vs ? vs->hash : 0), (unsigned long long)(ps ? ps->hash : 0),
            depth_on ? diag_cmp_name(shown) : "OFF",
            b->enable[0] ? diag_blend_name(b->src) : "OFF", b->enable[0] ? diag_blend_name(b->dst) : "OFF",
            rt, cb[0], cb[1], cb[2], cb[3]);
    ++diag_draw_logs;
}

static void hz_note_blend(r10_device *d)
{
    if (caps.float_blend) return;
    const r10_blend_desc *b = d->st.blend ? &d->st.blend->d.blend : &default_blend;
    uint32_t n = d->st.rtv_count < R10_RT_SLOTS ? d->st.rtv_count : R10_RT_SLOTS;
    for (uint32_t i = 0; i < n; ++i) {
        if (!b->enable[i]) continue;
        r10_view *v = d->st.rtv[i];
        gl_res *g = v && v->res ? res_be(v->res) : NULL;
        GLenum fmt = g && g->internal ? g->internal : (v && v->fmt ? v->fmt->gl_internal : 0);
        if (!gl_is_f32_color(fmt)) continue;
        hz_note(HZ_BLEND, fmt, (int)i);
        return;
    }
}

/* Drop errors left by the previous frame so the sample frame's draws own what glGetError returns. */
static void err_arm_frame(void)
{
    if (gt.on || err_cleared || (diag_presents % 600u) != 0) return;   /* the worker looks at the end of each picture */
    for (int i = 0; i < 8 && glGetError(); ++i) {}
    err_cleared = 1;
}

static void diag_after_draw(r10_device *d, const r10_shader *vs, const r10_shader *ps)
{
    hz_commit(vs, ps);
    if (!err_cleared) return;
    GLenum e = glGetError();
    if (!e || err_logged >= 4) return;
    const char *rt = "none";
    if (d->st.rtv_count && d->st.rtv[0] && d->st.rtv[0]->fmt && d->st.rtv[0]->fmt->name) rt = d->st.rtv[0]->fmt->name;
    R10_LOG("GLES ERR 0x%x vs=%016llx ps=%016llx rt=%s", (unsigned)e,
            (unsigned long long)(vs ? vs->hash : 0), (unsigned long long)(ps ? ps->hash : 0), rt);
    ++err_logged;
}

static void diag_present_frame(void)
{
    int just_loaded = !diag_world && diag_frame_light;
    if (just_loaded) diag_world = 1;
    diag_frame_light = 0;
    err_cleared = 0;
    err_logged = 0;
    if (diag_trace) trace_arm(just_loaded);
    if (++diag_presents % 600 == 0) {
        pass_stats();
        R10_LOG("GLES PASSES additive=%u equal=%u discardvs=%u",
                diag_pass_additive, diag_pass_equal, diag_pass_discardvs);
        diag_pass_additive = diag_pass_equal = diag_pass_discardvs = 0;
        R10_LOG("GLES SAMPLE f32linear=%u depthlinear=%u feedback=%u f32blend=%u",
                hz_draw[HZ_F32], hz_draw[HZ_DEPTH], hz_draw[HZ_FB], hz_draw[HZ_BLEND]);
        hz_draw[HZ_F32] = hz_draw[HZ_DEPTH] = hz_draw[HZ_FB] = hz_draw[HZ_BLEND] = 0;
    }
}

static void gles_draw(r10_device *d, const r10_draw *dr)
{
    if (draw_shadow_off < 0) draw_shadow_off = (r10_env_int("BIOSHOCK_R10_DEBUG", 0, 0, INT32_MAX) & (1 << 28)) != 0;
    int shadow = draw_shadow.valid && !draw_shadow_off;
    gl_current();
    err_arm_frame();
    if (!shadow) draw_shadow_forget();
    r10_state *st = &d->st;
    r10_shader *vs = st->vs.shader, *ps = st->ps.shader;
    trace_gpu(d, 1);
    draw_clip = draw_clips(st, vs);
    gl_program *prog = program_for(vs, ps, draw_clip);
    if (!prog || !prog->id) return;
    if (late_clear_count || beside.tex || (st->dirty & R10_DIRTY_TARGETS)) late_clears_sampled(d);
    if (st->dirty & R10_DIRTY_TARGETS) { bind_targets(d); applied.valid = 0; }
    else if (bound_fbo == 0xFFFFFFFFu) bind_targets(d);
    gpu_timer_frame(d, 0);
    if (draw_shadow.program != prog->id) { glUseProgram(prog->id); draw_shadow.program = prog->id; }
    apply_fixed_state(d);
    if (st->dirty & (R10_DIRTY_VIEWPORT | R10_DIRTY_TARGETS)) {
        const r10_viewport *v = &st->viewport[0];
        if (st->viewports) { glViewport(v->x, v->y, (GLsizei)v->w, (GLsizei)v->h); glDepthRangef(v->minz, v->maxz); }
    }
    if (st->dirty & (R10_DIRTY_SCISSOR | R10_DIRTY_TARGETS)) {
        const r10_rect *s = &st->scissor[0];
        if (st->scissors) glScissor(s->l, s->t, s->r - s->l, s->b - s->t);
    }
    if (caps.clip_distance) {
        static int clip_on;
        int want = vs->lib && (vs->lib->flags & R10_LIB_CLIP_DISTANCE);
        if (want != clip_on) { if (want) glEnable(GL_CLIP_DISTANCE0_EXT); else glDisable(GL_CLIP_DISTANCE0_EXT); clip_on = want; }
    }
    ring_draw_segments = 0;
    hz_begin_draw();
    bind_constant_buffers(&st->vs, vs);
    bind_constant_buffers(&st->ps, ps);
    bind_textures(&st->vs, vs);
    bind_textures(&st->ps, ps);
    hz_note_blend(d);
    /* Vertex input */
    r10_layout *l = st->layout;
    int32_t base_vertex = dr->base_vertex;
    /* Mali T-series and G51 can fault on a nonzero indexed base vertex. */
    int shift_base = caps.emulate_base_vertex && dr->indexed && base_vertex > 0 &&
                     !((gl_shader *)vs->be)->uses_vertex_id;
    uint32_t want = 0;
    if (l) {
        /* Formats, attribute bindings and divisors follow the input layout alone. */
        int same_layout = draw_shadow.layout == (const void *)l;
        for (uint32_t i = 0; i < l->count; ++i) {
            const r10_element *e = &l->el[i];
            want |= 1u << e->location;
            if (same_layout) continue;
            GLint size; GLenum type; GLboolean norm; int integer;
            vertex_format(e->format, &size, &type, &norm, &integer);
            if (integer) glVertexAttribIFormat(e->location, size, type, e->offset);
            else glVertexAttribFormat(e->location, size, type, norm, e->offset);
            glVertexAttribBinding(e->location, e->slot);
        }
        for (uint32_t slot = 0; slot < R10_VB_SLOTS; ++slot) {
            if (!(l->slot_mask & (1u << slot))) continue;
            r10_resource *vb = st->vb[slot].buf;
            uint32_t stride = st->vb[slot].stride, offset = st->vb[slot].offset;
            int instanced = 0;
            uint32_t step = 1;
            for (uint32_t i = 0; i < l->count; ++i) if (l->el[i].slot == slot && l->el[i].instanced) { instanced = 1; step = l->el[i].step; }
            if (!same_layout) glVertexBindingDivisor(slot, instanced ? step : 0);
            GLuint buffer = 0;
            GLintptr at = 0;
            if (vb) {
                gl_res *g = res_be(vb);
                GLintptr binding_offset = offset;
                if (shift_base && (!instanced || (d->stream_fix && !step))) binding_offset += (GLintptr)base_vertex * stride;
                if (g->dyn && g->dyn->id[g->dyn->slot]) {
                    buffer = g->dyn->id[g->dyn->slot];
                    at = binding_offset;
                    if (g->stale) {
                        uint32_t lo, hi;
                        r10_stream_vertex_range(d, dr, slot, 1, &lo, &hi);
                        dyn_fresh(vb, g, lo, hi);
                        if (!dr->indexed || dr->index_hi != UINT32_MAX) r10_spans_add(&g->dyn->written, lo, hi < vb->desc.width ? hi : vb->desc.width);
                    }
                    g->dyn->used[g->dyn->slot] = d->frame + 1;
                    g->gpu_bound = 1;
                } else if (g->id && !vb->discards) { buffer = g->id; at = binding_offset; g->gpu_bound = 1; }
                else {
                    uint32_t lo, hi;
                    if (d->stream_fix) r10_stream_vertex_range(d, dr, slot, 1, &lo, &hi);
                    else if (instanced) { lo = offset; hi = offset + (dr->first_instance + dr->instances) * stride; }
                    else if (dr->vertex_hi == 0xFFFFFFFFu) { lo = offset; hi = vb->desc.width; }
                    else { lo = offset + dr->vertex_lo * stride; hi = offset + dr->vertex_hi * stride; }
                    uint32_t ring_at = stream_buffer(vb, lo, hi);
                    if (ring_at == UINT32_MAX) { draw_shadow_forget(); return; }
                    if (d->stream_fix) ring_draw_segments |= 1u << (ring_at / RING_SEGMENT);
                    buffer = ring_buffer;
                    at = ring_at + binding_offset;
                }
            }
            if (slot < 16 && draw_shadow.vb[slot] == buffer && draw_shadow.vb_at[slot] == at &&
                draw_shadow.vb_stride[slot] == (GLsizei)stride && draw_shadow.layout) continue;
            glBindVertexBuffer(slot, buffer, at, (GLsizei)stride);
            if (slot < 16) { draw_shadow.vb[slot] = buffer; draw_shadow.vb_at[slot] = at; draw_shadow.vb_stride[slot] = (GLsizei)stride; }
        }
        draw_shadow.layout = l;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        uint32_t bit = 1u << i;
        if ((want & bit) && !(enabled_attribs & bit)) glEnableVertexAttribArray(i);
        if (!(want & bit) && (enabled_attribs & bit)) glDisableVertexAttribArray(i);
    }
    enabled_attribs = want;
    GLenum mode = gl_mode(st->topology);
    if (dr->indexed) {
        r10_resource *ib = st->ib;
        if (!ib) return;
        gl_res *g = res_be(ib);
        int wide = st->ib_format == 42;
        uint32_t isize = wide ? 4 : 2;
        uintptr_t offset = st->ib_offset + (uintptr_t)dr->first * isize;
        GLuint index_buffer = g->id;
        if (g->dyn && g->dyn->id[g->dyn->slot]) {
            index_buffer = g->dyn->id[g->dyn->slot];
            g->dyn->used[g->dyn->slot] = d->frame + 1;
            g->gpu_bound = 1;
            if (g->stale) {
                uint64_t end = offset + (uint64_t)dr->count * isize;
                if (end > ib->desc.width) end = ib->desc.width;
                dyn_fresh(ib, g, (uint32_t)offset, (uint32_t)end);
                r10_spans_add(&g->dyn->written, (uint32_t)offset, (uint32_t)end);
            }
        } else if (!g->id || ib->discards) {
            uint64_t end = offset + (uint64_t)dr->count * isize;
            if (d->stream_fix && end > ib->desc.width) end = ib->desc.width;
            uint32_t at = stream_buffer(ib, (uint32_t)offset, (uint32_t)end);
            if (at == UINT32_MAX) { draw_shadow_forget(); return; }
            if (d->stream_fix) ring_draw_segments |= 1u << (at / RING_SEGMENT);
            index_buffer = ring_buffer;
            offset += at;
        }
        if (draw_shadow.ib != index_buffer) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer); draw_shadow.ib = index_buffer; }
        GLenum type = wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
        if (d->verify_stream) r10_verify_stream(d, dr, gles_stream_visible, 1);
        diag_on_draw(d, vs, ps);
        if (trace_capture) trace_note_draw(d, vs, ps);
        if (shift_base || (caps.emulate_base_vertex && !base_vertex))
            glDrawElementsInstanced(mode, (GLsizei)dr->count, type, (const void *)offset, (GLsizei)dr->instances);
        else
            glDrawElementsInstancedBaseVertex(mode, (GLsizei)dr->count, type, (const void *)offset,
                                              (GLsizei)dr->instances, base_vertex);
        diag_after_draw(d, vs, ps);
    } else {
        if (d->verify_stream) r10_verify_stream(d, dr, gles_stream_visible, 1);
        diag_on_draw(d, vs, ps);
        if (trace_capture) trace_note_draw(d, vs, ps);
        glDrawArraysInstanced(mode, (GLint)dr->first, (GLsizei)dr->count, (GLsizei)dr->instances);
        diag_after_draw(d, vs, ps);
    }
    uint32_t older = ring_draw_segments & ~(1u << ring_segment);
    if (older) {
        /* Allocation crossed a segment mid-draw. Its original fence preceded this draw. */
        for (uint32_t s = 0; s < RING_SEGMENTS; ++s) if (older & (1u << s)) {
            if (ring_fence[s]) glDeleteSync(ring_fence[s]);
            ring_fence[s] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        }
    }
    st->dirty = 0;
    draw_shadow.valid = !draw_shadow_off;
}

/* ------------------------------------------------------------------ clears */
static void clear_prepare(void)
{
    glDisable(GL_SCISSOR_TEST);
    applied.valid = 0;
}

static void gles_clear_rtv(r10_device *d, r10_view *v, const float color[4])
{
    gl_current();
    if (late_clear_add(v, 0, color, 0, 0)) { d->st.dirty |= R10_DIRTY_TARGETS; return; }
    GLuint fbo = view_fbo(&v, 1, NULL);
    if (trace_capture) trace_leave(fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    gpu_timer_frame(d, 0);
    bound_fbo = 0xFFFFFFFFu;
    clear_prepare();
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    float c[4] = { color[0], color[1], color[2], color[3] };
    if (v->fmt->is_int) {
        GLuint u[4] = { (GLuint)color[0], (GLuint)color[1], (GLuint)color[2], (GLuint)color[3] };
        glClearBufferuiv(GL_COLOR, 0, u);
    } else glClearBufferfv(GL_COLOR, 0, c);
    d->st.dirty |= R10_DIRTY_TARGETS | R10_DIRTY_SCISSOR | R10_DIRTY_VIEWPORT;
}

static void gles_clear_dsv(r10_device *d, r10_view *v, uint32_t flags, float depth, uint8_t stencil)
{
    gl_current();
    uint32_t parts = flags & (D3D10_CLEAR_DEPTH | D3D10_CLEAR_STENCIL);
    depth_copy_used(v->res);
    if (parts && late_clear_add(v, parts, NULL, depth, stencil)) { d->st.dirty |= R10_DIRTY_TARGETS; return; }
    GLuint fbo = view_fbo(NULL, 0, v);
    if (trace_capture) trace_leave(fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    gpu_timer_frame(d, 0);
    bound_fbo = 0xFFFFFFFFu;
    clear_prepare();
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    if ((flags & D3D10_CLEAR_DEPTH) && (flags & D3D10_CLEAR_STENCIL) && v->fmt->stencil) glClearBufferfi(GL_DEPTH_STENCIL, 0, depth, stencil);
    else if (flags & D3D10_CLEAR_DEPTH) glClearBufferfv(GL_DEPTH, 0, &depth);
    else if ((flags & D3D10_CLEAR_STENCIL) && v->fmt->stencil) { GLint s = stencil; glClearBufferiv(GL_STENCIL, 0, &s); }
    d->st.dirty |= R10_DIRTY_TARGETS | R10_DIRTY_SCISSOR | R10_DIRTY_VIEWPORT;
}

/* ------------------------------------------------------------------ queries */
typedef struct gl_query { GLuint id; GLsync fence; uint32_t flush_gen; gt_occlusion *worker; } gl_query;
/* A Direct3D flush is needed once until new commands follow: a query ended before the last flush (or swap)
 * polls without flushing again.  Every poll flushed before, ~15 glFlush per frame of the Medical save on the
 * Adreno 735, each one able to end the tiler's render pass. */
static uint32_t flush_gen;
static int gles_query_create(r10_device *d, r10_query *q) { (void)d; q->be = calloc(1, sizeof(gl_query)); return q->be != NULL; }
static void gles_query_destroy(r10_device *d, r10_query *q)
{
    (void)d;
    gl_query *g = (gl_query *)q->be;
    if (!g) return;
    gl_current_preserve_bindings();
    if (g->id) glDeleteQueries(1, &g->id);
    if (g->worker && gt.on) gt_query(gt_x_query_free, g->worker);
    if (g->fence) glDeleteSync(g->fence);
    free(g);
}
static void gles_query_begin(r10_device *d, r10_query *q)
{
    (void)d;
    gl_query *g = (gl_query *)q->be;
    if (q->type != D3D10_QUERY_OCCLUSION && q->type != D3D10_QUERY_OCCLUSION_PREDICATE) return;
    gl_current_preserve_bindings();
    if (gt.on) {
        if (!g->worker && !(g->worker = (gt_occlusion *)calloc(1, sizeof *g->worker))) return;
        gt_query(gt_x_query_begin, g->worker);
        return;
    }
    if (!g->id) glGenQueries(1, &g->id);
    glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, g->id);
}
static void gles_query_end(r10_device *d, r10_query *q)
{
    (void)d;
    gl_query *g = (gl_query *)q->be;
    gl_current_preserve_bindings();
    if ((q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) && g->worker && gt.on && q->issued) {
        ++g->worker->issued;
        gt_query(gt_x_query_end, g->worker);
        g->flush_gen = flush_gen;
        return;
    }
    if ((q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) && g->id && q->issued) {
        glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE);
        g->flush_gen = flush_gen;
        return;
    }
    if (g->fence) glDeleteSync(g->fence);
    g->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    g->flush_gen = flush_gen;
}
static int gles_query_poll_inner(r10_query *q, int flush);
/* Statistics: the poll time goes to "fence status", every flush it asks for to "submits". */
static int gles_query_poll(r10_device *d, r10_query *q, int flush)
{
    uint64_t start = r10_now_ns();
    gl_query *g = (gl_query *)q->be;
    if (flush && g->flush_gen != flush_gen) flush = 0;   /* already flushed since the query ended */
    int done = gles_query_poll_inner(q, flush);
    if (!done && flush) ++flush_gen;
    d->stats.status_us += (uint32_t)((r10_now_ns() - start) / 1000);
    if (!done && flush) ++d->stats.submits;
    return done;
}
static int gles_query_poll_inner(r10_query *q, int flush)
{
    gl_query *g = (gl_query *)q->be;
    gl_current_preserve_bindings();
    if (q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) {
        if (g->worker && gt.on) {
            ++gt.asked;
            if (__atomic_load_n(&g->worker->done, __ATOMIC_ACQUIRE) != g->worker->issued) { ++gt.late; if (flush) glFlush(); return 0; }
            q->samples = __atomic_load_n(&g->worker->any, __ATOMIC_RELAXED) ? 1000 : 0;
            return 1;
        }
        if (!g->id) { q->samples = 1; return 1; }
        GLuint ready = 0;
        glGetQueryObjectuiv(g->id, GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) { if (flush) glFlush(); return 0; }
        GLuint any = 0;
        glGetQueryObjectuiv(g->id, GL_QUERY_RESULT, &any);
        q->samples = any ? 1000 : 0;
        return 1;
    }
    if (q->type == D3D10_QUERY_TIMESTAMP) { q->samples = r10_now_ns(); return 1; }
    if (!g->fence) return 1;
    GLenum r = glClientWaitSync(g->fence, flush ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0);
    if (r == GL_WAIT_FAILED) r10_renderer_failed(r10_renderer_has_presented(), "glClientWaitSync failed for a D3D10 query");
    return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
}

static void gles_flush(r10_device *d) { (void)d; gl_current_preserve_bindings(); glFlush(); ++flush_gen; }

/* ------------------------------------------------------------------ present */
/* Keep GL_TIME_ELAPSED on offscreen work. Spanning the window pass can fault on Mali. */
static GLuint gpu_timer[4];
static enum { TIMER_IDLE, TIMER_RUNNING, TIMER_ENDED, TIMER_DISJOINT } gpu_timer_state[4];
static unsigned gpu_timer_slot;
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_QUERY_RESULT_EXT
#define GL_QUERY_RESULT_EXT 0x8866
#define GL_QUERY_RESULT_AVAILABLE_EXT 0x8867
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif

static void gpu_timer_run(r10_device *d, int end);
static uint32_t gpu_timer_us, gpu_timer_frames;     /* from the worker to the statistics */
static void gpu_timer_x_begin(const void *p) { (void)p; gpu_timer_run(NULL, 0); }
static void gpu_timer_x_end(const void *p) { (void)p; gpu_timer_run(NULL, 1); }
static void gpu_timer_frame(r10_device *d, int end)
{
    if (!gl_query_u64) return;
    if (!gt.on) { gpu_timer_run(d, end); return; }
    static int running;
    if (end) {
        running = 0;
        gt_post(gpu_timer_x_end);
        d->stats.gpu_us += __atomic_exchange_n(&gpu_timer_us, 0, __ATOMIC_RELAXED);
        d->stats.gpu_frames += __atomic_exchange_n(&gpu_timer_frames, 0, __ATOMIC_RELAXED);
    } else if (!running) { running = 1; gt_post(gpu_timer_x_begin); }
}
static void gpu_timer_run(r10_device *d, int end)
{
    if (!gpu_timer[0]) (glGenQueries)(4, gpu_timer);
    unsigned s = gpu_timer_slot & 3;
    if (end) {
        if (gpu_timer_state[s] == TIMER_RUNNING) {
            (glEndQuery)(GL_TIME_ELAPSED_EXT);
            gpu_timer_state[s] = TIMER_ENDED;
        }
        /* the oldest slot: four frames back */
        unsigned o = (gpu_timer_slot + 1) & 3;
        if (gpu_timer_state[o] != TIMER_IDLE) {
            GLuint available = 0;
            (glGetQueryObjectuiv)(gpu_timer[o], GL_QUERY_RESULT_AVAILABLE_EXT, &available);
            GLint disjoint = 0;
            (glGetIntegerv)(GL_GPU_DISJOINT_EXT, &disjoint);
            if (disjoint) {
                /* Reading the flag clears it. Invalidate every result that could span the clock change. */
                for (unsigned i = 0; i < sizeof gpu_timer_state / sizeof *gpu_timer_state; ++i)
                    if (gpu_timer_state[i] == TIMER_ENDED) gpu_timer_state[i] = TIMER_DISJOINT;
            }
            if (available) {
                if (gpu_timer_state[o] == TIMER_ENDED) {
                    GLuint64 ns = 0;
                    gl_query_u64(gpu_timer[o], GL_QUERY_RESULT_EXT, &ns);
                    /* Some Mali and Adreno drivers also return invalid durations without the flag. */
                    if (ns && ns < 1000000000ull) {
                        if (d) { d->stats.gpu_us += (uint32_t)(ns / 1000); ++d->stats.gpu_frames; }
                        else { __atomic_add_fetch(&gpu_timer_us, (uint32_t)(ns / 1000), __ATOMIC_RELAXED); __atomic_add_fetch(&gpu_timer_frames, 1, __ATOMIC_RELAXED); }
                    }
                }
                gpu_timer_state[o] = TIMER_IDLE;
            }
        }
        ++gpu_timer_slot;
    } else if (gpu_timer_state[s] == TIMER_IDLE) {
        (glBeginQuery)(GL_TIME_ELAPSED_EXT, gpu_timer[s]);
        gpu_timer_state[s] = TIMER_RUNNING;
    }
}

static GLuint whole_upscale(gl_res *g, uint32_t sw, uint32_t sh, uint32_t w, uint32_t h);
static uint32_t gles_present(r10_device *d, r10_resource *bb, uint32_t interval)
{
    (void)interval;
    gl_current();
    late_clears_now();
    gpu_timer_frame(d, 1);
    if (trace_capture) trace_finish_frame(bb);
    if (!follow_window()) { diag_present_frame(); return DXGI_STATUS_OCCLUDED_; }
    gl_res *g = res_be(bb);
    EGLint w = 0, h = 0;
    if (gt.on) { w = __atomic_load_n(&gt.width, __ATOMIC_RELAXED); h = __atomic_load_n(&gt.height, __ATOMIC_RELAXED); }   /* after the last swap */
    else {
        eglQuerySurface(egl_display, egl_surface, EGL_WIDTH, &w);
        eglQuerySurface(egl_display, egl_surface, EGL_HEIGHT, &h);
    }
    int32_t x, y, vw, vh;
    r10_fit(bb->desc.width, bb->desc.height, (uint32_t)w, (uint32_t)h, &x, &y, &vw, &vh);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisablei(GL_BLEND, 0); glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GLuint picture = whole_upscale(g, bb->desc.width, bb->desc.height, (uint32_t)vw, (uint32_t)vh);
    if (!picture) picture = g->id;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    bound_fbo = 0xFFFFFFFFu;
    applied.valid = 0;
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(x, y, vw, vh);
    glUseProgram(present_program);
    glUniform4f(present_rect_loc, 0, 0, 1, 1);
    float curve[24];
    r10_gamma_curve(curve);
    glUniform4fv(present_curve_loc, 6, curve);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    glBindSampler(0, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    pictures_end(d);
    if (gt.on) gt_publish(1);
    r10_pace_frame("gles", egl_surface != EGL_NO_SURFACE && egl_vsync_paced);
    /* The limiter sleeps inside void_blocking_begin, which gives up the guest machine, and threads.c
     * then releases the GL context of this thread. A swap without it current is EGL_BAD_SURFACE: the
     * frame was lost and the window surface recreated on most frames at the FPS cap. */
    gl_current();
    uint64_t swap_start = r10_now_ns();
    EGLint e = EGL_SUCCESS;
    EGLBoolean swapped;
    if (gt.on) swapped = (e = gt_present(d->frame)) == EGL_SUCCESS;   /* the swap is recorded; an error is that of an earlier one */
    else {
        void_machine_lend_begin();
        swapped = eglSwapBuffers(egl_display, egl_surface);
        if (swapped) r10_note_present();
        void_machine_lend_end();
        if (!swapped) e = eglGetError();
    }
    d->stats.wait_us += (uint32_t)((r10_now_ns() - swap_start) / 1000);
    if (!swapped) {
        R10_LOG("GLES: eglSwapBuffers failed %04X", e);
        /* The launcher's renderer failure policy (r10_failure.c): a lost context ends the start. */
        if (e == EGL_CONTEXT_LOST) r10_renderer_failed(1, "eglSwapBuffers: EGL_CONTEXT_LOST");
        egl_window_serial = 0xFFFFFFFFu;
    }
    ring_next_segment();
    ++flush_gen;   /* the swap flushed the frame */
    report_program_reuse(d->frame);
    if (__atomic_load_n(&gl_journal_dirty, __ATOMIC_RELAXED) &&
        r10_now_ns() - __atomic_load_n(&gl_journal_flush_at, __ATOMIC_RELAXED) >= 5000000000ull)
        r10_gles_journal_pause();
    GLenum gl_error = gt.on ? 0 : glGetError();
    if (gl_error) {
        static unsigned logged;
        if (logged++ < 32) R10_LOG("GLES: error %04X during frame %llu", gl_error, (unsigned long long)d->frame);
    }
    if (gt.on) gt_stats();
    d->st.dirty = R10_DIRTY_ALL;
    diag_present_frame();
    return 0;
}

static uint8_t *gles_read_region(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)d;
    uint32_t lw, lh, ld;
    if (r->desc.dim != R10_DIM_TEXTURE2D || sub >= r->subresources || r->fmt->kind != R10_FMT_COLOR || r->fmt->bytes != 4 ||
        r->fmt->block != 1 || r->desc.samples > 1)
        return NULL;
    r10_subresource_size(r, sub, &lw, &lh, &ld);
    if (!w || !h || x >= lw || y >= lh || w > lw - x || h > lh - y) return NULL;
    gl_current();
    late_clears_of(r);
    depth_copy_used(r);
    uint8_t *out = (uint8_t *)malloc((size_t)w * h * 4);
    if (out && !read_texture_box(r, sub, x, y, w, h, out, w * 4)) { free(out); return NULL; }
    return out;
}

static void gles_layout_destroy(r10_device *d, r10_layout *l)
{
    (void)d;
    /* A subsequent layout can reuse this address for different formats and divisors. */
    if (draw_shadow.layout == l) draw_shadow.layout = NULL;
}
static void gles_state_destroy(r10_device *d, r10_state_object *s)
{
    (void)d;
    if (applied.blend == s) applied.blend = NULL, applied.valid = 0;
    if (applied.depth == s) applied.depth = NULL, applied.valid = 0;
    if (applied.raster == s) applied.raster = NULL, applied.valid = 0;
}

/* ------------------------------------------------------------------ AMD FSR1 */
/* The render scale draws the scene's tonemap into the top-left sw x sh of the back buffer; EASU upscales it
 * into a texture of the back buffer's size, RCAS sharpens that back into the back buffer before the HUD. */
static GLuint fsr_easu_program, fsr_rcas_program, fsr_fbo, fsr_temp;
static GLint fsr_easu_con[4], fsr_rcas_con;
static uint32_t fsr_w, fsr_h;
static int fsr_failed;

static int fsr_prepare_run(void);
static void fsr_prepare_call(void *ok) { *(int *)ok = fsr_prepare_run(); }
static int fsr_prepare(void)
{
    if (fsr_easu_program) return 1;
    int ok = 0;
    gt_call(fsr_prepare_call, &ok);
    return ok;
}
static int fsr_prepare_run(void)
{
    if (fsr_easu_program) return 1;
    if (fsr_failed) return 0;
    GLuint easu = compile(GL_FRAGMENT_SHADER, r10_fsr_easu_es, "FSR1 EASU");
    GLuint rcas = compile(GL_FRAGMENT_SHADER, r10_fsr_rcas_es, "FSR1 RCAS");
    GLuint pe = easu ? link_program(present_vs, easu, "FSR1 EASU program", NULL) : 0;
    GLuint pr = rcas ? link_program(present_vs, rcas, "FSR1 RCAS program", NULL) : 0;
    if (easu) glDeleteShader(easu);
    if (rcas) glDeleteShader(rcas);
    if (!pe || !pr) {
        if (pe) glDeleteProgram(pe);
        if (pr) glDeleteProgram(pr);
        fsr_failed = 1;
        R10_LOG("GLES: FSR1 unavailable; the render scale stretches the scene bilinearly");
        return 0;
    }
    static const char *names[4] = { "con0", "con1", "con2", "con3" };
    for (int i = 0; i < 4; ++i) fsr_easu_con[i] = glGetUniformLocation(pe, names[i]);
    fsr_rcas_con = glGetUniformLocation(pr, "con0");
    glUseProgram(pe); glUniform1i(glGetUniformLocation(pe, "src"), 0);
    glUseProgram(pr); glUniform1i(glGetUniformLocation(pr, "src"), 0);
    glGenFramebuffers(1, &fsr_fbo);
    fsr_easu_program = pe;
    fsr_rcas_program = pr;
    R10_LOG("GLES: FSR1 EASU/RCAS ready");
    return 1;
}

/* ------------------------------------------------------------------ Snapdragon GSR 1 */
/* The scene's region of the back buffer is copied into a texture of its own size - its clamp then ends the twelve taps at
 * the scene's edge - and one pass upscales that over the whole back buffer before the HUD. */
static GLuint sgsr_program, sgsr_fbo, sgsr_scene;
static GLint sgsr_input, sgsr_output;
static uint32_t sgsr_w, sgsr_h;
static int sgsr_failed, sgsr_srgb;

static int sgsr_prepare_run(void);
static void sgsr_prepare_call(void *ok) { *(int *)ok = sgsr_prepare_run(); }
static int sgsr_prepare(void)
{
    if (sgsr_program) return 1;
    int ok = 0;
    gt_call(sgsr_prepare_call, &ok);
    return ok;
}
static int sgsr_prepare_run(void)
{
    if (sgsr_program) return 1;
    if (sgsr_failed) return 0;
    GLuint fs = compile(GL_FRAGMENT_SHADER, r10_sgsr1_es, "SGSR1");
    GLuint p = fs ? link_program(present_vs, fs, "SGSR1 program", NULL) : 0;
    if (fs) glDeleteShader(fs);
    if (!p) {
        sgsr_failed = 1;
        R10_LOG("GLES: SGSR1 unavailable; the render scale stretches the scene bilinearly");
        return 0;
    }
    sgsr_input = glGetUniformLocation(p, "ViewportInfo[0]");
    sgsr_output = glGetUniformLocation(p, "OutputInfo");
    glUseProgram(p); glUniform1i(glGetUniformLocation(p, "ps0"), 0);
    glGenFramebuffers(1, &sgsr_fbo);
    sgsr_program = p;
    R10_LOG("GLES: SGSR1 ready");
    return 1;
}

/* Scale into the other backing of the swap-chain buffer. A copy to a small
 * texture followed by a filtered blit back serializes the Mali render passes.
 * Keep the two FBOs alive and publish the completed texture to every view
 * before the HUD draws. No change of the D3D resource's identity or extent. */
static GLuint linear_program;
static GLint linear_rect;
static int linear_failed;
static void prepare_linear(void *unused)
{
    (void)unused;
    static const char fs_text[] =
        "#version 320 es\n"
        "precision highp float;\n"
        "layout(binding=0) uniform highp sampler2D sourceImage;\n"
        "uniform vec4 rect;\n"
        "layout(location=0) out vec4 result;\n"
        "void main(){ vec2 p=min(gl_FragCoord.xy*rect.xy,rect.zw);"
        "result=textureLod(sourceImage,p,0.0); }\n";
    GLuint fs = compile(GL_FRAGMENT_SHADER, fs_text, "bilinear scene");
    if (fs) {
        linear_program = link_program(present_vs, fs, "bilinear scene", NULL);
        glDeleteShader(fs);
    }
    if (linear_program) linear_rect = glGetUniformLocation(linear_program, "rect");
    else linear_failed = 1;
}

static int linear_scene(r10_resource *bb, gl_res *g, uint32_t sw, uint32_t sh)
{
    if (!g->views || g->target != GL_TEXTURE_2D || g->internal != GL_RGBA8 || bb->desc.mips != 1) return 0;
    if (!linear_program && !linear_failed) gt_call(prepare_linear, NULL);
    if (!linear_program) return 0;
    uint32_t w = bb->desc.width, h = bb->desc.height;
    if (!g->scaled) {
        glGenTextures(1, &g->scaled);
        if (!g->scaled) return 0;
        glBindTexture(GL_TEXTURE_2D, g->scaled);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)w, (GLsizei)h);
        R10_LOG("GLES: single-pass bilinear scene %ux%u -> %ux%u", sw, sh, w, h);
    }
    int zero = 0;
    GLenum target = GL_TEXTURE_2D, color = GL_COLOR_ATTACHMENT0;
    GLuint fbo = fbo_for(&g->scaled, &zero, &zero, &target, 1, 0, 0, 0, 0, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisablei(GL_BLEND, 0); glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &color);
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    glBindTexture(GL_TEXTURE_2D, g->id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUseProgram(linear_program);
    glUniform4f(linear_rect, (float)sw / ((float)w * w), (float)sh / ((float)h * h),
                ((float)sw - 0.5f) / w, ((float)sh - 0.5f) / h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    bound_fbo = 0xFFFFFFFFu;
    applied.valid = 0;
    GLuint previous = g->id;
    g->id = g->scaled;
    g->scaled = previous;
    for (gl_view *view = g->views; view; view = view->next) view->tex = g->id;
    return 1;
}

static int scene_upscale(r10_device *d, r10_resource *bb, uint32_t sw, uint32_t sh, int bilinear)
{
    if (!bilinear && !sgsr_prepare()) return 0;
    if (!bb) return 1;
    if (trace_capture && trace_pass.open) trace_emit();
    gl_res *g = res_be(bb);
    uint32_t w = bb->desc.width, h = bb->desc.height;
    if (!g || !g->id || sw > w || sh > h) return 0;
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    if (bilinear && linear_scene(bb, g, sw, sh)) {
        /* Rebind the swapped target and restore the guest viewport even
         * when the first HUD draw reuses the scene's pipeline. */
        d->st.dirty = R10_DIRTY_ALL;
        return 1;
    }
    int srgb = g->internal == GL_SRGB8_ALPHA8;
    if (sgsr_w != sw || sgsr_h != sh || sgsr_srgb != srgb) {
        if (sgsr_scene) glDeleteTextures(1, &sgsr_scene);
        glGenTextures(1, &sgsr_scene);
        glBindTexture(GL_TEXTURE_2D, sgsr_scene);
        glTexStorage2D(GL_TEXTURE_2D, 1, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, (GLsizei)sw, (GLsizei)sh);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        sgsr_w = sw; sgsr_h = sh; sgsr_srgb = srgb;
    }
    if (!copy_blit() || srgb || !blit_texture(g->id, 0, 0, 0, sgsr_scene, 0, 0, 0, (GLsizei)sw, (GLsizei)sh, (GLsizei)sw, (GLsizei)sh, 1, g->internal))
        glCopyImageSubData(g->id, GL_TEXTURE_2D, 0, 0, 0, 0, sgsr_scene, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)sw, (GLsizei)sh, 1);
    if (bilinear) {
        /* Source and destination cannot overlap. The scene copy also keeps
         * filtering at the right/bottom edges inside the rendered pixels. */
        return blit_texture(sgsr_scene, 0, 0, 0, g->id, 0, 0, 0, (GLsizei)sw, (GLsizei)sh,
                            (GLsizei)w, (GLsizei)h, 1, g->internal);
    }
    uint32_t con[8];
    r10_sgsr_constants(con, (float)sw, (float)sh, (float)w, (float)h);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisablei(GL_BLEND, 0); glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sgsr_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->id, 0);
    static const GLenum old = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &old);   /* the triangle covers all of it */
    glBindTexture(GL_TEXTURE_2D, sgsr_scene);
    glUseProgram(sgsr_program);
    float f[8];
    memcpy(f, con, sizeof f);
    glUniform4fv(sgsr_input, 1, f);
    glUniform4fv(sgsr_output, 1, f + 4);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    bound_fbo = 0xFFFFFFFFu;
    applied.valid = 0;
    d->st.dirty = R10_DIRTY_ALL;
    return 1;
}

static int gles_upscale(r10_device *d, int mode, r10_resource *bb, uint32_t sw, uint32_t sh, float sharpness)
{
    if (!bb && mode == R10_UPSCALE_BILINEAR) return 1;
    gl_current();
    late_clears_now();
    if (mode == R10_UPSCALE_SGSR1 || mode == R10_UPSCALE_BILINEAR)
        return scene_upscale(d, bb, sw, sh, mode == R10_UPSCALE_BILINEAR);
    if (mode != R10_UPSCALE_FSR1 || !fsr_prepare()) return 0;
    if (!bb) return 1;
    /* Capture the last game pass before EASU rewrites the back buffer. */
    if (trace_capture && trace_pass.open) trace_emit();
    gl_res *g = res_be(bb);
    if (!g || !g->id) return 0;
    uint32_t w = bb->desc.width, h = bb->desc.height;
    if (fsr_w != w || fsr_h != h) {
        if (fsr_temp) glDeleteTextures(1, &fsr_temp);
        glGenTextures(1, &fsr_temp);
        glBindTexture(GL_TEXTURE_2D, fsr_temp);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)w, (GLsizei)h);
        fsr_w = w; fsr_h = h;
    }
    uint32_t easu[16], rcas[4];
    r10_fsr_constants(easu, rcas, (float)sw, (float)sh, (float)w, (float)h, (float)w, (float)h, sharpness);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisablei(GL_BLEND, 0); glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    /* EASU: back buffer region -> temporary texture */
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fsr_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fsr_temp, 0);
    glBindTexture(GL_TEXTURE_2D, g->id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUseProgram(fsr_easu_program);
    for (int i = 0; i < 4; ++i) glUniform4uiv(fsr_easu_con[i], 1, easu + 4 * i);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    /* RCAS: temporary texture -> back buffer */
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->id, 0);
    glBindTexture(GL_TEXTURE_2D, fsr_temp);
    glUseProgram(fsr_rcas_program);
    glUniform4uiv(fsr_rcas_con, 1, rcas);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    bound_fbo = 0xFFFFFFFFu;
    applied.valid = 0;
    d->st.dirty = R10_DIRTY_ALL;
    return 1;
}

/* ------------------------------------------------------------------ for r10_scene_dirty.c */
int r10_gles_mali(void) { return caps.mali; }
const uint8_t *r10_gles_constants(r10_resource *cb)
{
    const gl_res *g = (const gl_res *)cb->be;
    return !g ? NULL : g->data ? g->data : r10_buffer_shadow(cb);
}
const uint8_t *r10_gles_static_bytes(r10_resource *vb)
{
    const gl_res *g = (const gl_res *)vb->be;
    if (!g || g->data || g->dyn) return NULL;
    return gt.on && __atomic_load_n(&gt.tail, __ATOMIC_ACQUIRE) < g->bytes_after ? NULL : g->bytes;   /* a write still waits for the worker */
}
static uint8_t *pair_bytes;
int r10_gles_pair_read(r10_resource *a, r10_resource *b)
{
    if (pair_bytes) return -1;
    size_t bytes = (size_t)a->desc.width * a->desc.height * 16;
    if (!(pair_bytes = (uint8_t *)malloc(2 * bytes))) return -1;
    static GLuint fbo;
    GLint read = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (!fbo) glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    for (int i = 0; i < 2; ++i) {
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ((gl_res *)(i ? b : a)->be)->id, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, (GLsizei)a->desc.width, (GLsizei)a->desc.height, GL_RGBA, GL_FLOAT, pair_bytes + (size_t)i * bytes);
    }
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    GLenum e = glGetError();
    if (!e) return 0;
    static int logged;
    if (!logged++) R10_LOG("[scene-dirty] GLES read error %04X", e);
    free(pair_bytes);
    pair_bytes = NULL;
    return -1;
}
const uint8_t *r10_gles_pair_ready(int ticket) { (void)ticket; return pair_bytes; }
void r10_gles_pair_free(int ticket) { (void)ticket; free(pair_bytes); pair_bytes = NULL; }

/* ------------------------------------------------------------------ the whole picture at present */
/* As in r10_vulkan.c: a game picture smaller than the window (setting "Game resolution"), HUD included, enlarged to its size in
 * the window by the chosen upscaler; the present pass then draws it one to one. 0 = none, the pass stretches the back buffer.
 * The caller has switched the tests and blending off and binds its own framebuffer afterwards. */
static GLuint whole_out, whole_easu;
static uint32_t whole_w, whole_h;
static int whole_srgb;

static GLuint whole_texture(uint32_t w, uint32_t h, int srgb)
{
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, (GLsizei)w, (GLsizei)h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return t;
}

static int whole_pass(GLuint fbo, GLuint to, GLuint from)   /* the program and its constants are set */
{
    static const GLenum old = GL_COLOR_ATTACHMENT0;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to, 0);
    static GLuint complete[2];         /* asked once for each texture: the answer would make the game wait for the worker in every picture */
    GLuint *known = &complete[whole_easu == to];
    int ok = (gt.on && *known == to) || glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    *known = ok ? to : 0;
    if (ok) {
        glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &old);
        glBindTexture(GL_TEXTURE_2D, from);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    return ok;
}

static GLuint whole_upscale(gl_res *g, uint32_t sw, uint32_t sh, uint32_t w, uint32_t h)
{
    static int failed, reported;
    int mode = r10_picture_upscaler(sw, sh, w, h);
    if (mode != R10_UPSCALE_FSR1 && mode != R10_UPSCALE_SGSR1) mode = 0;
    int fsr = mode == R10_UPSCALE_FSR1, srgb = g->internal == GL_SRGB8_ALPHA8;
    int use = mode && mode != failed;
    if (whole_out && (!use || whole_w != w || whole_h != h || whole_srgb != srgb || !whole_easu != !fsr)) {
        glDeleteTextures(1, &whole_out);
        if (whole_easu) glDeleteTextures(1, &whole_easu);
        whole_out = whole_easu = 0;
        reported = 0;
    }
    if (!use) { reported = 0; return 0; }
    int ok = fsr ? fsr_prepare() : sgsr_prepare();
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    if (ok && !whole_out) {
        whole_out = whole_texture(w, h, srgb);
        if (fsr) whole_easu = whole_texture(w, h, srgb);
        whole_w = w; whole_h = h; whole_srgb = srgb;
    }
    if (ok) {
        glBindTexture(GL_TEXTURE_2D, g->id);   /* the game's draws use sampler objects, never these */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glViewport(0, 0, (GLsizei)w, (GLsizei)h);
        if (fsr) {
            uint32_t easu[16], rcas[4];
            r10_fsr_constants(easu, rcas, (float)sw, (float)sh, (float)sw, (float)sh, (float)w, (float)h, 0.2f);
            glUseProgram(fsr_easu_program);
            for (int i = 0; i < 4; ++i) glUniform4uiv(fsr_easu_con[i], 1, easu + 4 * i);
            ok = whole_pass(fsr_fbo, whole_easu, g->id);
            glUseProgram(fsr_rcas_program);
            glUniform4uiv(fsr_rcas_con, 1, rcas);
            ok = ok && whole_pass(fsr_fbo, whole_out, whole_easu);
        } else {
            uint32_t con[8];
            float f[8];
            r10_sgsr_constants(con, (float)sw, (float)sh, (float)w, (float)h);
            memcpy(f, con, sizeof f);
            glUseProgram(sgsr_program);
            glUniform4fv(sgsr_input, 1, f);
            glUniform4fv(sgsr_output, 1, f + 4);
            ok = whole_pass(sgsr_fbo, whole_out, g->id);
        }
    }
    if (reported != mode) R10_LOG("GLES: %s of the whole picture %ux%u -> %ux%u%s", fsr ? "FSR1" : "SGSR1", sw, sh, w, h, ok ? "" : ": FAILED, stretched");
    reported = mode;
    if (ok) return whole_out;
    failed = mode;
    return 0;
}

r10_backend r10_gles_backend = {
    "OpenGL ES", gles_init, gles_shutdown, 0,
    gles_resource_create, gles_resource_destroy, gles_resource_update, gles_resource_read, gles_copy, gles_resolve,
    gles_generate_mips, gles_view_create, gles_view_destroy, gles_sampler_create, gles_sampler_destroy, gles_shader_create,
    gles_shader_destroy, gles_layout_destroy, gles_state_destroy, gles_clear_rtv, gles_clear_dsv, gles_draw,
    gles_query_create, gles_query_destroy, gles_query_begin, gles_query_end, gles_query_poll, gles_flush, gles_present,
    gles_read_region, gles_upscale,
    format_usable, 0, gles_resource_store, NULL, NULL, gles_warm_progress,
};
