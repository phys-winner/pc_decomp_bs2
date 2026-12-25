#include "host.h"
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

/* BS2: the MP3 synthesis window of FMOD Ex, 0x10FEBBDA (mpg123's synth_1to1
 * tail; 24 % of the audio thread in the cutscene), stdcall
 *   f(float *b0, int bo1, int step, int16 *out) -> 0, 32 samples, step in shorts
 * window: MEM32(0x11A37488) + 4 * (16 - bo1), rows of 32 floats.
 *   rows 0..15   sum of w[k] * b[k], signs + - + - ...
 *   row 16       w[k] * b[k] for even k
 *   rows 17..31  -(w[1-k] * b[k]) with b going back 16 and w back 32 per row
 * The lifted body multiplies and adds in double and stores a float after every
 * step. The product of two floats is exact in double, so a fused step gives the
 * same bits; four rows run side by side. * 32767.0 in double, float store,
 * fistp (nearest), clamp to 16 bits.
 * BIOSHOCK_FMOD_SYNTH (perf-flags.env): 0 lifted, 1 or absent native, 2 compare. */

void sub_10FEBBDA(void);

static int synth_mode = -1;
static _Thread_local int synth_inner;
static uint64_t synth_calls, synth_bad, synth_refused;

#include "fmod_synth_core.h"

int void_bs2_fmod_synth_mode(void)
{
    if (synth_mode < 0) {
        const char *env = getenv("BIOSHOCK_FMOD_SYNTH");
        synth_mode = env && *env ? atoi(env) : 1;
        void_log("[native-ports] FMOD synthesis window: BIOSHOCK_FMOD_SYNTH=%d", synth_mode);
    }
    return synth_mode;
}

/* From the first instruction of 0x10FEBBDA; 1 = done. */
int void_bs2_fmod_synth(void)
{
    if (synth_inner) return 0;
    (void)void_bs2_fmod_synth_mode();
    if (synth_mode != 1 && synth_mode != 2) return 0;
    uint32_t esp = g_esp, b0 = MEM32(esp + 4u), bo1 = MEM32(esp + 8u), step = MEM32(esp + 12u), out = MEM32(esp + 16u);
    uint32_t window = MEM32(0x11A37488u) + 4u * (16u - bo1);
    double k32767 = 0.0;
    memcpy(&k32767, GPTR(0x11469390u), 8);
    /* bo1 1..16; rounding to nearest; the window table spans 512 + 32 floats. */
    if (!window || bo1 < 1u || bo1 > 16u || !step || step > 16u || (g_fpu_cw & 0xC00u) || k32767 != 32767.0 ||
        (uint64_t)out + 64u * step > 0xFFFFFFFFull || (uint64_t)b0 + 272u * 4u > 0xFFFFFFFFull) {
        if (++synth_refused <= 4)
            void_log("[native-ports] FMOD synthesis window refused: bo1 %u step %u cw %04X", bo1, step, g_fpu_cw);
        return 0;
    }
    int16_t native[32], lifted[32];
    synth_run((const float *)GPTR(b0), (const float *)GPTR(window), bo1, native);
    if (synth_mode == 1) {
        int16_t *o = (int16_t *)GPTR(out);
        for (uint32_t i = 0; i < 32; ++i) o[i * step] = native[i];
        g_eax = 0; g_flag_k = FK_TEST; g_flag_a = g_flag_b = 0; g_flag_cf = 0;
        g_esp = esp + 20u;
        return 1;
    }
    synth_inner = 1; sub_10FEBBDA(); synth_inner = 0;
    const int16_t *o = (const int16_t *)GPTR(out);
    for (uint32_t i = 0; i < 32; ++i) lifted[i] = o[i * step];
    ++synth_calls;
    if (memcmp(native, lifted, sizeof native) || g_eax || g_esp != esp + 20u) {
        int at = 0;
        while (at < 31 && native[at] == lifted[at]) ++at;
        if (++synth_bad <= 16)
            void_log("[native-ports] FMOD synthesis window differs: sample %d lifted %d native %d (bo1 %u step %u)", at, lifted[at], native[at], bo1, step);
    }
    if ((synth_calls & 16383u) == 1u)
        void_log("[native-ports] FMOD synthesis window compare: %llu calls, %llu different, %llu refused",
                 (unsigned long long)synth_calls, (unsigned long long)synth_bad, (unsigned long long)synth_refused);
    return 1;
}
