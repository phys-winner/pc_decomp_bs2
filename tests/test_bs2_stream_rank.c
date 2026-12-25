/* The content streamer's weights, ranks and sort (host/bioshock_stream_rank.c) against the lifted code: 10B91310 alone, and all of 10B94410 with its
 * seams against 10B94410 without them (with the lifted qsort of msvcr80). Compared: every guest byte, the registers that a callee keeps, the stack
 * pointer, the x87 depth. eax, ecx, edx, flags and xmm0-7 are free: all callers write them before they read them (10B94AF1, 10B94DC6, 10B9527F,
 * 10B94B77, 10B95368). A NaN counts as equal to a NaN. tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include "../android/host/bioshock_stream_rank.c"
#include <stdarg.h>

void sub_10B94410(void); void seamed_10B94410(void); void seamed_10B91310(void);
enum { STACK = 0x100000, STACK_SIZE = 0x4000, TIB = 0x180000, OBJ = 0x200000, OBJ_SIZE = 0x60000,
       LEVEL = OBJ, TABLE = OBJ + 0x5000, WORLD = OBJ + 0x5100, ROWS = OBJ + 0x5300, CELLS = OBJ + 0x5400, OBJECT = OBJ + 0x7000, EAR = OBJ + 0x7100,
       ELEMENTS = OBJ + 0x7200, LIST = OBJ + 0x7220, HEAP_NOW = OBJ + 0x7240, HEAP_TABLE = OBJ + 0x7260, HEAP_OBJECT = OBJ + 0x7280,
       DATA = OBJ + 0x8000, RECORDS = OBJ + 0xA000, WEIGHTS = OBJ + 0x12000, RESOURCES = OBJ + 0x18000, HEAP = OBJ + 0x48000, REALLOC = 0xF0000000 };
enum { MOST = 1500, RESOURCE_SIZE = 0x120, MOST_RESOURCES = 600 };

static int different_logged;
void void_log(const char *format, ...) { if (strstr(format, "DIFFERENT")) ++different_logged; }

/* GMalloc->Realloc(old, size, align): always a new block, as the array grows */
static void realloc_host(void)
{
    const uint32_t old = MEM32(g_esp + 4), size = MEM32(g_esp + 8), at = MEM32(HEAP_NOW), had = 4u * MEM32(LIST + 8);
    MEM32(HEAP_NOW) = at + ((size + 15u) & ~15u);
    if (MEM32(HEAP_NOW) > OBJ + OBJ_SIZE) { fprintf(stderr, "heap of the test too small\n"); exit(2); }
    if (old) memcpy(GPTR(at), GPTR(old), had < size ? had : size);
    g_eax = at; g_ecx = 0xC1C1C1C1u; g_edx = 0xD1D1D1D1u;
    g_esp += 16;
}
void (*lifted_host_lookup(uint32_t va))(void) { return va == REALLOC ? realloc_host : NULL; }

static uint32_t cases[8];
static float number(void)
{
    static const uint32_t edge[] = { 0, 0x80000000u, 1, 0x007FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F7FFFFFu, 0x3F800000u, 0xBF800000u, 0x3F7FFFFFu,
                                     0x3F800001u, 0x5F000000u, 0x4F000000u, 0x4EFFFFFFu, 0xDF000000u };
    float v;
    if (!below(40)) { memcpy(&v, &edge[below(sizeof edge / sizeof *edge)], 4); return v; }
    v = (float)(int32_t)rnd() / 2147483648.0f;
    switch (below(4)) { case 0: return v; case 1: return v * 100.0f; case 2: return v * 5000.0f; default: return v * 60000.0f; }
}
static void put(uint32_t at, float v) { memcpy(GPTR(at), &v, 4); }
static int same_float(uint32_t a, uint32_t b) { return a == b || ((a & 0x7FFFFFFFu) > 0x7F800000u && (b & 0x7FFFFFFFu) > 0x7F800000u); }

static void compare(const char *what, void (*native)(void), void (*lifted)(void), uint32_t nan_at)
{
    machine start = machine_now();
    areas_keep();
    lifted();
    const machine want = machine_now();
    areas_first();
    areas_restore();
    machine_set(&start);
    native();
    const machine got = machine_now();
    if (nan_at) {
        uint32_t w; memcpy(&w, areas[0].first + (nan_at - OBJ), 4);
        if (same_float(w, MEM32(nan_at))) MEM32(nan_at) = w;
    }
    int bad = areas_differ(0, want.r[4]) || got.fp_sp != want.fp_sp || got.fp_top != want.fp_top || got.fs0 != want.fs0 || got.cw != want.cw || got.mxcsr != want.mxcsr;
    for (int i = 3; i < 8; ++i) bad |= got.r[i] != want.r[i];
    if (bad) { fprintf(stderr, "%s: different\n", what); machine_print("start ", &start); machine_print("native", &got); machine_print("lifted", &want); exit(1); }
}
static void begin(void)
{
    g_esp = STACK + STACK_SIZE - 0x400; g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd(); g_eax = rnd(); g_ecx = rnd(); g_edx = rnd();
    for (uint32_t i = 0; i < 0x400; i += 4) MEM32(g_esp + i) = rnd();
}

static void weight_case(int mode)
{
    const uint32_t zones = 1 + below(6), zone = below(8) ? below(zones) : (uint32_t)((int32_t)below(10) - 2), ear = below(8) ? below(zones) : (uint32_t)((int32_t)below(10) - 2);
    begin();
    MEM32(LEVEL + 0x42D0) = below(4) ? TABLE : 0; MEM32(LEVEL + 0xB8) = WORLD; MEM32(WORLD + 0x154) = zones;
    const int rows = (int)below(2);
    MEM32(TABLE + 0x48) = rows ? zones : zones + 1 + below(3); MEM32(TABLE + 0x44) = ROWS; MEM32(TABLE + 0x50) = zones; MEM32(TABLE + 0x38) = CELLS;
    /* negative zone numbers pass the signed test of the original: give the memory in front of the tables a meaning, too */
    for (uint32_t z = 0; z < 10; ++z) MEM32(ROWS + 12u * z - 24u) = CELLS + 0x200u + 0x100u * z;
    for (uint32_t i = 0; i < 0x1000; i += 4) put(CELLS + i, below(3) ? (float)fabsf(number()) : number());
    for (uint32_t i = 0; i < 0x40; i += 4) put(OBJECT + i, number());
    MEM32(OBJECT + 0x10) = rnd();
    if (!below(4)) {                    /* the object stands in the door: distance 0 */
        const uint32_t step = rows ? 16u : 44u;
        for (uint32_t at = CELLS + 4u; at + 12u <= CELLS + 0x1000u; at += step) if (below(3)) memcpy(GPTR(at), GPTR(OBJECT + 0x14u), 12);
    }
    for (int i = 0; i < 3; ++i) put(EAR + 4u * (uint32_t)i, below(6) ? number() : f32_at(OBJECT + 0x14u + 4u * (uint32_t)i));
    MEM32(FROZEN) = !below(30); MEM32(ALWAYS_NEAR) = !below(6);
    MEM32(g_esp + 4) = LEVEL; MEM32(g_esp + 8) = OBJECT; MEM32(g_esp + 12) = zone; MEM32(g_esp + 16) = EAR; MEM32(g_esp + 20) = ear;
    if (below(3)) {                                                                         /* aim at the two limits */
        const weight w = weigh(LEVEL, OBJECT, zone, EAR, ear);
        const float radius = f32_at(OBJECT + 0x20), aim = below(2) ? (float)f64_at(WANTED) : f32_at(NEAR);
        put(OBJECT + 0x20, radius / w.value * aim);
        MEM32(OBJECT + 0x20) += below(5) - 2u;
    }
    rank_flag = mode;
    compare("weight", seamed_10B91310, sub_10B91310, OBJECT);
    const uint32_t flags = MEM32(OBJECT + 0x10) & 6u;
    ++cases[MEM32(FROZEN) ? 0 : flags == 6 ? 1 : flags ? 2 : 3];
}

static void rank_case(int mode)
{
    static const uint32_t sizes[] = { 0, 1, 2, 7, 8, 9, 10, 17, 40, 120, 400, MOST };
    const uint32_t count = below(3) ? sizes[below(12)] : below(200), resources = 1 + below(below(2) ? 12 : MOST_RESOURCES), weights = 1 + below(300), shape = below(6);
    begin();
    MEM32(PASS) = below(20) ? rnd() : 0xFFFFFFFFu;
    MEM32(ELEMENTS) = DATA; MEM32(ELEMENTS + 4) = count; MEM32(ELEMENTS + 8) = count;
    const uint32_t room = below(3) ? resources + below(4) : below(20);
    MEM32(HEAP_NOW) = HEAP + ((4u * room + 15u) & ~15u);
    MEM32(LIST) = room ? HEAP : 0; MEM32(LIST + 4) = 0; MEM32(LIST + 8) = room;
    for (uint32_t i = 0; i < resources; ++i) {
        const uint32_t r = RESOURCES + RESOURCE_SIZE * i;
        MEM32(r + 0x108) = below(3) ? 0 : below(3) ? below(1000) : rnd(); MEM32(r + 0x10C) = rnd(); MEM32(r + 0x110) = below(6) ? MEM32(PASS) : MEM32(PASS) + 1;
    }
    for (uint32_t i = 0; i < weights; ++i) {
        const uint32_t w = WEIGHTS + 0x20u * i;
        put(w, shape == 0 ? 0.0f : shape == 1 ? (float)below(5) / 1000.0f : shape == 2 ? (float)i : number()); MEM32(w + 0x10) = below(5) ? rnd() | 4u : rnd();
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t e = RECORDS + 16u * i;
        MEM32(DATA + 4u * i) = e;
        MEM32(e) = RESOURCES + RESOURCE_SIZE * (shape == 3 ? i % resources : below(resources));
        MEM32(e + 4) = below(12) ? WEIGHTS + 0x20u * (shape == 2 ? i % weights : below(weights)) : 0;
        put(e + 8, below(3) ? 1.0f : number()); MEM32(e + 12) = rnd();
    }
    MEM32(g_esp + 4) = ELEMENTS; MEM32(g_esp + 8) = LIST; MEM32(g_esp + 12) = rnd();
    rank_flag = mode;
    compare("ranks", seamed_10B94410, sub_10B94410, 0);
    ++cases[4]; cases[5] += count; cases[6] += MEM32(LIST + 4); cases[7] += MEM32(LIST) != HEAP;
}

int main(int argc, char **argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 1000;
    rng_state ^= (uint32_t)(argc > 2 ? atoi(argv[2]) : 1) * 0x9E3779B9u;
    lifted_reserve();
    g_fs_base = TIB; MEM32(TIB) = 0xFFFFFFFFu;
    const uint64_t factor = 0x40F86A0000000000ull, thousand = 0x408F400000000000ull, wanted = 0x3F7CAC0840000000ull;
    memcpy(GPTR(FACTOR), &factor, 8); memcpy(GPTR(THOUSAND), &thousand, 8); memcpy(GPTR(WANTED), &wanted, 8);
    MEM32(NEAR) = 0x3A03126Fu; MEM32(HALF) = 0x3F000000u; MEM32(THREE) = 0x40400000u; MEM32(ONE) = 0x3F800000u;
    MEM32(0x11446460) = 0x1003CF00u;                                                        /* the import: qsort of msvcr80 */
    MEM32(0x1183F5F0) = HEAP_OBJECT; MEM32(HEAP_OBJECT) = HEAP_TABLE; MEM32(HEAP_TABLE + 0xC) = REALLOC;
    area_add(GPTR(OBJ), OBJ_SIZE, 0); area_add(GPTR(STACK), STACK_SIZE, STACK); area_add(GPTR(PASS), 4, 0);
    for (int i = 0; i < rounds; ++i) {
        for (int k = 0; k < 4; ++k) weight_case(k ? 1 : 2);
        rank_case(i % 4 ? 1 : 2);
    }
    if (different_logged || rank_n.different) { fprintf(stderr, "mode 2 reports %llu differences\n", (unsigned long long)rank_n.different); return 1; }
    printf("weights: frozen %u, wanted %u, near %u, far %u; ranks: %u passes, %u elements, %u resources listed, list grown %u times; mode 2 compared %llu, different 0\n",
           cases[0], cases[1], cases[2], cases[3], cases[4], cases[5], cases[6], cases[7], (unsigned long long)rank_n.compared);
    return 0;
}
