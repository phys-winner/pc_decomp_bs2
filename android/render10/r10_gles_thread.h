/* GL calls of r10_gles.c on a host thread of their own (BIOSHOCK_R10_GLES_WORKER, 0 = off: every call runs at once on the game's
 * thread as before; 1 = on; 2 = on, and the GPU is never more than a picture behind: gt_present). Included by r10_gles.c only, behind its context variables.
 *
 * The game's thread writes each GL call with its arguments into a ring; the worker owns the EGL context and runs them in the same
 * order. Rules:
 * - Same calls, same order, same arguments: arrays are copied into the ring, large uploads into memory of their own.
 * - Persistently mapped buffers are written by the game's thread as before. What keeps it from overwriting bytes that the GPU still
 *   reads are the fences, and a fence that the worker has not reached yet counts as not signalled.
 * - Results: names come from prepared pools, fences and occlusion queries are polled by the worker and published, the few bindings
 *   that the renderer asks GL for are remembered here, everything else (program builds, mappings, read-backs) waits for the worker
 *   (gt_call). While gt_call runs its function on the worker, gt.on is 0 there, so that the same source calls GL directly.
 * - The shader and program functions are not recorded at all: they run inside gt_call or on the background program worker, which has
 *   a context of its own.
 * - The game's thread is at most GT_AHEAD pictures ahead of the last finished eglSwapBuffers. */
#include <linux/futex.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

extern void void_native_worker_offload_begin(void);    /* threads.c: big cores beside the guest core */
extern void void_native_worker_affinity_end(void);

#define GT_BYTES (4u << 20)
#define GT_MASK (GT_BYTES - 1u)
#define GT_AHEAD 1u
#define GT_WAKE (24u << 10)             /* bytes recorded before a sleeping worker is woken inside a picture */
#define GT_UPLOAD_MAX (48u << 20)       /* bytes of uploads waiting for the worker */

typedef struct gt_fence { struct gt_fence *next; GLsync sync; int state, listed; } gt_fence;      /* state: 1 signalled, 2 failed */
typedef struct gt_occlusion { struct gt_occlusion *next; GLuint id; uint32_t issued, ended, done; GLuint any; int listed; } gt_occlusion;
typedef struct gt_pool { GLuint name[2][256]; unsigned left; int ready, asked, side; void (*gen)(GLsizei, GLuint *); } gt_pool;

static struct {
    int on;                             /* 1: record. 0: call GL at once (off, or the worker runs a gt_call function) */
    int started, stop, failed;
    pthread_t thread;
    uint8_t *ring;
    uint64_t rec, published, woken, tail_seen;             /* the recording side */
    uint64_t frames, waited_ns, waits, calls, max_queue, stat_frames, stat_at, late, asked;
    int pace;
    int scissor;
    GLuint draw_fbo, read_fbo;
    _Alignas(64) uint64_t head;                            /* written by the recorder */
    _Alignas(64) uint64_t tail;                            /* written by the worker */
    uint64_t frames_done, frames_drawn, upload_bytes, busy_ns, swap_ns;
    int32_t width, height, swap_error;
    _Alignas(64) uint32_t asleep;
    uint32_t waiting, event;
    gt_fence *fences, **fences_end;                        /* the worker's lists, oldest first */
    gt_occlusion *queries, **queries_end;
    struct { GLsync sync; uint64_t number; } picture[8];   /* swaps whose drawing the GPU has not finished */
    unsigned picture_in, picture_out;
} gt;

static void gt_futex_wait(uint32_t *word, uint32_t value, long ms)
{
    struct timespec limit = { ms / 1000, (ms % 1000) * 1000000 };
    syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, value, &limit, NULL, 0);
}
static void gt_futex_wake(uint32_t *word) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }

/* ---- recording side */
static void gt_publish(int wake)
{
    __atomic_store_n(&gt.head, gt.rec, __ATOMIC_RELEASE);
    gt.published = gt.rec;
    if (!wake && gt.rec - gt.woken < GT_WAKE) return;
    gt.woken = gt.rec;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&gt.asleep, __ATOMIC_RELAXED)) {
        __atomic_store_n(&gt.asleep, 0, __ATOMIC_RELAXED);
        gt_futex_wake(&gt.asleep);
    }
}

enum { GT_FOR_TAIL, GT_FOR_FRAME, GT_FOR_FLAG, GT_FOR_UPLOADS, GT_FOR_GPU };
static int gt_reached(int what, const void *at, uint64_t value)
{
    switch (what) {
    case GT_FOR_TAIL: return __atomic_load_n(&gt.tail, __ATOMIC_ACQUIRE) >= value;
    case GT_FOR_FRAME: return __atomic_load_n(&gt.frames_done, __ATOMIC_ACQUIRE) >= value;
    case GT_FOR_GPU: return __atomic_load_n(&gt.frames_drawn, __ATOMIC_ACQUIRE) >= value;
    case GT_FOR_UPLOADS: return __atomic_load_n(&gt.upload_bytes, __ATOMIC_ACQUIRE) <= value;
    default: return __atomic_load_n((const int *)at, __ATOMIC_ACQUIRE) != 0;
    }
}

/* Everything recorded must be published before. 0 only after `limit_ms`. */
static int gt_wait(int what, const void *at, uint64_t value, long limit_ms)
{
    if (gt_reached(what, at, value)) return 1;
    uint64_t start = r10_now_ns();
    int done = 0;
    for (int spin = 0; spin < 64 && !done; ++spin) {
        for (int i = 0; i < 32; ++i) __asm__ volatile("yield");
        done = gt_reached(what, at, value);
    }
    if (!done) {
        void_machine_lend_begin();       /* the audio producer may render meanwhile (threads.c, Loans) */
        for (;;) {
            uint32_t event = __atomic_load_n(&gt.event, __ATOMIC_ACQUIRE);
            __atomic_store_n(&gt.waiting, 1, __ATOMIC_SEQ_CST);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if ((done = gt_reached(what, at, value)) != 0) break;
            if (__atomic_load_n(&gt.asleep, __ATOMIC_RELAXED)) {        /* it polls the GPU while `waiting` is set */
                __atomic_store_n(&gt.asleep, 0, __ATOMIC_RELAXED);
                gt_futex_wake(&gt.asleep);
            }
            if (r10_now_ns() - start > (uint64_t)limit_ms * 1000000ull) break;
            gt_futex_wait(&gt.event, event, 50);
        }
        __atomic_store_n(&gt.waiting, 0, __ATOMIC_RELAXED);
        void_machine_lend_end();
    }
    gt.waited_ns += r10_now_ns() - start;
    ++gt.waits;
    return done;
}

static void gt_drain(void)
{
    gt_publish(1);
    while (!gt_wait(GT_FOR_TAIL, NULL, gt.rec, 10000)) R10_LOG("GLES worker: a wait of 10 s goes on");
}

/* Room for one call: the function that runs it and its arguments. They are filled in by the caller before the next gt_push / gt_publish. */
static inline void *gt_push(void (*run)(const void *), uint32_t bytes)
{
    uint32_t size = 8u + ((bytes + 7u) & ~7u);
    if (gt.rec - gt.published >= 4096u) gt_publish(0);
    uint32_t at = (uint32_t)gt.rec & GT_MASK, rest = GT_BYTES - at;
    uint32_t need = size > rest ? size + rest : size;
    if (__builtin_expect(gt.rec + need - gt.tail_seen > GT_BYTES, 0)) {
        gt.tail_seen = __atomic_load_n(&gt.tail, __ATOMIC_ACQUIRE);
        if (gt.rec + need - gt.tail_seen > GT_BYTES) {
            gt_publish(1);
            while (!gt_wait(GT_FOR_TAIL, NULL, gt.rec + need - GT_BYTES, 10000)) R10_LOG("GLES worker: ring full for 10 s");
            gt.tail_seen = __atomic_load_n(&gt.tail, __ATOMIC_ACQUIRE);
        }
    }
    if (size > rest) {                  /* a call never wraps */
        *(uint64_t *)(gt.ring + at) = (uint64_t)(rest / 8u) << 48;
        gt.rec += rest;
        at = 0;
    }
    *(uint64_t *)(gt.ring + at) = (uint64_t)(uintptr_t)run | (uint64_t)(size / 8u) << 48;
    gt.rec += size;
    return gt.ring + at + 8;
}

/* `run(arg)` on the worker while this thread waits: anything that needs an answer from GL. */
typedef struct { void (*run)(void *); void *arg; } gt_call_args;
static void gt_x_call(const void *p)
{
    const gt_call_args *a = (const gt_call_args *)p;
    gt.on = 0;
    a->run(a->arg);
    gt.on = 1;
}
static void gt_call(void (*run)(void *), void *arg)
{
    if (!gt.on) { run(arg); return; }
    gt_call_args *a = (gt_call_args *)gt_push(gt_x_call, sizeof *a);
    a->run = run; a->arg = arg;
    ++gt.calls;
    gt_drain();
}

/* A function that calls only unrecorded GL, run later on the worker. */
static void gt_post(void (*run)(const void *)) { (void)gt_push(run, 0); }

/* ---- worker side */
static void gt_signal(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&gt.waiting, __ATOMIC_RELAXED)) return;
    __atomic_add_fetch(&gt.event, 1, __ATOMIC_RELEASE);
    gt_futex_wake(&gt.event);
}

/* Publishes what the GPU has finished; waits up to `ns` for the oldest fence. */
static void gt_poll(uint64_t ns)
{
    int news = 0;
    while (gt.picture_in != gt.picture_out) {
        unsigned i = gt.picture_out & 7u;
        GLenum r = (glClientWaitSync)(gt.picture[i].sync, ns ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, ns);
        ns = 0;
        if (r == GL_TIMEOUT_EXPIRED) break;
        (glDeleteSync)(gt.picture[i].sync);
        __atomic_store_n(&gt.frames_drawn, gt.picture[i].number, __ATOMIC_RELEASE);
        ++gt.picture_out;
        news = 1;
    }
    while (gt.fences) {
        gt_fence *f = gt.fences;
        /* A flush in the middle of a picture would end the tiler's render pass: only when the game's thread waits. */
        GLenum r = (glClientWaitSync)(f->sync, ns ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, ns);
        if (r == GL_TIMEOUT_EXPIRED) break;
        ns = 0;
        gt.fences = f->next;
        if (!gt.fences) gt.fences_end = &gt.fences;
        f->listed = 0;
        __atomic_store_n(&f->state, r == GL_WAIT_FAILED ? 2 : 1, __ATOMIC_RELEASE);
        news = 1;
    }
    while (gt.queries) {
        gt_occlusion *q = gt.queries;
        GLuint ready = 0, any = 0;
        (glGetQueryObjectuiv)(q->id, GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) break;
        (glGetQueryObjectuiv)(q->id, GL_QUERY_RESULT, &any);
        gt.queries = q->next;
        if (!gt.queries) gt.queries_end = &gt.queries;
        q->listed = 0;
        __atomic_store_n(&q->any, any, __ATOMIC_RELAXED);
        __atomic_store_n(&q->done, q->ended, __ATOMIC_RELEASE);
        news = 1;
    }
    if (news) gt_signal();
}

static void *gt_main(void *arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "gl-worker");
    EGLSurface s = egl_surface != EGL_NO_SURFACE ? egl_surface : egl_pbuffer;
    if (!eglMakeCurrent(egl_display, s, s, egl_context)) {
        R10_LOG("GLES worker: eglMakeCurrent failed %04X", eglGetError());
        __atomic_store_n(&gt.started, -1, __ATOMIC_RELEASE);
        return NULL;
    }
    (glGetIntegerv)(GL_DRAW_FRAMEBUFFER_BINDING, (GLint *)&gt.draw_fbo);
    (glGetIntegerv)(GL_READ_FRAMEBUFFER_BINDING, (GLint *)&gt.read_fbo);
    gt.scissor = (glIsEnabled)(GL_SCISSOR_TEST);
    eglQuerySurface(egl_display, s, EGL_WIDTH, &gt.width);
    eglQuerySurface(egl_display, s, EGL_HEIGHT, &gt.height);
    __atomic_store_n(&gt.started, 1, __ATOMIC_RELEASE);
    uint64_t at = 0, told = 0;
    for (;;) {
        uint64_t head = __atomic_load_n(&gt.head, __ATOMIC_ACQUIRE);
        if (head == at) {
            if (__atomic_load_n(&gt.stop, __ATOMIC_ACQUIRE)) break;
            int polled = 0;
            for (int spin = 0; spin < 24 && head == at; ++spin) {
                for (int i = 0; i < 32; ++i) __asm__ volatile("yield");
                head = __atomic_load_n(&gt.head, __ATOMIC_ACQUIRE);
            }
            while (head == at && __atomic_load_n(&gt.waiting, __ATOMIC_RELAXED) && (gt.fences || gt.picture_in != gt.picture_out) && polled++ < 1000) {
                gt_poll(1000000);                     /* the game's thread waits, nothing left to run: wait for the GPU here */
                head = __atomic_load_n(&gt.head, __ATOMIC_ACQUIRE);
            }
            if (head == at) {
                int open = gt.fences || gt.queries || gt.picture_in != gt.picture_out;
                if (open) gt_poll(0);
                __atomic_store_n(&gt.asleep, 1, __ATOMIC_SEQ_CST);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                int gpu = gt.fences || gt.picture_in != gt.picture_out;
                if (__atomic_load_n(&gt.head, __ATOMIC_ACQUIRE) == at && !__atomic_load_n(&gt.stop, __ATOMIC_ACQUIRE) && !(gpu && __atomic_load_n(&gt.waiting, __ATOMIC_RELAXED)))
                    gt_futex_wait(&gt.asleep, 1, open ? 4 : 100);
                __atomic_store_n(&gt.asleep, 0, __ATOMIC_RELAXED);
                continue;
            }
        }
        uint64_t start = r10_now_ns(), swap = gt.swap_ns;
        while (at != head) {
            const uint64_t *p = (const uint64_t *)(gt.ring + (at & GT_MASK));
            void (*run)(const void *) = (void (*)(const void *))(uintptr_t)(*p & 0xFFFFFFFFFFFFull);
            uint64_t size = (*p >> 48) * 8u;
            if (run) run(p + 1);
            at += size;
            if (at - told >= 65536u) {
                told = at;
                __atomic_store_n(&gt.tail, at, __ATOMIC_RELEASE);
                gt_signal();
                if (gt.picture_in != gt.picture_out && __atomic_load_n(&gt.waiting, __ATOMIC_RELAXED)) gt_poll(0);
            }
        }
        told = at;
        __atomic_store_n(&gt.tail, at, __ATOMIC_RELEASE);
        gt_signal();
        __atomic_add_fetch(&gt.busy_ns, r10_now_ns() - start - (gt.swap_ns - swap), __ATOMIC_RELAXED);
    }
    eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return NULL;
}

/* The caller has the context current and has set everything up. */
static int gt_start(void)
{
    void *memory = NULL;
    if (posix_memalign(&memory, 4096, GT_BYTES)) return 0;
    gt.ring = (uint8_t *)memory;
    gt.fences_end = &gt.fences;
    gt.queries_end = &gt.queries;
    gt.rec = gt.published = gt.woken = gt.tail_seen = gt.head = gt.tail = 0;
    gt.frames = gt.frames_done = gt.frames_drawn = gt.upload_bytes = 0;
    gt.stop = gt.started = gt.swap_error = 0;
    glFlush();
    eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    void_native_worker_offload_begin();
    int error = pthread_create(&gt.thread, NULL, gt_main, NULL);
    void_native_worker_affinity_end();
    if (!error) {
        while (!__atomic_load_n(&gt.started, __ATOMIC_ACQUIRE)) { struct timespec t = { 0, 200000 }; nanosleep(&t, NULL); }
        if (gt.started > 0) { gt.on = 1; return 1; }
        pthread_join(gt.thread, NULL);
    }
    gt.started = 0;
    free(gt.ring);
    gt.ring = NULL;
    return 0;
}

static void gt_stop(void)
{
    if (gt.started <= 0) return;
    gt_drain();
    __atomic_store_n(&gt.stop, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&gt.asleep, 0, __ATOMIC_SEQ_CST);
    gt_futex_wake(&gt.asleep);
    pthread_join(gt.thread, NULL);
    gt.on = gt.started = 0;
    free(gt.ring);
    gt.ring = NULL;
}

/* ---- calls with plain arguments */
#define GT_V1(n, A) typedef struct { A a; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a); } \
    static inline void gt_##n(A a) { if (!gt.on) { (n)(a); return; } gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); s->a = a; }
#define GT_V2(n, A, B) typedef struct { A a; B b; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a, s->b); } \
    static inline void gt_##n(A a, B b) { if (!gt.on) { (n)(a, b); return; } gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); \
        s->a = a; s->b = b; }
#define GT_V3(n, A, B, C) typedef struct { A a; B b; C c; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a, s->b, s->c); } \
    static inline void gt_##n(A a, B b, C c) { if (!gt.on) { (n)(a, b, c); return; } gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); \
        s->a = a; s->b = b; s->c = c; }
#define GT_V4(n, A, B, C, D) typedef struct { A a; B b; C c; D d; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a, s->b, s->c, s->d); } \
    static inline void gt_##n(A a, B b, C c, D d) { if (!gt.on) { (n)(a, b, c, d); return; } \
        gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); s->a = a; s->b = b; s->c = c; s->d = d; }
#define GT_V5(n, A, B, C, D, E) typedef struct { A a; B b; C c; D d; E e; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a, s->b, s->c, s->d, s->e); } \
    static inline void gt_##n(A a, B b, C c, D d, E e) { if (!gt.on) { (n)(a, b, c, d, e); return; } \
        gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); s->a = a; s->b = b; s->c = c; s->d = d; s->e = e; }
#define GT_V6(n, A, B, C, D, E, F) typedef struct { A a; B b; C c; D d; E e; F f; } gt_a_##n; \
    static void gt_x_##n(const void *p) { const gt_a_##n *s = (const gt_a_##n *)p; (n)(s->a, s->b, s->c, s->d, s->e, s->f); } \
    static inline void gt_##n(A a, B b, C c, D d, E e, F f) { if (!gt.on) { (n)(a, b, c, d, e, f); return; } \
        gt_a_##n *s = (gt_a_##n *)gt_push(gt_x_##n, sizeof *s); s->a = a; s->b = b; s->c = c; s->d = d; s->e = e; s->f = f; }

GT_V1(glActiveTexture, GLenum)
GT_V1(glUseProgram, GLuint)
GT_V1(glDepthFunc, GLenum)
GT_V1(glDepthMask, GLboolean)
GT_V1(glCullFace, GLenum)
GT_V1(glFrontFace, GLenum)
GT_V1(glStencilMask, GLuint)
GT_V1(glEnableVertexAttribArray, GLuint)
GT_V1(glDisableVertexAttribArray, GLuint)
GT_V1(glGenerateMipmap, GLenum)
GT_V1(glReadBuffer, GLenum)
GT_V1(glClear, GLbitfield)
GT_V2(glBindTexture, GLenum, GLuint)
GT_V2(glBindBuffer, GLenum, GLuint)
GT_V2(glBindSampler, GLuint, GLuint)
GT_V2(glEnablei, GLenum, GLuint)
GT_V2(glDisablei, GLenum, GLuint)
GT_V2(glPixelStorei, GLenum, GLint)
GT_V2(glDepthRangef, GLfloat, GLfloat)
GT_V2(glPolygonOffset, GLfloat, GLfloat)
GT_V2(glVertexBindingDivisor, GLuint, GLuint)
GT_V2(glVertexAttribBinding, GLuint, GLuint)
GT_V3(glTexParameteri, GLenum, GLenum, GLint)
GT_V3(glBlendEquationSeparatei, GLuint, GLenum, GLenum)
GT_V3(glDrawArrays, GLenum, GLint, GLsizei)
GT_V4(glViewport, GLint, GLint, GLsizei, GLsizei)
GT_V4(glScissor, GLint, GLint, GLsizei, GLsizei)
GT_V4(glClearColor, GLfloat, GLfloat, GLfloat, GLfloat)
GT_V4(glBlendColor, GLfloat, GLfloat, GLfloat, GLfloat)
GT_V4(glClearBufferfi, GLenum, GLint, GLfloat, GLint)
GT_V4(glStencilFuncSeparate, GLenum, GLenum, GLint, GLuint)
GT_V4(glStencilOpSeparate, GLenum, GLenum, GLenum, GLenum)
GT_V4(glBindVertexBuffer, GLuint, GLuint, GLintptr, GLsizei)
GT_V4(glVertexAttribIFormat, GLuint, GLint, GLenum, GLuint)
GT_V4(glDrawArraysInstanced, GLenum, GLint, GLsizei, GLsizei)
GT_V5(glColorMaski, GLuint, GLboolean, GLboolean, GLboolean, GLboolean)
GT_V5(glBlendFuncSeparatei, GLuint, GLenum, GLenum, GLenum, GLenum)
GT_V5(glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint)
GT_V5(glFramebufferTextureLayer, GLenum, GLenum, GLuint, GLint, GLint)
GT_V5(glBindBufferRange, GLenum, GLuint, GLuint, GLintptr, GLsizeiptr)
GT_V5(glTexBufferRange, GLenum, GLenum, GLuint, GLintptr, GLsizeiptr)
GT_V5(glVertexAttribFormat, GLuint, GLint, GLenum, GLboolean, GLuint)
GT_V5(glCopyBufferSubData, GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr)
GT_V5(glTexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei)
GT_V5(glUniform4f, GLint, GLfloat, GLfloat, GLfloat, GLfloat)
GT_V5(glDrawElementsInstanced, GLenum, GLsizei, GLenum, const void *, GLsizei)
GT_V6(glTexStorage3D, GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei)
GT_V6(glDrawElementsInstancedBaseVertex, GLenum, GLsizei, GLenum, const void *, GLsizei, GLint)

typedef struct { GLint v[8]; GLbitfield mask; GLenum filter; } gt_a_blit;
static void gt_x_blit(const void *p)
{
    const gt_a_blit *s = (const gt_a_blit *)p;
    (glBlitFramebuffer)(s->v[0], s->v[1], s->v[2], s->v[3], s->v[4], s->v[5], s->v[6], s->v[7], s->mask, s->filter);
}
static void gt_glBlitFramebuffer(GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield mask, GLenum filter)
{
    if (!gt.on) { (glBlitFramebuffer)(a, b, c, d, e, f, g, h, mask, filter); return; }
    gt_a_blit *s = (gt_a_blit *)gt_push(gt_x_blit, sizeof *s);
    *s = (gt_a_blit){ { a, b, c, d, e, f, g, h }, mask, filter };
}

typedef struct { GLuint src; GLenum st; GLint sl, sx, sy, sz; GLuint dst; GLenum dt; GLint dl, dx, dy, dz; GLsizei w, h, d; } gt_a_copy;
static void gt_x_copy(const void *p)
{
    const gt_a_copy *s = (const gt_a_copy *)p;
    (glCopyImageSubData)(s->src, s->st, s->sl, s->sx, s->sy, s->sz, s->dst, s->dt, s->dl, s->dx, s->dy, s->dz, s->w, s->h, s->d);
}
static void gt_glCopyImageSubData(GLuint src, GLenum st, GLint sl, GLint sx, GLint sy, GLint sz, GLuint dst, GLenum dt, GLint dl, GLint dx,
                                  GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei d)
{
    if (!gt.on) { (glCopyImageSubData)(src, st, sl, sx, sy, sz, dst, dt, dl, dx, dy, dz, w, h, d); return; }
    gt_a_copy *s = (gt_a_copy *)gt_push(gt_x_copy, sizeof *s);
    *s = (gt_a_copy){ src, st, sl, sx, sy, sz, dst, dt, dl, dx, dy, dz, w, h, d };
}

/* ---- bindings that the renderer asks for */
GT_V1(glEnable, GLenum)
GT_V1(glDisable, GLenum)
GT_V2(glBindFramebuffer, GLenum, GLuint)
static inline void gt_enable(GLenum what) { if (what == GL_SCISSOR_TEST) gt.scissor = 1; gt_glEnable(what); }
static inline void gt_disable(GLenum what) { if (what == GL_SCISSOR_TEST) gt.scissor = 0; gt_glDisable(what); }
static inline void gt_bind_framebuffer(GLenum target, GLuint fbo)
{
    if (target != GL_READ_FRAMEBUFFER) gt.draw_fbo = fbo;
    if (target != GL_DRAW_FRAMEBUFFER) gt.read_fbo = fbo;
    gt_glBindFramebuffer(target, fbo);
}
typedef struct { GLenum name; GLint *out; } gt_get_args;
static void gt_get_run(void *p) { gt_get_args *a = (gt_get_args *)p; (glGetIntegerv)(a->name, a->out); }
static void gt_glGetIntegerv(GLenum name, GLint *out)
{
    if (gl_warm_thread || !gt.on) { (glGetIntegerv)(name, out); return; }
    if (name == GL_DRAW_FRAMEBUFFER_BINDING) { *out = (GLint)gt.draw_fbo; return; }
    if (name == GL_READ_FRAMEBUFFER_BINDING) { *out = (GLint)gt.read_fbo; return; }
    gt_call(gt_get_run, &(gt_get_args){ name, out });
}
static GLboolean gt_glIsEnabled(GLenum what)
{
    if (!gt.on) return (glIsEnabled)(what);
    if (what != GL_SCISSOR_TEST) R10_LOG("GLES worker: glIsEnabled(%04X) is not tracked", what);
    return gt.scissor ? GL_TRUE : GL_FALSE;
}
static void gt_error_run(void *p) { *(GLenum *)p = (glGetError)(); }
static GLenum gt_glGetError(void)
{
    if (gl_warm_thread || !gt.on) return (glGetError)();
    GLenum e = 0;
    gt_call(gt_error_run, &e);
    return e;
}
/* For calls inside every picture: the worker looks at the error once a picture and logs it; the first ones of each `kind` (format and sort of
 * copy) are asked for. */
static GLenum gt_hot_error(uint32_t kind)
{
    static struct { uint32_t kind, asked; } seen[32];
    if (gt.on)
        for (unsigned i = 0; i < 32; ++i) {
            if (seen[i].asked && seen[i].kind != kind) continue;
            if (seen[i].asked >= 16) return 0;
            seen[i].kind = kind;
            ++seen[i].asked;
            break;
        }
    return gt_glGetError();
}
static void gt_x_storage(const void *p)
{
    const uint32_t *v = (const uint32_t *)p;
    GLenum e = (glGetError)();
    if (e) R10_LOG("GLES: texture storage %ux%u format %04X levels %u: error %04X", v[0], v[1], v[2], v[3], e);
}
static GLenum gt_storage_error(uint32_t w, uint32_t h, GLenum internal, uint32_t levels)
{
    if (!gt.on) return (glGetError)();
    uint32_t *v = (uint32_t *)gt_push(gt_x_storage, 16);
    v[0] = w; v[1] = h; v[2] = internal; v[3] = levels;
    return 0;
}
static void gt_x_fbo_check(const void *p)
{
    const uint32_t *v = (const uint32_t *)p;
    GLenum status = (glCheckFramebufferStatus)(GL_DRAW_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) R10_LOG("GLES: framebuffer incomplete %04X (%u colors, depth %u)", status, v[0], v[1]);
}
static void gt_fbo_run(void *p) { *(GLenum *)p = (glCheckFramebufferStatus)(GL_DRAW_FRAMEBUFFER); }
static GLenum gt_glCheckFramebufferStatus(GLenum target)
{
    if (!gt.on || target != GL_DRAW_FRAMEBUFFER) {
        if (gt.on) R10_LOG("GLES worker: glCheckFramebufferStatus(%04X) not asked", target);
        return gt.on ? GL_FRAMEBUFFER_COMPLETE : (glCheckFramebufferStatus)(target);
    }
    GLenum status = 0;
    gt_call(gt_fbo_run, &status);
    return status;
}
static void gt_finish_run(void *p) { (void)p; (glFinish)(); }
static void gt_glFinish(void) { if (gl_warm_thread || !gt.on) (glFinish)(); else gt_call(gt_finish_run, NULL); }
static void gt_x_flush(const void *p) { (void)p; (glFlush)(); }
static void gt_glFlush(void) { if (!gt.on) { (glFlush)(); return; } gt_post(gt_x_flush); gt_publish(1); }

/* ---- names */
static gt_pool gt_textures = { .gen = glGenTextures }, gt_buffers = { .gen = glGenBuffers }, gt_framebuffers = { .gen = glGenFramebuffers };
typedef struct { gt_pool *pool; } gt_a_refill;
static void gt_x_refill(const void *p)
{
    gt_pool *pool = ((const gt_a_refill *)p)->pool;
    pool->gen(256, pool->name[!pool->side]);
    __atomic_store_n(&pool->ready, 1, __ATOMIC_RELEASE);
    gt_signal();
}
static void gt_refill(gt_pool *pool)
{
    pool->asked = 1;
    ((gt_a_refill *)gt_push(gt_x_refill, sizeof(gt_a_refill)))->pool = pool;
}
static GLuint gt_name(gt_pool *pool)
{
    if (!pool->left) {
        if (!pool->asked) gt_refill(pool);
        if (!__atomic_load_n(&pool->ready, __ATOMIC_ACQUIRE)) {
            gt_publish(1);
            while (!gt_wait(GT_FOR_FLAG, &pool->ready, 0, 10000)) R10_LOG("GLES worker: no names for 10 s");
        }
        pool->side = !pool->side;
        pool->left = 256;
        pool->asked = 0;
        __atomic_store_n(&pool->ready, 0, __ATOMIC_RELAXED);
    }
    GLuint id = pool->name[pool->side][--pool->left];
    if (pool->left == 64 && !pool->asked) gt_refill(pool);
    return id;
}
static void gt_gen(gt_pool *pool, GLsizei n, GLuint *ids)
{
    if (!gt.on) { pool->gen(n, ids); return; }
    for (GLsizei i = 0; i < n; ++i) ids[i] = gt_name(pool);
}

typedef struct { void (*del)(GLsizei, const GLuint *); GLuint id; } gt_a_delete;
static void gt_x_delete(const void *p) { const gt_a_delete *a = (const gt_a_delete *)p; a->del(1, &a->id); }
static void gt_delete(void (*del)(GLsizei, const GLuint *), GLsizei n, const GLuint *ids)
{
    if (!gt.on) { del(n, ids); return; }
    for (GLsizei i = 0; i < n; ++i) {
        gt_a_delete *a = (gt_a_delete *)gt_push(gt_x_delete, sizeof *a);
        a->del = del; a->id = ids[i];
        if (del == glDeleteFramebuffers) {
            if (gt.draw_fbo == ids[i]) gt.draw_fbo = 0;
            if (gt.read_fbo == ids[i]) gt.read_fbo = 0;
        }
    }
}
typedef struct { void (*del)(GLuint); GLuint id; } gt_a_delete1;
static void gt_x_delete1(const void *p) { const gt_a_delete1 *a = (const gt_a_delete1 *)p; a->del(a->id); }
static void gt_delete1(void (*del)(GLuint), GLuint id)
{
    if (gl_warm_thread || !gt.on) { del(id); return; }
    gt_a_delete1 *a = (gt_a_delete1 *)gt_push(gt_x_delete1, sizeof *a);
    a->del = del; a->id = id;
}

/* ---- calls with arrays */
typedef struct { GLenum buffer; GLint index; int kind; uint32_t v[4]; } gt_a_clear;
static void gt_x_clear(const void *p)
{
    const gt_a_clear *a = (const gt_a_clear *)p;
    if (a->kind == 0) (glClearBufferfv)(a->buffer, a->index, (const GLfloat *)a->v);
    else if (a->kind == 1) (glClearBufferiv)(a->buffer, a->index, (const GLint *)a->v);
    else (glClearBufferuiv)(a->buffer, a->index, a->v);
}
static void gt_clear(GLenum buffer, GLint index, int kind, const void *v)
{
    gt_a_clear a = { buffer, index, kind, { 0 } };
    memcpy(a.v, v, buffer == GL_COLOR ? 16 : 4);
    if (!gt.on) { gt_x_clear(&a); return; }
    memcpy(gt_push(gt_x_clear, sizeof a), &a, sizeof a);
}
typedef struct { GLint at; GLsizei count; uint32_t v[]; } gt_a_uniform;
static void gt_x_uniform_f(const void *p) { const gt_a_uniform *a = (const gt_a_uniform *)p; (glUniform4fv)(a->at, a->count, (const GLfloat *)a->v); }
static void gt_x_uniform_u(const void *p) { const gt_a_uniform *a = (const gt_a_uniform *)p; (glUniform4uiv)(a->at, a->count, a->v); }
static void gt_glUniform4fv(GLint at, GLsizei count, const GLfloat *v)
{
    if (!gt.on) { (glUniform4fv)(at, count, v); return; }
    gt_a_uniform *a = (gt_a_uniform *)gt_push(gt_x_uniform_f, 8 + 16 * (uint32_t)count);
    a->at = at; a->count = count; memcpy(a->v, v, 16 * (size_t)count);
}
static void gt_glUniform4uiv(GLint at, GLsizei count, const GLuint *v)
{
    if (!gt.on) { (glUniform4uiv)(at, count, v); return; }
    gt_a_uniform *a = (gt_a_uniform *)gt_push(gt_x_uniform_u, 8 + 16 * (uint32_t)count);
    a->at = at; a->count = count; memcpy(a->v, v, 16 * (size_t)count);
}
typedef struct { GLenum target; GLsizei count; GLenum v[8]; } gt_a_enums;
static void gt_x_invalidate(const void *p) { const gt_a_enums *a = (const gt_a_enums *)p; (glInvalidateFramebuffer)(a->target, a->count, a->v); }
static void gt_x_draw_buffers(const void *p) { const gt_a_enums *a = (const gt_a_enums *)p; (glDrawBuffers)(a->count, a->v); }
static void gt_glInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum *v)
{
    if (!gt.on) { (glInvalidateFramebuffer)(target, count, v); return; }
    gt_a_enums *a = (gt_a_enums *)gt_push(gt_x_invalidate, sizeof *a);
    a->target = target; a->count = count < 8 ? count : 8; memcpy(a->v, v, (size_t)a->count * sizeof *v);
}
static void gt_glDrawBuffers(GLsizei count, const GLenum *v)
{
    if (!gt.on) { (glDrawBuffers)(count, v); return; }
    gt_a_enums *a = (gt_a_enums *)gt_push(gt_x_draw_buffers, sizeof *a);
    a->count = count < 8 ? count : 8; memcpy(a->v, v, (size_t)a->count * sizeof *v);
}

/* ---- uploads: bytes in memory that the worker frees */
static void gt_upload_done(void *data, uint64_t bytes)
{
    free(data);
    __atomic_sub_fetch(&gt.upload_bytes, bytes, __ATOMIC_ACQ_REL);
}
static void gt_upload_begin(uint64_t bytes)
{
    if (__atomic_add_fetch(&gt.upload_bytes, bytes, __ATOMIC_ACQ_REL) <= GT_UPLOAD_MAX) return;
    gt_publish(1);                      /* this one is counted but not recorded yet */
    while (!gt_wait(GT_FOR_UPLOADS, NULL, GT_UPLOAD_MAX / 2 + bytes, 10000)) R10_LOG("GLES worker: uploads wait for 10 s");
}
typedef struct { GLenum target, usage; GLintptr at; GLsizeiptr bytes; void *data; uint64_t held; int sub; } gt_a_buffer;
static void gt_x_buffer(const void *p)
{
    const gt_a_buffer *a = (const gt_a_buffer *)p;
    const void *data = a->data ? a->data : a->held ? (const void *)(a + 1) : NULL;
    if (a->sub) (glBufferSubData)(a->target, a->at, a->bytes, data);
    else (glBufferData)(a->target, a->bytes, data, a->usage);
    if (a->data) gt_upload_done(a->data, a->held);
}
static void gt_buffer(GLenum target, GLintptr at, GLsizeiptr bytes, const void *data, GLenum usage, int sub)
{
    void *copy = NULL;
    if (data && bytes > 4096) {
        if (!(copy = malloc((size_t)bytes))) { r10_renderer_failed(1, "out of memory for an OpenGL ES upload"); return; }
        memcpy(copy, data, (size_t)bytes);
        gt_upload_begin((uint64_t)bytes);
    }
    int inside = data && !copy;
    gt_a_buffer *a = (gt_a_buffer *)gt_push(gt_x_buffer, (uint32_t)(sizeof *a + (inside ? (size_t)bytes : 0)));
    *a = (gt_a_buffer){ target, usage, at, bytes, copy, data ? (uint64_t)bytes : 0, sub };
    if (inside) memcpy(a + 1, data, (size_t)bytes);
}
static void gt_glBufferData(GLenum target, GLsizeiptr bytes, const void *data, GLenum usage)
{
    if (!gt.on) (glBufferData)(target, bytes, data, usage);
    else gt_buffer(target, 0, bytes, data, usage, 0);
}
static void gt_glBufferSubData(GLenum target, GLintptr at, GLsizeiptr bytes, const void *data)
{
    if (!gt.on) (glBufferSubData)(target, at, bytes, data);
    else gt_buffer(target, at, bytes, data, 0, 1);
}

typedef struct { GLenum target, format, type; GLint level, x, y, z, row; GLsizei w, h, d, bytes; int volume, compressed; void *data; uint64_t held; } gt_a_texels;
static void gt_x_texels(const void *p)
{
    const gt_a_texels *a = (const gt_a_texels *)p;
    if (a->row) (glPixelStorei)(GL_UNPACK_ROW_LENGTH, a->row);
    if (a->compressed && a->volume) (glCompressedTexSubImage3D)(a->target, a->level, a->x, a->y, a->z, a->w, a->h, a->d, a->format, a->bytes, a->data);
    else if (a->compressed) (glCompressedTexSubImage2D)(a->target, a->level, a->x, a->y, a->w, a->h, a->format, a->bytes, a->data);
    else if (a->volume) (glTexSubImage3D)(a->target, a->level, a->x, a->y, a->z, a->w, a->h, a->d, a->format, a->type, a->data);
    else (glTexSubImage2D)(a->target, a->level, a->x, a->y, a->w, a->h, a->format, a->type, a->data);
    if (a->row) (glPixelStorei)(GL_UNPACK_ROW_LENGTH, 0);
    gt_upload_done(a->data, a->held);
}
/* Takes `t->data` (malloc). */
static void gt_texels(const gt_a_texels *t)
{
    gt_upload_begin(t->held);
    memcpy(gt_push(gt_x_texels, sizeof *t), t, sizeof *t);
}

/* ---- buffer mappings */
typedef struct { GLenum target; GLintptr at; GLsizeiptr bytes; GLbitfield access; void *out; } gt_map_args;
static void gt_map_run(void *p) { gt_map_args *a = (gt_map_args *)p; a->out = (glMapBufferRange)(a->target, a->at, a->bytes, a->access); }
static void *gt_glMapBufferRange(GLenum target, GLintptr at, GLsizeiptr bytes, GLbitfield access)
{
    gt_map_args a = { target, at, bytes, access, NULL };
    gt_call(gt_map_run, &a);
    return a.out;
}
static void gt_x_unmap(const void *p) { (glUnmapBuffer)(*(const GLenum *)p); }
static void gt_glUnmapBuffer(GLenum target) { if (!gt.on) (glUnmapBuffer)(target); else *(GLenum *)gt_push(gt_x_unmap, 8) = target; }

typedef struct { GLint x, y; GLsizei w, h; GLenum format, type; void *out; } gt_read_args;
static void gt_read_run(void *p) { gt_read_args *a = (gt_read_args *)p; (glReadPixels)(a->x, a->y, a->w, a->h, a->format, a->type, a->out); }
static void gt_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *out)
{
    gt_call(gt_read_run, &(gt_read_args){ x, y, w, h, format, type, out });
}

/* ---- fences: r10_gles.c holds a gt_fence behind its GLsync while the worker runs */
typedef struct { gt_fence *f; } gt_a_fence;
static void gt_x_fence(const void *p)
{
    gt_fence *f = ((const gt_a_fence *)p)->f;
    f->sync = (glFenceSync)(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!f->sync) { __atomic_store_n(&f->state, 2, __ATOMIC_RELEASE); gt_signal(); return; }
    f->next = NULL;
    f->listed = 1;
    *gt.fences_end = f;
    gt.fences_end = &f->next;
}
static void gt_x_fence_free(const void *p)
{
    gt_fence *f = ((const gt_a_fence *)p)->f;
    if (f->listed)
        for (gt_fence **at = &gt.fences; *at; at = &(*at)->next)
            if (*at == f) { *at = f->next; if (!*at) gt.fences_end = at; break; }
    if (f->sync) (glDeleteSync)(f->sync);
    free(f);
}
static GLsync gt_glFenceSync(GLenum condition, GLbitfield flags)
{
    if (!gt.on) return (glFenceSync)(condition, flags);
    gt_fence *f = (gt_fence *)calloc(1, sizeof *f);
    if (!f) r10_renderer_failed(1, "out of memory for an OpenGL ES fence");
    ((gt_a_fence *)gt_push(gt_x_fence, sizeof(gt_a_fence)))->f = f;
    return (GLsync)f;
}
static void gt_glDeleteSync(GLsync sync)
{
    if (!gt.on) { (glDeleteSync)(sync); return; }
    ((gt_a_fence *)gt_push(gt_x_fence_free, sizeof(gt_a_fence)))->f = (gt_fence *)sync;
}
static GLenum gt_glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 ns)
{
    if (!gt.on) return (glClientWaitSync)(sync, flags, ns);
    gt_fence *f = (gt_fence *)sync;
    int state = __atomic_load_n(&f->state, __ATOMIC_ACQUIRE);
    if (!state && (flags & GL_SYNC_FLUSH_COMMANDS_BIT)) { if (!ns) gt_post(gt_x_flush); gt_publish(1); }
    if (!state && ns) {
        gt_wait(GT_FOR_FLAG, &f->state, 0, (long)(ns / 1000000u));
        state = __atomic_load_n(&f->state, __ATOMIC_ACQUIRE);
    }
    return state == 1 ? GL_CONDITION_SATISFIED : state ? GL_WAIT_FAILED : GL_TIMEOUT_EXPIRED;
}

/* ---- occlusion queries */
typedef struct { gt_occlusion *q; uint32_t serial; } gt_a_query;
static void gt_query_unlist(gt_occlusion *q)
{
    if (!q->listed) return;
    for (gt_occlusion **at = &gt.queries; *at; at = &(*at)->next)
        if (*at == q) { *at = q->next; if (!*at) gt.queries_end = at; break; }
    q->listed = 0;
}
static void gt_x_query_begin(const void *p)
{
    gt_occlusion *q = ((const gt_a_query *)p)->q;
    gt_query_unlist(q);
    if (!q->id) (glGenQueries)(1, &q->id);
    (glBeginQuery)(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q->id);
}
static void gt_x_query_end(const void *p)
{
    gt_occlusion *q = ((const gt_a_query *)p)->q;
    (glEndQuery)(GL_ANY_SAMPLES_PASSED_CONSERVATIVE);
    q->ended = ((const gt_a_query *)p)->serial;
    q->next = NULL;
    q->listed = 1;
    *gt.queries_end = q;
    gt.queries_end = &q->next;
}
static void gt_x_query_free(const void *p)
{
    gt_occlusion *q = ((const gt_a_query *)p)->q;
    gt_query_unlist(q);
    if (q->id) (glDeleteQueries)(1, &q->id);
    free(q);
}
static void gt_query(void (*run)(const void *), gt_occlusion *q)
{
    gt_a_query *a = (gt_a_query *)gt_push(run, sizeof *a);
    a->q = q; a->serial = q->issued;
}

/* ---- the end of a picture */
static void gt_x_swap(const void *p)
{
    unsigned long long frame = *(const uint64_t *)p;
    GLenum e = (glGetError)();
    if (e) {
        static unsigned logged;
        if (logged++ < 32) R10_LOG("GLES: error %04X during frame %llu", e, frame);
    }
    if (gt.pace) {                      /* before the swap: it sends the fence off with the picture */
        GLsync sync = gt.picture_in - gt.picture_out < 8u ? (glFenceSync)(GL_SYNC_GPU_COMMANDS_COMPLETE, 0) : NULL;
        if (sync) { gt.picture[gt.picture_in & 7u].sync = sync; gt.picture[gt.picture_in & 7u].number = gt.frames_done + 1u; ++gt.picture_in; }
        else __atomic_store_n(&gt.frames_drawn, gt.frames_done + 1u, __ATOMIC_RELEASE);
    }
    uint64_t start = r10_now_ns();
    if (eglSwapBuffers(egl_display, egl_surface)) {
        r10_note_present();
        EGLint w = 0, h = 0;
        eglQuerySurface(egl_display, egl_surface, EGL_WIDTH, &w);
        eglQuerySurface(egl_display, egl_surface, EGL_HEIGHT, &h);
        __atomic_store_n(&gt.width, w, __ATOMIC_RELAXED);
        __atomic_store_n(&gt.height, h, __ATOMIC_RELAXED);
    } else {
        EGLint error = eglGetError();
        __atomic_store_n(&gt.swap_error, error == EGL_SUCCESS ? EGL_BAD_SURFACE : error, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&gt.swap_ns, r10_now_ns() - start, __ATOMIC_RELAXED);
    __atomic_add_fetch(&gt.frames_done, 1, __ATOMIC_RELEASE);
    gt_poll(0);
    gt_signal();
}

/* Records the swap and lets the game go on unless it is too far ahead. Returns EGL_SUCCESS or the error of an earlier swap. */
static EGLint gt_present(uint64_t frame)
{
    *(uint64_t *)gt_push(gt_x_swap, 8) = frame;
    ++gt.frames;
    uint64_t queued = gt.rec - __atomic_load_n(&gt.tail, __ATOMIC_RELAXED);
    if (queued > gt.max_queue) gt.max_queue = queued;
    gt_publish(1);
    /* With `pace` the drawing of that picture must be finished, not only its swap: else the driver keeps one or two more, the answers of the
     * occlusion queries come too late to be used (they then count as visible: 824 instead of 720 draws at 8 fps) and what the player does shows
     * up later. */
    if (gt.frames > GT_AHEAD)
        while (!gt_wait(gt.pace ? GT_FOR_GPU : GT_FOR_FRAME, NULL, gt.frames - GT_AHEAD, 10000)) R10_LOG("GLES worker: eglSwapBuffers has not returned for 10 s");
    EGLint error = __atomic_exchange_n(&gt.swap_error, 0, __ATOMIC_ACQUIRE);
    return error ? error : EGL_SUCCESS;
}

/* Every 5 s: where the time went, a picture. */
static void gt_stats(void)
{
    uint64_t now = r10_now_ns(), n = gt.frames - gt.stat_frames;
    if (!gt.stat_at) { gt.stat_at = now; gt.stat_frames = gt.frames; return; }
    if (now - gt.stat_at < 5000000000ull || !n) return;
    double busy = (double)__atomic_exchange_n(&gt.busy_ns, 0, __ATOMIC_RELAXED), swap = (double)__atomic_exchange_n(&gt.swap_ns, 0, __ATOMIC_RELAXED);
    R10_LOG("[gl-worker] %.1f fps; a picture: worker %.2f ms, eglSwapBuffers %.2f ms; the game waited %.2f ms (%.1f times), %.2f calls with an answer; at most %llu KiB queued; %.0f of %.0f occlusion answers late",
            (double)n * 1e9 / (double)(now - gt.stat_at), busy / 1e6 / (double)n, swap / 1e6 / (double)n, (double)gt.waited_ns / 1e6 / (double)n,
            (double)gt.waits / (double)n, (double)gt.calls / (double)n, (unsigned long long)(gt.max_queue >> 10),
            (double)gt.late / (double)n, (double)gt.asked / (double)n);
    gt.stat_at = now;
    gt.stat_frames = gt.frames;
    gt.waited_ns = gt.waits = gt.calls = gt.max_queue = gt.late = gt.asked = 0;
}

/* Functions that only the worker (in gt_call) or the background program worker may call. */
static void gt_check(const char *what)
{
    static int logged;
    if (gt.on && !gl_warm_thread && logged < 8) { ++logged; R10_LOG("GLES worker: %s outside of the worker", what); }
}

/* ---- from here on r10_gles.c's calls mean the ones above; (glName)(...) is the driver's own */
#define glActiveTexture(...) gt_glActiveTexture(__VA_ARGS__)
#define glUseProgram(...) gt_glUseProgram(__VA_ARGS__)
#define glDepthFunc(...) gt_glDepthFunc(__VA_ARGS__)
#define glDepthMask(...) gt_glDepthMask(__VA_ARGS__)
#define glCullFace(...) gt_glCullFace(__VA_ARGS__)
#define glFrontFace(...) gt_glFrontFace(__VA_ARGS__)
#define glStencilMask(...) gt_glStencilMask(__VA_ARGS__)
#define glEnableVertexAttribArray(...) gt_glEnableVertexAttribArray(__VA_ARGS__)
#define glDisableVertexAttribArray(...) gt_glDisableVertexAttribArray(__VA_ARGS__)
#define glGenerateMipmap(...) gt_glGenerateMipmap(__VA_ARGS__)
#define glReadBuffer(...) gt_glReadBuffer(__VA_ARGS__)
#define glClear(...) gt_glClear(__VA_ARGS__)
#define glBindTexture(...) gt_glBindTexture(__VA_ARGS__)
#define glBindBuffer(...) gt_glBindBuffer(__VA_ARGS__)
#define glBindSampler(...) gt_glBindSampler(__VA_ARGS__)
#define glEnablei(...) gt_glEnablei(__VA_ARGS__)
#define glDisablei(...) gt_glDisablei(__VA_ARGS__)
#define glPixelStorei(...) gt_glPixelStorei(__VA_ARGS__)
#define glDepthRangef(...) gt_glDepthRangef(__VA_ARGS__)
#define glPolygonOffset(...) gt_glPolygonOffset(__VA_ARGS__)
#define glVertexBindingDivisor(...) gt_glVertexBindingDivisor(__VA_ARGS__)
#define glVertexAttribBinding(...) gt_glVertexAttribBinding(__VA_ARGS__)
#define glTexParameteri(...) gt_glTexParameteri(__VA_ARGS__)
#define glBlendEquationSeparatei(...) gt_glBlendEquationSeparatei(__VA_ARGS__)
#define glDrawArrays(...) gt_glDrawArrays(__VA_ARGS__)
#define glViewport(...) gt_glViewport(__VA_ARGS__)
#define glScissor(...) gt_glScissor(__VA_ARGS__)
#define glClearColor(...) gt_glClearColor(__VA_ARGS__)
#define glBlendColor(...) gt_glBlendColor(__VA_ARGS__)
#define glClearBufferfi(...) gt_glClearBufferfi(__VA_ARGS__)
#define glStencilFuncSeparate(...) gt_glStencilFuncSeparate(__VA_ARGS__)
#define glStencilOpSeparate(...) gt_glStencilOpSeparate(__VA_ARGS__)
#define glBindVertexBuffer(...) gt_glBindVertexBuffer(__VA_ARGS__)
#define glVertexAttribIFormat(...) gt_glVertexAttribIFormat(__VA_ARGS__)
#define glDrawArraysInstanced(...) gt_glDrawArraysInstanced(__VA_ARGS__)
#define glColorMaski(...) gt_glColorMaski(__VA_ARGS__)
#define glBlendFuncSeparatei(...) gt_glBlendFuncSeparatei(__VA_ARGS__)
#define glFramebufferTexture2D(...) gt_glFramebufferTexture2D(__VA_ARGS__)
#define glFramebufferTextureLayer(...) gt_glFramebufferTextureLayer(__VA_ARGS__)
#define glBindBufferRange(...) gt_glBindBufferRange(__VA_ARGS__)
#define glTexBufferRange(...) gt_glTexBufferRange(__VA_ARGS__)
#define glVertexAttribFormat(...) gt_glVertexAttribFormat(__VA_ARGS__)
#define glCopyBufferSubData(...) gt_glCopyBufferSubData(__VA_ARGS__)
#define glTexStorage2D(...) gt_glTexStorage2D(__VA_ARGS__)
#define glTexStorage3D(...) gt_glTexStorage3D(__VA_ARGS__)
#define glUniform4f(...) gt_glUniform4f(__VA_ARGS__)
#define glDrawElementsInstanced(...) gt_glDrawElementsInstanced(__VA_ARGS__)
#define glDrawElementsInstancedBaseVertex(...) gt_glDrawElementsInstancedBaseVertex(__VA_ARGS__)
#define glBlitFramebuffer(...) gt_glBlitFramebuffer(__VA_ARGS__)
#define glCopyImageSubData(...) gt_glCopyImageSubData(__VA_ARGS__)
#define glEnable(...) gt_enable(__VA_ARGS__)
#define glDisable(...) gt_disable(__VA_ARGS__)
#define glBindFramebuffer(...) gt_bind_framebuffer(__VA_ARGS__)
#define glGetIntegerv(...) gt_glGetIntegerv(__VA_ARGS__)
#define glIsEnabled(...) gt_glIsEnabled(__VA_ARGS__)
#define glGetError() gt_glGetError()
#define glCheckFramebufferStatus(...) gt_glCheckFramebufferStatus(__VA_ARGS__)
#define glFinish() gt_glFinish()
#define glFlush() gt_glFlush()
#define glGenTextures(n, ids) gt_gen(&gt_textures, n, ids)
#define glGenBuffers(n, ids) gt_gen(&gt_buffers, n, ids)
#define glGenFramebuffers(n, ids) gt_gen(&gt_framebuffers, n, ids)
#define glDeleteTextures(n, ids) gt_delete((glDeleteTextures), n, ids)
#define glDeleteBuffers(n, ids) gt_delete((glDeleteBuffers), n, ids)
#define glDeleteFramebuffers(n, ids) gt_delete((glDeleteFramebuffers), n, ids)
#define glDeleteSamplers(n, ids) gt_delete((glDeleteSamplers), n, ids)
#define glDeleteShader(id) gt_delete1((glDeleteShader), id)
#define glDeleteProgram(id) gt_delete1((glDeleteProgram), id)
#define glClearBufferfv(b, i, v) gt_clear(b, i, 0, v)
#define glClearBufferiv(b, i, v) gt_clear(b, i, 1, v)
#define glClearBufferuiv(b, i, v) gt_clear(b, i, 2, v)
#define glUniform4fv(...) gt_glUniform4fv(__VA_ARGS__)
#define glUniform4uiv(...) gt_glUniform4uiv(__VA_ARGS__)
#define glInvalidateFramebuffer(...) gt_glInvalidateFramebuffer(__VA_ARGS__)
#define glDrawBuffers(...) gt_glDrawBuffers(__VA_ARGS__)
#define glBufferData(...) gt_glBufferData(__VA_ARGS__)
#define glBufferSubData(...) gt_glBufferSubData(__VA_ARGS__)
#define glMapBufferRange(...) gt_glMapBufferRange(__VA_ARGS__)
#define glUnmapBuffer(...) gt_glUnmapBuffer(__VA_ARGS__)
#define glReadPixels(...) gt_glReadPixels(__VA_ARGS__)
#define glFenceSync(...) gt_glFenceSync(__VA_ARGS__)
#define glDeleteSync(...) gt_glDeleteSync(__VA_ARGS__)
#define glClientWaitSync(...) gt_glClientWaitSync(__VA_ARGS__)
#define glCreateShader(...) (gt_check("glCreateShader"), (glCreateShader)(__VA_ARGS__))
#define glCreateProgram() (gt_check("glCreateProgram"), (glCreateProgram)())
#define glProgramBinary(...) (gt_check("glProgramBinary"), (glProgramBinary)(__VA_ARGS__))
#define glGetUniformLocation(...) (gt_check("glGetUniformLocation"), (glGetUniformLocation)(__VA_ARGS__))
#define glUniform1i(...) (gt_check("glUniform1i"), (glUniform1i)(__VA_ARGS__))
#define glGenSamplers(...) (gt_check("glGenSamplers"), (glGenSamplers)(__VA_ARGS__))
#define glGenQueries(...) (gt_check("glGenQueries"), (glGenQueries)(__VA_ARGS__))
#define glBeginQuery(...) (gt_check("glBeginQuery"), (glBeginQuery)(__VA_ARGS__))
#define glEndQuery(...) (gt_check("glEndQuery"), (glEndQuery)(__VA_ARGS__))
#define glGetQueryObjectuiv(...) (gt_check("glGetQueryObjectuiv"), (glGetQueryObjectuiv)(__VA_ARGS__))
#define glTexSubImage2D(...) (gt_check("glTexSubImage2D"), (glTexSubImage2D)(__VA_ARGS__))
#define glTexSubImage3D(...) (gt_check("glTexSubImage3D"), (glTexSubImage3D)(__VA_ARGS__))
#define glCompressedTexSubImage2D(...) (gt_check("glCompressedTexSubImage2D"), (glCompressedTexSubImage2D)(__VA_ARGS__))
#define glCompressedTexSubImage3D(...) (gt_check("glCompressedTexSubImage3D"), (glCompressedTexSubImage3D)(__VA_ARGS__))
