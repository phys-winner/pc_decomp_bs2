/*
 * BS2: the CPU skinning of characters and the weapon runs on helper threads while the render thread draws the frame.
 *
 *   BIOSHOCK_SKIN_ASYNC  0 = off, 1 = on (default), 2 = compare (original first, then the helpers' result against what the first draw reads),
 *                        3 = as 1 without helpers: every mesh is skinned by its first reader (a reader without a wait shows as a wrong mesh)
 *
 * The original (VertexSkinTask, 10C4E9D0): 10CD6510 fills all dynamic vertex streams at the start of the scene. For every skinned mesh 109F9430
 * makes a task with a private copy of the bones, runs it at once (single-threaded mode; it was made to run on other cores), and the task writes
 * 32 bytes per vertex into the stream's array and copies them into the mapped vertex buffer. Nothing reads either before the first draw of
 * that mesh; the array has no reader in the scene at all.
 *
 * Here the call of 10C6AE20 in the task becomes a job: bones copied (the task frees them), inputs and outputs by address. Batches of 128 vertices are
 * computed with the same kernels as before (bioshock_skinning.c). The range of the buffer remembers the job (r10_claim.c): the helpers write
 * it into the buffer's memory and into the Vulkan upload ring, a draw of the mesh binds the ring memory without a copy or a wait, the next submit
 * waits. Whoever reads or writes the buffer's own bytes (copy, Map of the same range, release) waits first. All jobs are finished when the scene
 * 10BD44A0 returns, so the mesh data are read inside the same render command as before. Outside of a scene, for any other target (10B1EA20 needs
 * its result at once), for morphed meshes (temporary vertices) and on GLES the task runs as before.
 */
#include "host.h"
#include "batch_queue.h"
#include <arm_neon.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>

#define SKIN_VERTEX 32u
#define SKIN_INDEX 8u
#define SKIN_MAX_BONES 256u
#define SKIN_BATCH 128u
#define SKIN_HELPERS 2

/* bioshock_skinning.c: `count` vertices with one bone (soft = 0) or four */
void void_bs2_skin_vertices(int soft, uint32_t src, uint32_t idx, uint32_t count, const uint8_t *bones, uint8_t *dst);
int r10_shadow_claim(uint32_t va, uint32_t bytes, uint32_t ticket, void (*wait)(uint32_t), uint8_t **ring);   /* r10_claim.c */
void r10_claims_end(void);
void void_native_worker_offload_begin(void);                                                  /* threads.c */
void void_native_worker_affinity_end(void);

typedef struct {
    uint32_t src, idx, array, target;                       /* guest addresses: vertices, influences, the stream's array, the mapped buffer */
    uint32_t rigid, count;                                  /* vertices [0, rigid) have one bone, [rigid, count) four */
    uint64_t fpcr;                                          /* rounding and denormal mode of the guest thread */
    uint8_t *ring;                                          /* the same bytes for the GPU, NULL = the draw copies them */
    uint8_t *scratch;                                       /* compare mode: the result goes here */
    uint32_t scratch_size;
    int unchecked;
    _Alignas(64) uint8_t bones[SKIN_MAX_BONES * 64u];
} skin_job;

static skin_job jobs[BQ_SLOTS];
static batch_queue queue;
static int async_mode = -1, in_scene;
static uint32_t settled;                                    /* every job up to this ticket is finished */
static uint64_t stat_jobs, stat_vertices, stat_batches, stat_helped, stat_waits, stat_rounds, stat_different, stat_refused, stat_ring;

static inline uint64_t get_fpcr(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline void set_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }

static void skin_batch(uint32_t slot, uint32_t batch)
{
    const skin_job *j = &jobs[slot];
    const uint32_t from = batch * SKIN_BATCH, to = j->count - from < SKIN_BATCH ? j->count : from + SKIN_BATCH;
    const uint32_t split = j->rigid < from ? from : j->rigid > to ? to : j->rigid;
    uint8_t *out = (j->scratch ? j->scratch : (uint8_t *)GPTR(j->array)) + (size_t)SKIN_VERTEX * from;
    const uint64_t fpcr = get_fpcr();
    if (fpcr != j->fpcr) set_fpcr(j->fpcr);
    if (split > from) void_bs2_skin_vertices(0, j->src + SKIN_VERTEX * from, j->idx + SKIN_INDEX * from, split - from, j->bones, out);
    if (to > split) void_bs2_skin_vertices(1, j->src + SKIN_VERTEX * split, j->idx + SKIN_INDEX * split, to - split, j->bones, out + (size_t)SKIN_VERTEX * (split - from));
    if (!j->scratch) memcpy((uint8_t *)GPTR(j->target) + (size_t)SKIN_VERTEX * from, out, (size_t)SKIN_VERTEX * (to - from));
    if (j->ring) memcpy(j->ring + (size_t)SKIN_VERTEX * from, out, (size_t)SKIN_VERTEX * (to - from));
    if (fpcr != j->fpcr) set_fpcr(fpcr);
}

static void *skin_helper(void *arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "bs2-skin", 0, 0, 0);
    bq_helper(&queue, NULL);
    return NULL;
}

static int skin_start(void)
{
    const char *env = getenv("BIOSHOCK_SKIN_ASYNC");
    async_mode = env && *env ? atoi(env) : 0;   /* 1 only after the review and a phone run */
    if (async_mode < 0 || async_mode > 3) async_mode = 1;
    queue.run = skin_batch;
    int helpers = 0;
    if (async_mode == 1 || async_mode == 2) {
        void_native_worker_offload_begin();
        for (int i = 0; i < SKIN_HELPERS; ++i) {
            pthread_t thread;
            if (!pthread_create(&thread, NULL, skin_helper, NULL)) { pthread_detach(thread); ++helpers; }
        }
        void_native_worker_affinity_end();
    }
    void_log("[void] BS2 skinning beside the render thread: BIOSHOCK_SKIN_ASYNC=%d, %d helpers", async_mode, helpers);
    return async_mode;
}

static void skin_compare(uint32_t ticket)
{
    skin_job *j = &jobs[ticket % BQ_SLOTS];
    j->unchecked = 0;
    const uint32_t bytes = SKIN_VERTEX * j->count;
    const uint8_t *array = (const uint8_t *)GPTR(j->array), *target = (const uint8_t *)GPTR(j->target);
    const uint8_t *ring = j->ring ? j->ring : j->scratch;
    if (!memcmp(j->scratch, array, bytes) && !memcmp(j->scratch, target, bytes) && !memcmp(j->scratch, ring, bytes)) return;
    uint32_t at = 0;
    while (j->scratch[at] == array[at] && j->scratch[at] == target[at] && j->scratch[at] == ring[at]) ++at;
    if (++stat_different <= 16)
        void_log("[void] BS2 skin async: job %u of %u vertices (%u rigid) differs first at vertex %u +%02X: helper %02X array %02X buffer %02X ring %02X",
                 ticket, j->count, j->rigid, at / 32u, at % 32u, j->scratch[at], array[at], target[at], ring[at]);
}

/* The job's bytes are complete when this returns. Called by render10 before a buffer's memory is read, written or freed. */
static void skin_wait(uint32_t ticket)
{
    uint32_t helped = 0;
    const uint32_t rounds = bq_wait(&queue, ticket, &helped);
    stat_helped += helped;
    if (rounds) { ++stat_waits; stat_rounds += rounds; }
    if (async_mode == 2 && atomic_load_explicit(&queue.published, memory_order_relaxed) - ticket < BQ_SLOTS && jobs[ticket % BQ_SLOTS].unchecked) skin_compare(ticket);
}

static void skin_wait_all(void)
{
    const uint32_t newest = atomic_load_explicit(&queue.published, memory_order_relaxed);
    if (settled == newest) return;
    if (newest - settled > BQ_SLOTS) settled = newest - BQ_SLOTS;
    while (settled != newest) skin_wait(++settled);
}

/* Entry (1) and end (0) of the scene 10BD44A0. An inner scene ends the outer one's permission: safe, only slower. */
void void_bs2_skin_scene(int begin)
{
    if (!begin && settled != atomic_load_explicit(&queue.published, memory_order_relaxed)) { skin_wait_all(); r10_claims_end(); }
    in_scene = begin;
}

/* 109F9430, before the stream's array is resized: a second fill of the same stream in one scene */
void void_bs2_skin_refill(uint32_t array)
{
    const uint32_t newest = atomic_load_explicit(&queue.published, memory_order_relaxed);
    if (settled == newest || !array) return;
    for (uint32_t t = newest - settled > BQ_SLOTS ? newest - BQ_SLOTS : settled; t != newest; ) if (jobs[++t % BQ_SLOTS].array == array) skin_wait(t);
}

static int apart(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) { return (uint64_t)a + a_size <= b || (uint64_t)b + b_size <= a; }

/* 10C4EA43, the call of 10C6AE20 (task +0C one-bone vertices, +10 four-bone vertices, +14 bones, +18 vertices, +1C influences, +20 bone matrices,
 * +24 the stream's array, +28 the mapped buffer, +2C temporary vertices). 1: the job is queued, with the copy into the buffer; the caller
 * goes on behind both. 0: the original runs. */
int void_bs2_skin_task(uint32_t task)
{
    if (!in_scene) return 0;
    const int mode = async_mode < 0 ? skin_start() : async_mode;
    if (!mode) return 0;
    const uint32_t rigid = MEM32(task + 0x0C), soft = MEM32(task + 0x10), bones = MEM32(task + 0x14), src = MEM32(task + 0x18), idx = MEM32(task + 0x1C);
    const uint32_t matrices = MEM32(task + 0x20), array = MEM32(task + 0x24), target = MEM32(task + 0x28);
    if (MEM32(task + 0x2C) || !array || !target || !matrices || !bones || bones > SKIN_MAX_BONES || rigid > 0x100000u || soft > 0x100000u || !(rigid + soft)) return 0;
    const uint32_t count = rigid + soft, bytes = SKIN_VERTEX * count;
    if ((uint64_t)array + bytes > 0xFFFFFFFFu || (uint64_t)target + bytes > 0xFFFFFFFFu || (uint64_t)src + bytes > 0xFFFFFFFFu) return 0;
    if (!apart(array, bytes, target, bytes) || !apart(array, bytes, src, bytes) || !apart(target, bytes, src, bytes) ||
        !apart(array, bytes, idx, SKIN_INDEX * count) || !apart(target, bytes, idx, SKIN_INDEX * count)) return 0;
    uint32_t ticket, helped = 0;
    const uint32_t before = atomic_load_explicit(&queue.published, memory_order_relaxed) + 1u;
    if (before > BQ_SLOTS && before - BQ_SLOTS > settled) { settled = before - BQ_SLOTS; skin_wait(settled); }
    skin_job *j = &jobs[bq_reserve(&queue, &ticket, &helped)];
    if (mode == 2 && j->scratch_size < bytes) {
        free(j->scratch);
        j->scratch = (uint8_t *)malloc(bytes);
        j->scratch_size = j->scratch ? bytes : 0;
        if (!j->scratch) return 0;
    }
    uint8_t *ring = NULL;
    if (!r10_shadow_claim(target, bytes, ticket, skin_wait, &ring)) { ++stat_refused; return 0; }
    j->ring = ring; stat_ring += ring != NULL;
    j->src = src; j->idx = idx; j->array = array; j->target = target; j->rigid = rigid; j->count = count;
    j->fpcr = get_fpcr();
    j->unchecked = mode == 2;
    memcpy(j->bones, GPTR(matrices), (size_t)64u * bones);
    const uint32_t batches = (count + SKIN_BATCH - 1u) / SKIN_BATCH;
    bq_publish(&queue, ticket, batches);
    ++stat_jobs; stat_vertices += count; stat_batches += batches;
    if (!(stat_jobs & 16383u) || stat_jobs == 64u)
        void_log("[void] BS2 skin async: %llu jobs (%llu into the ring), %llu refused, %llu vertices, %llu of %llu batches by the reader, %llu waits (%llu rounds), %llu different",
                 (unsigned long long)stat_jobs, (unsigned long long)stat_ring, (unsigned long long)stat_refused, (unsigned long long)stat_vertices, (unsigned long long)stat_helped, (unsigned long long)stat_batches,
                 (unsigned long long)stat_waits, (unsigned long long)stat_rounds, (unsigned long long)stat_different);
    return mode != 2;
}
