/* Native adapters versus vectors executed from the original x86 PE images. */
#define main existing_ports_main
#include "existing.c"
#undef main
#define void_dispatch_add(a, b) ((void)(a), (void)(b))
#include "crt_native.c"
#include "bioshock_crc_writer.c"

struct vector {
    uint32_t va, dst, src, n, seed, result, state, flags;
    uint8_t input[1024], output[1024];
};
#include "vectors.h"
static const struct vector *current;
static void replay(void)
{
    const struct vector *v = current;
    memcpy(GPTR(DATA), v->output, 1024);
    MEM32(0x600008) = v->state;
    g_eax = v->result;
    g_esp += v->va == 0x1093CED0u ? 12u : 4u;
}
void sub_10014FB0(void) { replay(); }
void sub_10015320(void) { replay(); }
void sub_10014A20(void) { replay(); }
void sub_100158E6(void) { replay(); }
void sub_100144D0(void) { replay(); }
void sub_1093CED0(void) { replay(); }

int main(void)
{
    for (unsigned mode = 1; mode <= 2; ++mode) {
        set_mode(mode);
        for (unsigned i = 0; i < sizeof vectors / sizeof vectors[0]; ++i) {
            current = &vectors[i];
            const struct vector *v = current;
            setup(v->dst, v->va == 0x1093CED0u ? v->n : v->src, v->n);
            memcpy(GPTR(DATA), v->input, 1024);
            MEM32(0x600008) = v->seed;
            g_ecx = 0x600000;
            assert(v->va == 0x1093CED0u ? void_bs2_crc_writer() : void_bs2_crt_leaf(v->va));
            assert(g_eax == v->result);
            assert(g_esp == STACK + (v->va == 0x1093CED0u ? 12u : 4u));
            assert(!memcmp(GPTR(DATA), v->output, 1024));
            assert(MEM32(0x600008) == v->state);
            if (v->va == 0x1093CED0u) {
                assert(g_ecx == 0x600000 && g_edx == 0xCCCCCCCCu);
                if (mode == 1) {
                    uint32_t value = g_flag_k == FK_TEST ? g_flag_a & g_flag_b : g_flag_a - g_flag_b;
                    unsigned parity = 0;
                    for (unsigned bit = 0; bit < 8; ++bit) parity ^= (value >> bit) & 1u;
                    uint32_t flags = (!value ? 0x40u : 0u) | (value & 0x80000000u ? 0x80u : 0u) |
                                     (!parity ? 4u : 0u) | g_flag_cf;
                    assert((v->flags & 0x8C5u) == flags);
                }
            }
            assert(g_ebx == 0x11111111u && g_esi == 0x22222222u &&
                   g_edi == 0x33333333u && g_ebp == 0x44444444u && g_mxcsr == 0x1F80u);
        }
    }
    for (unsigned id = BS2_PORT_COUNT; id < BS2_PORT_TOTAL; ++id)
        assert(ports_stats[id].calls == 80u && !ports_stats[id].mismatches); /* stats are kept in verify mode only */
    set_mode(0);
    setup(DATA, DATA + 1, 8);
    assert(!void_bs2_crt_leaf(0x10014FB0));
    assert(!void_bs2_crc_writer());
    set_mode(1);
    setup(STACK - 4, DATA, 8);
    assert(!void_bs2_crt_leaf(0x10014FB0));
    setup(DATA, DATA + 1, UINT32_MAX);
    assert(!void_bs2_crt_leaf(0x10015320));
    setup(UINT32_MAX, DATA, 8);
    assert(!void_bs2_crt_leaf(0x10014A20));
    puts("PASS: CRT/writer x86 oracle, overlap both ways, exact memcmp magnitude, strlen alignment, raw CRC seeds/signed lengths, ABI, guards and verify counters");
    return 0;
}
