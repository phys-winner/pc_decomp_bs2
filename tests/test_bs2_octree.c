/* 10C56860 as a native (android/host/bioshock_octree.c) against the lifted original: result, all registers, flags and the caller's memory. */
#include "bs2_lifted.h"
#include "../android/host/bioshock_octree.c"

#define STACK 0x30000000u
#define STACK_SIZE 0x4000u
#define TIB 0x30010000u
static void memset_host(void) { memset(GPTR(MEM32(g_esp + 4)), (int)MEM32(g_esp + 8), MEM32(g_esp + 12)); g_eax = MEM32(g_esp + 4); g_esp += 4; }
void (*lifted_host_lookup(uint32_t va))(void) { return va == 0xF2000001u ? memset_host : NULL; }
void void_log(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); exit(1); }

static float value(const float *others, int have)
{
    static const uint32_t odd[] = { 0, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC12345u, 0x7F800001u, 0xFFA00000u, 1, 0x80000001u, 0x007FFFFFu,
                                    0x00800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x3F800000u, 0x3F800001u };
    uint32_t bits;
    float f;
    switch (below(8)) {
    case 0: bits = odd[below(sizeof odd / sizeof *odd)]; break;
    case 1: bits = rnd(); break;
    case 2: case 3: if (have) { memcpy(&bits, &others[below((uint32_t)have)], 4); bits += below(3) - 1u; break; }    /* equal, or the next number */
        /* fall through */
    case 4: f = (float)(int)below(7) - 3.0f; memcpy(&bits, &f, 4); break;
    default: f = ((float)(int)below(20001) - 10000.0f) / (float)(1 + below(300)); memcpy(&bits, &f, 4); break;
    }
    memcpy(&f, &bits, 4);
    return f;
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 20000, seed = argc > 2 ? (unsigned)atoi(argv[2]) : 1;
    rng_state = seed * 2654435761u | 1u;
    lifted_reserve();
    g_fs_base = TIB; MEM32(TIB) = 0xFFFFFFFFu;
    MEM32(0x114465CCu) = MEM32(0x11446644u) = 0xF2000001u;                /* memset */
    static const struct { uint32_t va; float is; } constants[] = { { 0x1145AC54, 1 }, { 0x11481F80, 2 }, { 0x1146A160, 4 }, { 0x114A12E0, 8 }, { 0x114734D8, 16 }, { 0x1146265C, 32 },
        { 0x11469FC0, 64 }, { 0x11469454, 128 }, { 0x114629E0, 256 }, { 0x114C101C, 512 }, { 0x114B4910, 1024 } };
    for (unsigned i = 0; i < sizeof constants / sizeof *constants; ++i) memcpy(GPTR(constants[i].va), &constants[i].is, 4);
    area_add(GPTR(STACK), STACK_SIZE, STACK);
    unsigned results[8] = { 0 };
    for (mode = 1; mode <= 2; ++mode) {
        for (unsigned r = 0; r < rounds; ++r) {
            float t[6];
            for (int i = 0; i < 6; ++i) t[i] = value(t, i);
            free_edx = 0;
            uint32_t *const w[7] = { &g_eax, &g_ecx, &g_edx, &g_ebx, &g_ebp, &g_esi, &g_edi };
            for (int i = 0; i < 7; ++i) *w[i] = rnd();
            for (int i = 0; i < 8; ++i) for (int k = 0; k < 4; ++k) g_xmm[i].u32[k] = rnd();
            g_esp = STACK + 0x2000u + 4u * below(64);
            for (uint32_t i = 0; i < 0x40u; ++i) MEM32(g_esp + 4u * i) = rnd();
            memcpy(GPTR(g_esp + 4u), t, sizeof t);
            if (!same_result("first cells of a ray", void_bs2_octree_first, sub_10C56860)) { fprintf(stderr, "refused\n"); return 1; }
            ++results[g_eax & 7u];
        }
        if (mode == 1) { printf("octree: %u rays equal; results", rounds); for (int i = 0; i < 8; ++i) printf(" %u", results[i]); printf("\n"); }
    }
    printf("compare mode: %llu calls, %llu different\n", calls, different);
    return calls != rounds || different;
}
