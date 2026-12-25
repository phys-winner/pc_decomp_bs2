#ifndef BS2_BINK_CPU_H
#define BS2_BINK_CPU_H
#include <stdint.h>

/* Bink 1.9 audio probe: leaf-1 EDX bit 26 sets decoder flag 8 at
 * 18001570..18001578. That path reaches an unimplemented XMM PACKSSDW at
 * 1801A55D. Report its supported subset so the original scalar PCM conversion
 * (1801AE61) runs. Other callers, CPUID leaves and feature bits are untouched. */
static inline uint32_t bs2_bink_audio_cpuid_edx(uint32_t caller, uint32_t leaf, uint32_t edx)
{
#if !BS2_BS1_HOOKS
    if (caller == 0x18001530u && leaf == 1) return edx & ~(1u << 26);
#endif
    return edx;
}
#endif
