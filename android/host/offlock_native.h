/* Included by the sources of tools/offlock_sources.py only: there every register name is a private copy. */
#include "fmod_synth_core.h"

int void_bs2_fmod_synth_mode(void);
void *void_offlock_touch(uint32_t va);
void void_offlock_touch_range(uint32_t va, uint32_t size);

/* 0x10FEBBDA with the private registers; the contract stands in bioshock_fmod_synth.c. 1 = done. */
static inline int offlock_fmod_synth(void)
{
#ifndef OFFLOCK_COMPARE
    uint32_t esp0 = g_esp, b0 = MEM32(esp0 + 4u), bo1 = MEM32(esp0 + 8u), step = MEM32(esp0 + 12u), out = MEM32(esp0 + 16u);
    uint32_t window = MEM32(0x11A37488u) + 4u * (16u - bo1);
    double k32767;
    memcpy(&k32767, GPTR(0x11469390u), 8);
    if (void_bs2_fmod_synth_mode() != 1 || bo1 < 1u || bo1 > 16u || !step || step > 16u || (g_fpu_cw & 0xC00u) || k32767 != 32767.0)
        return 0;
    int16_t pcm[32], *o = (int16_t *)GPTR(out);
    synth_run((const float *)GPTR(b0), (const float *)GPTR(window), bo1, pcm);
    for (uint32_t i = 0; i < 32; ++i) o[i * step] = pcm[i];
    g_eax = 0; g_flag_k = FK_TEST; g_flag_a = g_flag_b = 0; g_flag_cf = 0;
    g_esp = esp0 + 20u;
    return 1;
#else
    return 0;
#endif
}
