/* BS2 skinning beside the render thread (android/host/bioshock_skin_async.c) against the lifted task 10C4E9D0: every vertex of the stream's array and
 * of the mapped buffer at the first read and at the end of the scene, registers, stack, the bytes around; the bones are overwritten right
 * after the call as if the engine had freed them. tests/test_bs2_rhi_leaves.py builds it (--only skin). Run: test rounds seed [mode] */
#include "bs2_lifted.h"
#include <stdarg.h>
static int complaints;
void void_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    if (strstr(format, "differs")) ++complaints;
    if (getenv("VERBOSE")) { vprintf(format, ap); putchar('\n'); }
    va_end(ap);
}
#include "../android/host/bioshock_skinning.c"
#include "../android/host/bioshock_skin_async.c"

void seamed_10C4E9D0(void);
void sub_10C4E9D0(void);
void void_native_worker_offload_begin(void) { }
void void_native_worker_affinity_end(void) { }

enum { STACK = 0x100000, STACK_SIZE = 0x4000, TIB = 0x180000, ALLOCATOR = 0x190000, TASKS = 0x200000, BONES = 0x300000, DATA = 0x1000000, DATA_END = 0x8000000,
       ALLOC = 0xF0000000, PRINT = 0xF0000010, MEMCPY = 0xF0000020, MESHES = 90, GUARD = 64 };
static struct mesh { uint32_t rigid, soft, bones, src, idx, array, target, task, bytes, pending; uint8_t *want, *ring; int claim, taken, settled, same_as; } mesh[MESHES];
static int current;
static uint32_t info_next;
static void (*wait_for)(uint32_t);

static int scene_ended;
void r10_claims_end(void) { scene_ended = 1; }
int r10_shadow_claim(uint32_t va, uint32_t bytes, uint32_t ticket, void (*wait)(uint32_t), uint8_t **ring)
{
    struct mesh *m = &mesh[current];
    if (va != m->target || bytes != m->bytes || !ticket) { fprintf(stderr, "claim of %08X+%X\n", va, bytes); exit(1); }
    *ring = NULL;
    if (!m->claim) return 0;
    if (m->pending) { fprintf(stderr, "claimed twice\n"); exit(1); }
    m->pending = ticket; wait_for = wait;
    if (below(4)) { m->ring = (uint8_t *)malloc(bytes + 2 * GUARD); memset(m->ring, 0xA5, bytes + 2 * GUARD); *ring = m->ring + GUARD; }
    return 1;
}
static void allocate(void) { g_eax = info_next; info_next += 32; g_esp += 12u; }
static void print(void) { g_esp += 4u; }
static void import_memcpy(void) { const uint32_t *a = (const uint32_t *)GPTR(g_esp + 4u); memmove(GPTR(a[0]), GPTR(a[1]), a[2]); g_eax = a[0]; g_esp += 4u; }
void (*lifted_host_lookup(uint32_t va))(void) { return va == ALLOC ? allocate : va == PRINT ? print : va == MEMCPY ? import_memcpy : NULL; }
void sub_10D0D6B0(void) { g_esp += 4u; }

static uint32_t size_of(void)
{
    static const uint32_t edge[] = { 0, 1, 2, 63, 64, 127, 128, 129, 255, 256, 257, 383, 384, 511, 512, 513, 640, 1023, 1025 };
    return below(3) ? edge[below(sizeof edge / sizeof *edge)] : below(2600);
}
static float number(void)
{
    if (!below(400)) { static const uint32_t odd[] = { 0x7FC00000, 0x7F800000, 0xFF800000, 0x80000000, 1, 0x00700000, 0x7F7FFFFF }; float f; memcpy(&f, &odd[below(7)], 4); return f; }
    return ((float)rnd() / 4294967296.0f - 0.5f) * (below(4) ? 2.0f : 4000.0f);
}
static void fail(const char *what, int i, uint32_t at) { fprintf(stderr, "%s: mesh %d (%u + %u vertices, %u bones) byte %u\n", what, i, mesh[i].rigid, mesh[i].soft, mesh[i].bones, at); exit(1); }
static void same(const char *what, int i, uint32_t va)
{
    const uint8_t *got = (const uint8_t *)GPTR(va);
    for (uint32_t k = 0; k < mesh[i].bytes; ++k) if (got[k] != mesh[i].want[k]) fail(what, i, k);
    for (int k = 1; k <= GUARD; ++k) if (got[-k] != 0xA5 || got[mesh[i].bytes + k - 1] != 0xA5) fail("bytes around", i, (uint32_t)k);
}
static void settle(int i) { struct mesh *m = &mesh[i]; if (m->pending) { const uint32_t t = m->pending; m->pending = 0; wait_for(t); } }
static void junk(uint32_t va, uint32_t bytes) { uint8_t *p = (uint8_t *)GPTR(va); memset(p - GUARD, 0xA5, bytes + 2 * GUARD); for (uint32_t k = 0; k < bytes; k += 3) p[k] = (uint8_t)rnd(); }
static void bones_make(const struct mesh *m, uint32_t seed)
{
    const uint32_t keep = rng_state; rng_state = seed;
    for (uint32_t k = 0; k < 16 * m->bones; ++k) { float f = number(); memcpy(GPTR(MEM32(m->task + 0x20) + 4 * k), &f, 4); }
    rng_state = keep;
}
static machine call(void (*fn)(void), const struct mesh *m)
{
    g_esp = STACK + STACK_SIZE - 64 - 16 * (m->task & 3); g_ecx = m->task;
    g_ebx = 0x11111111; g_esi = 0x22222222; g_edi = 0x33333333; g_ebp = 0x44444444; g_eax = 0x55555555; g_edx = 0x66666666;
    MEM32(g_esp) = 0xCAFE0001u;
    const uint32_t esp = g_esp;
    fn();
    if (g_esp != esp + 4u || g_ebx != 0x11111111 || g_esi != 0x22222222 || g_edi != 0x33333333 || g_ebp != 0x44444444) { fprintf(stderr, "registers after the task: esp %08X (%08X)\n", g_esp, esp); exit(1); }
    machine r = machine_now();
    r.r[1] = r.r[2] = 0; memset(r.xmm, 0, sizeof r.xmm);                        /* ecx, edx and xmm are free after the call (10BE62C5) */
    return r;
}

int main(int argc, char **argv)
{
    const int rounds = (argc > 1 ? atoi(argv[1]) : 40) / 100 + 1, seed = argc > 2 ? atoi(argv[2]) : 1;
    const int mode = argc > 3 ? atoi(argv[3]) : seed % 3 + 1;
    char text[4]; snprintf(text, sizeof text, "%d", mode); setenv("BIOSHOCK_SKIN_ASYNC", text, 1);
    rng_state = 0x9E3779B9u * (uint32_t)seed + 1;
    lifted_reserve();
    g_fs_base = TIB;
    MEM32(0x1183F5F0) = ALLOCATOR; MEM32(ALLOCATOR) = ALLOCATOR + 16; MEM32(ALLOCATOR + 16 + 8) = ALLOC; MEM32(0x1144641C) = PRINT; MEM32(0x114465CCu) = MEMCPY;
    uint64_t taken = 0, refused = 0, vertices = 0, early = 0, in_ring = 0;
    for (int round = 0; round < rounds; ++round) {
        const int n = 1 + (int)below(below(4) ? 30 : MESHES);
        const uint64_t fpcr = (uint64_t)below(2) << 24 | (uint64_t)(below(2) ? 0 : 1 + below(3)) << 22;   /* flush to zero, rounding */
        for (int k = 0; k < 12; ++k) {
            static const float base[3] = { 1.0f / 127.5f, 127.5f, 1.0f };
            static const uint32_t at[3] = { 0x1183A340u, 0x1183A350u, 0x1183A370u };
            const float f = k % 4 == 3 && below(2) ? 0.0f : base[k / 4]; memcpy(GPTR(at[k / 4] + 4u * (uint32_t)(k % 4)), &f, 4);
        }
        const double c = 1.0 / 255.0; memcpy(GPTR(0x1148D270u), &c, 8);
        uint32_t at = DATA + GUARD; info_next = TASKS + 0x80000;
        uint32_t bone_seed[MESHES];
        set_fpcr(fpcr);
        for (int i = 0; i < n; ++i) {
            struct mesh *m = &mesh[i];
            free(m->want); free(m->ring); memset(m, 0, sizeof *m);
            m->rigid = below(5) ? size_of() : 0; m->soft = below(5) ? size_of() : 0;
            if (!(m->rigid + m->soft)) m->rigid = 1;
            m->bones = below(8) ? 1 + below(75) : 1 + below(256);
            m->bytes = 32 * (m->rigid + m->soft); m->want = malloc(m->bytes);
            m->task = TASKS + 0x40u * (uint32_t)i + (below(2) ? 0 : 1) * 0;
            m->src = at; at += m->bytes; m->idx = at; at += (8 * (m->rigid + m->soft) + 15) & ~15u; at += GUARD;
            m->array = at; at += m->bytes + 2 * GUARD; m->target = at + (below(6) ? 0 : 4); at += m->bytes + 2 * GUARD + 16;
            if (at > DATA_END) { fprintf(stderr, "too much data\n"); return 1; }
            for (uint32_t v = 0; v < m->rigid + m->soft; ++v) {
                for (int k = 0; k < 3; ++k) { const float f = number(); memcpy(GPTR(m->src + 32 * v + 4u * (uint32_t)k), &f, 4); }
                for (int k = 3; k < 8; ++k) MEM32(m->src + 32 * v + 4u * (uint32_t)k) = rnd();
                for (int k = 0; k < 4; ++k) { MEM8(m->idx + 8 * v + (uint32_t)k) = (uint8_t)below(m->bones); MEM8(m->idx + 8 * v + 4u + (uint32_t)k) = (uint8_t)(below(3) ? rnd() : 0); }
            }
            const uint32_t f[13] = { 0, 0, 0, m->rigid, m->soft, m->bones, m->src, m->idx, BONES + 0x4000u * (uint32_t)i, m->array, m->target, 0, 0 };
            memcpy(GPTR(m->task), f, sizeof f);
            bone_seed[i] = rnd() | 1; bones_make(m, bone_seed[i]);
            m->claim = below(10) != 0;
            junk(m->array, m->bytes); junk(m->target, m->bytes);
        }
        machine want[MESHES];
        for (int i = 0; i < n; ++i) {
            struct mesh *m = &mesh[i];
            want[i] = call(sub_10C4E9D0, m);
            memcpy(m->want, GPTR(m->array), m->bytes);
            same("original array", i, m->array); same("original buffer", i, m->target);
            junk(m->array, m->bytes); junk(m->target, m->bytes);
            vertices += m->rigid + m->soft;
        }
        if (!below(6)) {                                                        /* outside of a scene nothing is queued */
            current = 0; mesh[0].claim = 1;
            const machine got = call(seamed_10C4E9D0, &mesh[0]);
            if (mesh[0].pending || memcmp(&got, &want[0], sizeof got)) { fprintf(stderr, "queued outside of a scene\n"); return 1; }
            same("outside array", 0, mesh[0].array); same("outside buffer", 0, mesh[0].target);
            junk(mesh[0].array, mesh[0].bytes); junk(mesh[0].target, mesh[0].bytes);
        }
        void_bs2_skin_scene(1);
        for (int i = 0; i < n; ++i) {
            struct mesh *m = &mesh[i];
            current = i;
            const int morphed = !below(12);
            if (morphed) MEM32(m->task + 0x2C) = 0x12345678u;
            const machine got = call(seamed_10C4E9D0, m);
            if (memcmp(&got, &want[i], sizeof got)) { fprintf(stderr, "state after the task\n"); machine_print("native", &got); machine_print("lifted", &want[i]); return 1; }
            m->taken = m->pending != 0;
            if (m->taken != (m->claim && !morphed)) { fprintf(stderr, "taken %d claim %d morphed %d\n", m->taken, m->claim, morphed); return 1; }
            taken += m->taken; refused += !m->taken;
            if (!m->taken || mode == 2) { same("array at once", i, m->array); same("buffer at once", i, m->target); }
            memset(GPTR(MEM32(m->task + 0x20)), 0xFF, 64u * m->bones);         /* freed and used again */
            memset(GPTR(MEM32(m->task + 0x30)), 0xFF, 32u);
            while (!below(4)) {                                                 /* a draw, a copy or a second fill in between */
                const int k = (int)below((uint32_t)i + 1);
                if (mesh[k].pending) ++early;
                if (below(3)) { settle(k); same("buffer at the first read", k, mesh[k].target); same("array at the first read", k, mesh[k].array); }
                else { void_bs2_skin_refill(mesh[k].array); mesh[k].settled = 1; same("array at a refill", k, mesh[k].array); }
            }
        }
        for (int k = (int)below((uint32_t)n + 1); k--; ) { const int i = (int)below((uint32_t)n); settle(i); same("buffer at a draw", i, mesh[i].target); }
        if (mode == 2 && complaints) { fprintf(stderr, "the compare mode reports a difference\n"); return 1; }
        int planted = -1;
        if (mode == 2) for (int i = n - 1; i >= 0 && i > n - 60; --i) if (mesh[i].pending && !mesh[i].settled) { MEM8(mesh[i].target + below(mesh[i].bytes)) ^= 1u << below(8); planted = i; break; }
        scene_ended = 0;
        void_bs2_skin_scene(0);
        if (planted >= 0) { if (complaints != 1) { fprintf(stderr, "a planted difference was not reported (%d)\n", complaints); return 1; } complaints = 0; }
        for (int i = 0; i < n; ++i) if (i != planted) { same("array after the scene", i, mesh[i].array); same("buffer after the scene", i, mesh[i].target); }
        for (int i = 0; i < n; ++i) if (mesh[i].ring) {
            for (uint32_t k = 0; k < mesh[i].bytes; ++k) if (mesh[i].ring[GUARD + k] != mesh[i].want[k]) fail("ring after the scene", i, k);
            for (uint32_t k = 0; k < GUARD; ++k) if (mesh[i].ring[k] != 0xA5 || mesh[i].ring[GUARD + mesh[i].bytes + k] != 0xA5) fail("bytes around the ring", i, k);
            ++in_ring;
        }
        for (int i = 0; i < n; ++i) if (mesh[i].taken && !scene_ended) { fprintf(stderr, "the end of the scene was not reported\n"); return 1; }
        set_fpcr(0);
    }
    printf("mode %d: %d scenes, %llu jobs (%llu into the ring), %llu refused, %llu vertices, %llu read early; %llu of %llu batches by the reader: all equal\n", mode, rounds, (unsigned long long)taken, (unsigned long long)in_ring,
           (unsigned long long)refused, (unsigned long long)vertices, (unsigned long long)early, (unsigned long long)stat_helped, (unsigned long long)stat_batches);
    return 0;
}
