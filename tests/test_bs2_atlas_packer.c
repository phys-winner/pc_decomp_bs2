/* android/host/bioshock_atlas_packer.c (compiled in) against the lifted packer 10DA49A0: every call runs with the seam and without it on the same
 * state, and all registers, flags, both lists, the globals around them and the stack from the packer's frame up must be the same. Runner: test_bs2_atlas_packer.py */
#ifdef _WIN32
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#endif
#include "bs2_lifted.h"
#include <stdarg.h>
#include <time.h>
static char last_log[512];
static int logged;
#include "../android/host/bioshock_atlas_packer.c"

void void_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); ++logged; }
_Noreturn void void_fatal(const char *f, ...) { fprintf(stderr, "fatal: %s\n", f); exit(3); }
uint64_t void_perf_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void void_regs_save(void_regs *r)
{
    memset(r, 0, sizeof *r);
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->ebx = g_ebx; r->esp = g_esp; r->ebp = g_ebp; r->esi = g_esi; r->edi = g_edi; r->cur = g_cur_func;
    r->flag_k = g_flag_k; r->flag_a = g_flag_a; r->flag_b = g_flag_b; r->flag_cf = g_flag_cf;
}
void void_regs_load(const void_regs *r)
{
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_ebx = r->ebx; g_esp = r->esp; g_ebp = r->ebp; g_esi = r->esi; g_edi = r->edi; g_cur_func = r->cur;
    g_flag_k = r->flag_k; g_flag_a = r->flag_a; g_flag_b = r->flag_b; g_flag_cf = r->flag_cf;
}

/* ---- the guest around it: the engine's allocator object, both lists in blocks that move with every growth, the stack */
extern void sub_10DA49A0(void), seamed_10DA49A0(void), sub_10DA4730(void);
#define GLOBALS 0x119B8800u
#define ALLOCATOR 0x20000000u
#define VTABLE 0x20000100u
#define BITMAP 0x20100000u
#define LISTS 0x20200000u       /* covered: 2 blocks of 1 MB, then points: 2 blocks */
#define BLOCK 0x100000u
#define STACK 0x20700000u
#define STACK_SIZE 0x1000u
#define T_ALLOC 0x7FF00010u
#define T_REALLOC 0x7FF00020u
#define T_FREE 0x7FF00030u
#define T_MEMSET 0x7FF00040u
#define T_MEMMOVE 0x7FF00050u
static void t_alloc(void)
{
    const uint32_t size = MEM32(g_esp + 4u);
    g_eax = size == 0x40000u ? BITMAP : g_esi == COVERED ? LISTS : LISTS + 2u * BLOCK;
    if (size > BLOCK) { fprintf(stderr, "list too long for the test\n"); exit(2); }
    g_esp += 12u;
}
static void t_realloc(void)
{
    const uint32_t old = MEM32(g_esp + 4u), size = MEM32(g_esp + 8u);
    if (size > BLOCK) { fprintf(stderr, "list too long for the test\n"); exit(2); }
    g_eax = old ^ BLOCK;
    memcpy(GPTR(g_eax), GPTR(old), size);
    g_esp += 16u;
}
static void t_free(void) { g_esp += 8u; }
static void t_memset(void) { const uint32_t p = MEM32(g_esp + 4u); memset(GPTR(p), (int)MEM32(g_esp + 8u), MEM32(g_esp + 12u)); g_eax = p; g_esp += 4u; }
static void t_memmove(void) { const uint32_t p = MEM32(g_esp + 4u); memmove(GPTR(p), GPTR(MEM32(g_esp + 8u)), MEM32(g_esp + 12u)); g_eax = p; g_esp += 4u; }
void (*lifted_host_lookup(uint32_t va))(void)
{
    return va == T_ALLOC ? t_alloc : va == T_REALLOC ? t_realloc : va == T_FREE ? t_free : va == T_MEMSET ? t_memset : va == T_MEMMOVE ? t_memmove : NULL;
}
static void guest_ready(void)
{
    lifted_reserve();
#ifdef _WIN32
    const uint32_t ranges[][2] = { { 0x119B0000u, 0x10000u }, { 0x1183F000u, 0x1000u }, { 0x11446000u, 0x1000u }, { 0x20000000u, 0x800000u }, { 0, 0x10000u } };
    for (unsigned i = 0; i < 5; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); exit(2); }
#endif
    MEM32(0x1183F5F0u) = ALLOCATOR; MEM32(ALLOCATOR) = VTABLE;
    MEM32(VTABLE + 0x20u) = T_ALLOC; MEM32(VTABLE + 0x24u) = T_REALLOC; MEM32(VTABLE + 0x28u) = T_FREE;
    MEM32(0x11446644u) = T_MEMSET; MEM32(0x114463A4u) = T_MEMMOVE;
}
static void new_atlas(void)
{
    MEM32(0x119B8834u) = 0;
    g_esp = STACK + STACK_SIZE - 0x100u;
    PUSH32(g_esp, 0x10DA50D5u);
    sub_10DA4730();
}

/* ---- one call of the packer */
static uint64_t calls, placed_n, handled, tests_n, rounds_n;
static uint32_t args_at;
static int px, py;
static void call_frame(int w, int h)
{
    for (uint32_t i = 0; i < STACK_SIZE; i += 4) MEM32(STACK + i) = rnd();
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = 0;
    g_esp = STACK + STACK_SIZE - 0x200u;
    args_at = g_esp;
    PUSH32(g_esp, (uint32_t)h); PUSH32(g_esp, (uint32_t)w); PUSH32(g_esp, args_at + 0x40u); PUSH32(g_esp, args_at + 0x44u);
    PUSH32(g_esp, 0x10DA50EAu);
}
typedef struct shot { machine m; uint8_t globals[0x80], stack[STACK_SIZE], *lists; size_t cn, pn; uint32_t c, p; } shot;
static void shot_take(shot *s, int extra)
{
    s->m = machine_now();
    memcpy(s->globals, GPTR(GLOBALS), sizeof s->globals); memcpy(s->stack, GPTR(STACK), STACK_SIZE);
    s->c = MEM32(COVERED); s->p = MEM32(POINTS);
    const int cn = (int32_t)MEM32(COVERED + 4u), pn = (int32_t)MEM32(POINTS + 4u);
    s->cn = cn < 0 || !s->c ? 0 : ((size_t)cn + extra) * 16u; s->pn = pn < 0 || !s->p ? 0 : ((size_t)pn + extra) * 8u;
    s->lists = realloc(s->lists, s->cn + s->pn + 1u);
    memcpy(s->lists, GPTR(s->c), s->cn); memcpy(s->lists + s->cn, GPTR(s->p), s->pn);
}
static void shot_back(const shot *s)
{
    machine_set(&s->m);
    memcpy(GPTR(GLOBALS), s->globals, sizeof s->globals); memcpy(GPTR(STACK), s->stack, STACK_SIZE);
    memcpy(GPTR(s->c), s->lists, s->cn); memcpy(GPTR(s->p), s->lists + s->cn, s->pn);
}
static void differs(const char *what, int w, int h, const shot *n, const shot *o)
{
    fprintf(stderr, "DIFFERENT (%s): %d x %d, %u covered, %u points, mode %d, call %llu\n", what, w, h, MEM32(COVERED + 4u), MEM32(POINTS + 4u), packer_mode, (unsigned long long)calls);
    machine_print("seam  ", &n->m); machine_print("lifted", &o->m);
    exit(1);
}
/* What the original's search costs, by its own order (for the comparison with the phone's counters only) */
static void cost(int w, int h)
{
    const int cn = (int)MEM32(COVERED + 4u), pn = (int)MEM32(POINTS + 4u);
    const int32_t (*c)[4] = GPTR(MEM32(COVERED)), (*p)[2] = GPTR(MEM32(POINTS));
    for (int i = 0; i < pn; ++i) {
        const int x0 = p[i][0], y0 = p[i][1], x1 = x0 + w, y1 = y0 + h;
        int k = cn - 1;
        ++tests_n;
        if (x1 > EDGE || y1 > EDGE) continue;
        for (; k >= 0; --k) { ++rounds_n; if (x0 < c[k][1] && x1 > c[k][0] && y0 < c[k][3] && y1 > c[k][2]) break; }
        if (k < 0) return;
    }
}
static shot before, native, original;
static int both(int w, int h)
{
    const uint64_t own = own_way;
    call_frame(w, h);
    shot_take(&before, 2);
    seamed_10DA49A0();
    shot_take(&native, 0);
    handled += own_way == own;
    shot_back(&before);
    sub_10DA49A0();
    shot_take(&original, 0);
    ++calls;
    if (memcmp(&native.m, &original.m, sizeof native.m)) differs("registers", w, h, &native, &original);
    if (memcmp(native.globals, original.globals, sizeof native.globals)) differs("globals", w, h, &native, &original);
/* The caller's stack and the whole frame of the packer: return address, ebp, 0x20 bytes of locals, 3 registers. Below it lie only the pushes of
     * calls that have ended (10DA2EE0 pushes two registers more when it gets to the rectangles than when the point leaves the atlas). */
    const size_t from = args_at - 20u - 4u - 0x20u - 12u - STACK;
    if (memcmp(native.stack + from, original.stack + from, STACK_SIZE - from)) differs("stack", w, h, &native, &original);
    if (native.cn != original.cn || native.pn != original.pn || memcmp(native.lists, original.lists, native.cn + native.pn)) differs("lists", w, h, &native, &original);
    if (!(g_eax & 0xFFu)) return 0;
    py = (int)MEM32(args_at + 0x40u); px = (int)MEM32(args_at + 0x44u);
    ++placed_n;
    return 1;
}
static int alone(void (*packer)(void), int w, int h)
{
    g_esp = STACK + STACK_SIZE - 0x200u;
    args_at = g_esp;
    PUSH32(g_esp, (uint32_t)h); PUSH32(g_esp, (uint32_t)w); PUSH32(g_esp, args_at + 0x40u); PUSH32(g_esp, args_at + 0x44u); PUSH32(g_esp, 0x10DA50EAu);
    packer();
    return g_eax & 0xFFu;
}

/* ---- inputs */
typedef struct glyph { int w, h, done; } glyph;
static int by_size(const void *a, const void *b) { const glyph *x = a, *y = b; return y->w + y->h - x->w - x->h; }        /* 10DA2670 */
static int span(int lo, int hi) { return lo + (int)below((uint32_t)(hi - lo + 1)); }
/* The order of 10DA5000: the largest glyph that is left, then every other one that is left; a new atlas when none fits. */
static void movie(glyph *g, int n, int (*pack)(int, int), int atlas_limit)
{
    qsort(g, (size_t)n, sizeof *g, by_size);
    for (int i = 0; i < n; ++i) g[i].done = 0;
    int atlases = 1;
    new_atlas();
    for (int first = 0; first < n;) {
        int i = first;
        while (i < n && (g[i].done || !pack(g[i].w, g[i].h))) ++i;
        if (i == n) {
            if (++atlases > atlas_limit) return;
            const int empty = MEM32(COVERED + 4u) == 0;
            new_atlas();
            if (empty) ++first;             /* larger than an atlas: the game would never end, the test leaves it out */
            continue;
        }
        g[i].done = 1;
        while (first < n && g[first].done) ++first;
    }
}
static void glyphs(glyph *g, int n, int kind)
{
    const int w = span(1, 90), h = span(1, 90);
    for (int i = 0; i < n; ++i) {
        int a = 0, b = 0;
        switch (kind) {
        case 0: a = span(10, 60); b = span(10, 60); break;
        case 1: a = span(1, 6); b = span(1, 6); break;                /* small: many points */
        case 2: a = w; b = h; break;                                  /* all the same */
        case 3: a = span(100, 512); b = span(1, 512); break;          /* large */
        case 4: a = span(1, 512); b = span(1, 4); if (below(2)) { int t = a; a = b; b = t; } break;     /* thin */
        case 5: a = span(20, 80); b = 40 + (int)below(3); break;      /* one line of text */
        case 6: a = below(3) ? span(500, 520) : 512; b = below(3) ? span(500, 520) : 512; break;        /* around the edge */
        default: a = 1 << below(10); b = 1 << below(10); break;       /* 1 .. 512, exact fits */
        }
        g[i] = (glyph){ a, b, 0 };
    }
}
static void lists_set(int cn, int pn) { MEM32(COVERED + 4u) = (uint32_t)cn; MEM32(COVERED + 8u) = 4000; MEM32(POINTS + 4u) = (uint32_t)pn; MEM32(POINTS + 8u) = 4000; }
static int odd(void) { static const int32_t v[] = { 0, 1, -1, 2, 511, 512, 513, 1024, 65535, 65536, 65537, INT32_MAX, INT32_MAX - 512, INT32_MIN, INT32_MIN + 1, -512 }; return v[below(16)]; }
/* A sum that wraps lets a far point fit, and the original then slides it to the left cell by cell, up to 2^31 of them: not asked for. */
static uint64_t left_out;
static int ends_soon(int w, int h)
{
    const int cn = (int)MEM32(COVERED + 4u), pn = (int)MEM32(POINTS + 4u);
    const int32_t (*c)[4] = GPTR(MEM32(COVERED)), (*p)[2] = GPTR(MEM32(POINTS));
    for (int i = 0; i < pn; ++i) {
        const int32_t x0 = p[i][0], y0 = p[i][1], x1 = (int32_t)((uint32_t)x0 + (uint32_t)w), y1 = (int32_t)((uint32_t)y0 + (uint32_t)h);
        int k = 0;
        if (x1 > EDGE || y1 > EDGE) continue;
        while (k < cn && !(x0 < c[k][1] && x1 > c[k][0] && y0 < c[k][3] && y1 > c[k][2])) ++k;
        if (k == cn) return x0 <= 4096;
    }
    return 1;
}
/* Lists that the packer never makes: overlapping and empty rectangles, points in them, on the edge, outside; sizes of every kind */
static void wild(int rounds, int hostile)
{
    for (int k = 0; k < rounds; ++k) {
        void_bs2_atlas_done();                          /* the native part knows only lists that grow by the end */
        new_atlas();
        const int cn = below(8) ? (int)below(40) : 0, pn = below(10) ? 1 + (int)below(60) : 0;
        lists_set(cn, pn);
        MEM32(COVERED) = LISTS;
        for (int i = 0; i < cn; ++i) {
            int x0 = span(0, 511), y0 = span(0, 511), x1 = span(x0 + 1, 512), y1 = span(y0 + 1, 512);
            if (below(4)) { x1 = x0 + 1 + (x1 - x0) / 9; y1 = y0 + 1 + (y1 - y0) / 9; }
            int32_t r[4] = { x0, x1, y0, y1 };
            if (hostile && !below(40)) r[below(4)] = odd();
            memcpy(GPTR(LISTS + 16u * (uint32_t)i), r, 16);
        }
        for (int i = 0; i < pn; ++i) {
            int32_t p[2] = { span(0, 512), span(0, 512) };
            if (hostile && !below(60)) p[below(2)] = odd();
            memcpy(GPTR(MEM32(POINTS) + 8u * (uint32_t)i), p, 8);
        }
        for (int i = 0; i < 12; ++i) {
            int w = below(3) ? span(1, 60) : span(1, 513), h = below(3) ? span(1, 60) : span(1, 513);
            if (hostile && !below(4)) w = odd();
            if (hostile && !below(4)) h = odd();
            if (ends_soon(w, h)) both(w, h); else ++left_out;
        }
    }
}

static uint64_t hash;
static void (*bench_packer)(void);
static int pack_alone(int w, int h) { const int ok = alone(bench_packer, w, h); hash = hash * 1099511628211ull + (ok ? MEM32(args_at + 0x40u) * 513u + MEM32(args_at + 0x44u) + 1u : 0u); ++calls; placed_n += (unsigned)ok; return ok; }
static int pack_cost(int w, int h) { cost(w, h); return pack_alone(w, h); }
static int glyphs_n = 640, size_lo = 20, size_hi = 44;
static void start_like(glyph *g, int movies, int (*pack)(int, int))
{
    rng_state = 77;
    for (int m = 0; m < movies; ++m) {
        for (int i = 0; i < glyphs_n; ++i) g[i] = (glyph){ span(size_lo, size_hi), span(size_lo + 4, size_hi + 6), 0 };
        movie(g, glyphs_n, pack, 1000);
        void_bs2_atlas_done();
    }
}

int main(int argc, char **argv)
{
    const int seed = argc > 1 ? atoi(argv[1]) : 1, rounds = argc > 2 ? atoi(argv[2]) : 40;
    static glyph g[4096];
    guest_ready();
    rng_state = 0x9E3779B9u * (uint32_t)seed | 1u;
    for (int mode = 1; mode <= 2; ++mode) {
        packer_mode = mode;
        for (int kind = 0; kind < 8; ++kind) {
            calls = placed_n = handled = 0;
            for (int k = 0; k < (mode == 1 ? rounds : rounds / 8 + 1); ++k) {
                const int n = kind == 1 ? span(1, 900) : kind == 3 || kind == 6 ? span(1, 30) : span(1, 260);
                glyphs(g, n, kind);
                movie(g, n, both, 4);
                if (below(2)) void_bs2_atlas_done();
            }
            printf("mode %d kind %d: %llu calls, %llu placed, %llu by the tables\n", mode, kind, (unsigned long long)calls, (unsigned long long)placed_n, (unsigned long long)handled);
            if (handled != calls) { fprintf(stderr, "the original's own way in a normal input\n"); return 1; }
        }
        for (int hostile = 0; hostile < 2; ++hostile) {
            calls = placed_n = handled = left_out = 0;
            wild(rounds * 20, hostile);
            printf("mode %d wild lists%s: %llu calls (%llu left out), %llu placed, %llu by the tables\n", mode, hostile ? ", odd numbers" : "", (unsigned long long)calls, (unsigned long long)left_out, (unsigned long long)placed_n, (unsigned long long)handled);
        }
        if (differences) { fprintf(stderr, "mode 2 reports: %s\n", last_log); return 1; }
    }
    /* mode 2 must see a wrong table */
    glyphs(g, 60, 0);
    void_bs2_atlas_done();
    movie(g, 60, both, 1);
    both(EDGE, EDGE);              /* does not fit: the lists and with them the tables stay */
    for (int i = 0; i < heights * points_room; ++i) wide[i] = EDGE;
    for (int i = 0; i < points_n; ++i) lowest[i] = EDGE;
    logged = 0;
    both(EDGE, EDGE);
    if (!differences || !logged || !strstr(last_log, "DIFFERENT")) { fprintf(stderr, "mode 2 missed a wrong table\n"); return 1; }
    printf("mode 2 sees a wrong table: %s\n", last_log);
    void_bs2_atlas_done();
    printf("mode 2's line: %s\n", last_log);
    differences = 0;
    if (argc > 3) {         /* one start, made up: how much work it is, and both ways alone */
        const int movies = atoi(argv[3]);
        if (argc > 6) { glyphs_n = atoi(argv[4]); size_lo = atoi(argv[5]); size_hi = atoi(argv[6]); }
        uint64_t t[2], sum[2];
        for (int k = 0; k < 2; ++k) {
            packer_mode = k; bench_packer = k ? seamed_10DA49A0 : sub_10DA49A0; hash = 0; calls = placed_n = 0;
            const uint64_t from = void_perf_now_ns();
            start_like(g, movies, pack_alone);
            t[k] = void_perf_now_ns() - from; sum[k] = hash;
        }
        printf("made-up start: %llu searches, %llu placed; original %.1f ms, seam %.1f ms, results %s\n", (unsigned long long)calls, (unsigned long long)placed_n, t[0] / 1e6, t[1] / 1e6, sum[0] == sum[1] ? "equal" : "DIFFERENT");
        if (sum[0] != sum[1]) return 1;
        start_like(g, movies, pack_cost);
        printf("its work: %llu rectangle tests, %llu rounds (the phone's start: 438967 searches, 1782 placed, 82139305 tests, 6167701146 rounds)\n", (unsigned long long)tests_n, (unsigned long long)rounds_n);
    }
    puts("PASS");
    return 0;
}
