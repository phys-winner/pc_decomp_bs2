/* FMOD's reverb (host/bioshock_fmod_dsp.c, 10FE8EAA) against the lifted code, above all the block without ramps, which has its own vector code:
 * all guest bytes (a NaN equals a NaN), the kept registers and the stack pointer. tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include "../android/host/bioshock_fmod_dsp.c"
#include <stdarg.h>

enum { STACK = 0x100000, STACK_SIZE = 0x4000, TIB = 0x180000, OBJ = 0x200000, OBJ_SIZE = 0x40000, STATE = OBJ + 0x100, SCRATCH = OBJ + 0x800,
       MONO = OBJ + 0x1000, INPUT = OBJ + 0x3000, OUTPUT = OBJ + 0x8000, RINGS = OBJ + 0x10000 };
void void_log(const char *format, ...) { (void)format; }
int void_vm_readable(uint32_t a, uint32_t n) { return a >= 0x10000u && a + n >= a; }
int void_vm_writable(uint32_t a, uint32_t n) { return a >= 0x10000u && a + n >= a; }
static void memcpy_host(void) { memcpy(GPTR(MEM32(g_esp + 4)), GPTR(MEM32(g_esp + 8)), MEM32(g_esp + 12)); g_eax = MEM32(g_esp + 4); g_esp += 4; }
void (*lifted_host_lookup(uint32_t va))(void) { return va == 0xF2000000u ? memcpy_host : NULL; }
void sub_10FA6F7C(void) { abort(); }
void sub_10FED2C8(void) { abort(); }

static int wild;                                    /* one in `wild` numbers is an edge value */
static float number(float scale)
{
    static const uint32_t edge[] = { 0, 0x80000000u, 1, 0x80000001u, 0x007FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F7FFFFFu, 0x3F800000u, 0xBF800000u, 0x00800000u, 0x33800000u };
    float v;
    if (wild && !below((uint32_t)wild)) { memcpy(&v, &edge[below(sizeof edge / sizeof *edge)], 4); return v; }
    return (float)(int32_t)rnd() / 2147483648.0f * scale;
}
static void put(uint32_t at, float v) { memcpy(GPTR(at), &v, 4); }
static uint32_t steady_blocks, other_blocks, seen_channels;

static void block(int round)
{
    static const uint32_t targets[][2] = { { 0x294, 0x2a4 }, { 0x290, 0x2b4 }, { 0x10, 0x20 }, { 0x27c, 0x28c }, { 0x2b8, 0x2c8 } };
    const uint32_t s = STATE + 4u * below(4), ch = below(2) ? 2 : 1 + below(8), n = below(4) ? 1 + below(130) : 1 + below(4);
    const int moving = !below(4), small = (int)below(2);
    wild = below(4) ? 0 : 30;
    for (uint32_t i = 0; i < 0x5ac; i += 4) put(s + i, number(1.0f));
    MEM32(s + 4) = MONO;
    MEM32(s + 0x1f4) = below(4) ? (s + 0x1a3u) & ~15u : SCRATCH; MEM32(s + 0x1f8) = below(4) ? (s + 0x103u) & ~15u : SCRATCH + 0x40u;
    uint32_t next = RINGS;
    const uint32_t ring[][3] = { { 0x43c, 0x4c0, 1 }, { 0x510, 0x550, 1 }, { 0x574, 0x594, 1 }, { 0x578, 0x598, 1 }, { 0x2d4, 0x39c, 8 } };
    for (unsigned k = 0; k < 5; ++k) for (uint32_t j = 0; j < ring[k][2]; ++j) {
        const uint32_t size = 1u << (small ? below(6) : 5 + below(6));
        MEM32(s + ring[k][0] + 4u * j) = next; MEM32(s + ring[k][1] + 4u * j) = size - 1u;
        for (uint32_t i = 0; i < size; ++i) put(next + 4u * i, number(0.5f));
        next += 4u * size + 4u * below(3);
    }
    if (next > OBJ + OBJ_SIZE) { fprintf(stderr, "rings too large\n"); exit(2); }
    for (uint32_t a = 0x314; a < 0x354; a += 4) MEM32(s + a) = below(2000);                 /* delays, positions */
    for (uint32_t a = 0x3bc; a < 0x43c; a += 4) MEM32(s + a) = below(3) ? below(64) : rnd();
    for (uint32_t j = 0; j < 8; ++j) MEM32(s + 0x3bc + 4u * j) = below(MEM32(s + 0x39c + 4u * j) + 1u);
    for (uint32_t a = 0x468; a < 0x4b0; a += 4) MEM32(s + a) = below(2000);
    MEM32(s + 0x4c4) = below(3) ? below(64) : rnd();
    for (uint32_t a = 0x554; a < 0x574; a += 4) MEM32(s + a) = below(3) ? below(64) : rnd();
    for (uint32_t a = 0x59c; a < 0x5ac; a += 4) MEM32(s + a) = below(3) ? below(64) : rnd();
    MEM32(s + 0x2d0) = below(12) ? 8 : below(9);
    if (!below(3)) put(s + 0x40, 0.0f);
    if (!below(4)) put(s + 0x2cc, 0.0f);
    /* what moves: nothing, any of them, or exactly one of the 38 (one ramp alone must lead to the careful way) */
    const int alone = moving && below(2) ? 1 + (int)below(38) : 0;
    int item = 0;
#define STANDS() (++item, alone ? item != alone : !moving || below(2))
    for (uint32_t j = 0; j < 9; ++j) if (STANDS()) MEM32(s + 0x48c + 4u * j) = MEM32(s + 0x468 + 4u * j);
    for (uint32_t j = 0; j < 8; ++j) {
        if (STANDS()) MEM32(s + 0x334 + 4u * j) = MEM32(s + 0x314 + 4u * j);
        if (STANDS()) MEM32(s + 0x23c + 4u * j) = MEM32(s + 0x1fc + 4u * j);
        if (STANDS()) MEM32(s + 0xd4 + 4u * j) = MEM32(s + 0x4c + 4u * j);
    }
    for (int k = 0; k < 5; ++k) if (STANDS()) MEM32(s + targets[k][1]) = MEM32(s + targets[k][0]);
    const uint32_t in = below(3) ? INPUT : OUTPUT, frames = n * ch;
    for (uint32_t i = 0; i < frames; ++i) put(in + 4u * i, number(1.0f));
    for (uint32_t i = 0; i < n; ++i) if (!below(40)) for (uint32_t c = 0; c < ch; ++c) put(in + 4u * (i * ch + c), -0.0f);
    const uint32_t mask = below(3) ? 0xFFFFu : rnd();
    const float dry = below(3) ? number(1.0f) : 0.0f;
    for (int again = 0; again < 3; ++again) {                                               /* the third block starts from masked positions and set flags */
        g_esp = STACK + STACK_SIZE - 0x400; g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd(); g_eax = rnd(); g_ecx = s; g_edx = rnd();
        MEM32(g_esp) = 0x12345678u;
        MEM32(g_esp + 4) = in; MEM32(g_esp + 8) = OUTPUT; MEM32(g_esp + 12) = ch; MEM32(g_esp + 16) = n; MEM32(g_esp + 20) = rnd(); put(g_esp + 24, dry); MEM32(g_esp + 28) = mask;
        const machine start = machine_now();
        areas_keep();
        fmod_mode = 1;
        const int taken = void_bs2_fmod_leaf(0x10FE8EAAu);
        if (!taken) { fprintf(stderr, "round %d refused\n", round); exit(1); }
        if (dsp_reverb_is_steady(s)) ++steady_blocks; else ++other_blocks;
        const machine got = machine_now();
        areas_first(); areas_restore(); machine_set(&start);
        sub_10FE8EAA();
        const machine want = machine_now();
        for (uint32_t i = 0; i < OBJ_SIZE; i += 4) {
            uint32_t a; memcpy(&a, areas[0].first + i, 4);
            const uint32_t b = MEM32(OBJ + i);
            if (a == b || ((a & 0x7FFFFFFFu) > 0x7F800000u && (b & 0x7FFFFFFFu) > 0x7F800000u)) continue;
            fprintf(stderr, "different: round %d.%d ch %u n %u mask %X, OBJ+%X (state+%X): native %08X lifted %08X\n", round, again, ch, n, mask, i, OBJ + i - s, a, b);
            exit(1);
        }
        if (memcmp(got.r + 3, want.r + 3, 20) || got.r[0] != want.r[0] || memcmp(got.flags, want.flags, 16) || got.fpu_cmp != want.fpu_cmp || got.fp_sp != want.fp_sp) {
            fprintf(stderr, "different registers\n"); machine_print("native", &got); machine_print("lifted", &want); exit(1);
        }
    }
    seen_channels |= 1u << ch;
}

int main(int argc, char **argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 1000;
    rng_state ^= (uint32_t)(argc > 2 ? atoi(argv[2]) : 1) * 0x9E3779B9u;
    lifted_reserve();
    g_fs_base = TIB; MEM32(TIB) = 0xFFFFFFFFu;
    const uint64_t bias = 0x3CD203AFA0000000ull;
    memcpy(GPTR(0x1154D130u), &bias, 8);
    MEM32(0x114463A4) = 0xF2000000u;                                                        /* the import: memcpy */
    area_add(GPTR(OBJ), OBJ_SIZE, 0);
    for (int i = 0; i < rounds; ++i) block(i);
    printf("reverb: %u steady blocks, %u with ramps or fewer lines, channel counts %X, all equal\n", steady_blocks, other_blocks, seen_channels);
    return 0;
}
