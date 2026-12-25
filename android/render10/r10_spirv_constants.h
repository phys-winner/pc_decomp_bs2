/* How many bytes of constant buffer 0 a shader reads, from its SPIR-V (tools/build_shaderlib10.py, DXVK's translation: a uniform block whose
 * only member is an array of vec4).  The engine binds 2560 bytes to every pixel shader and most read a few registers at the start.
 * 0: not known (an index that is computed, a use this reader does not understand): the whole buffer counts. */
#ifndef R10_SPIRV_CONSTANTS_H
#define R10_SPIRV_CONSTANTS_H
#include <stdint.h>
#include <stdlib.h>

static uint32_t r10_spirv_constants(const uint32_t *w, uint32_t words)
{
    enum { OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpConstant = 43, OpVariable = 59, OpAccessChain = 65, OpInBoundsAccessChain = 66,
           OpDecorate = 71, OpMemberDecorate = 72, ArrayStride = 6, Binding = 33, SLOTS = 160 };
    if (words < 5 || w[0] != 0x07230203u || w[3] > 1u << 20) return 0;
    const uint32_t bound = w[3];
    uint32_t cb = 0, top = 0;
    uint32_t *value = (uint32_t *)malloc(sizeof *value * (bound ? bound : 1));      /* 1 + the value of a 32-bit constant, 0: none */
    if (!value) return 0;
    for (uint32_t i = 0; i < bound; ++i) value[i] = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 5, n; i < words; i += n) {
            const uint32_t op = w[i] & 0xFFFFu;
            n = w[i] >> 16;
            if (!n || n > words - i) goto unknown;
            if (!pass) {
                if (op == OpDecorate && n == 4 && w[i + 2] == Binding && w[i + 3] % SLOTS == 0) { if (cb) goto unknown; cb = w[i + 1]; }
                else if (op == OpDecorate && n == 4 && w[i + 2] == ArrayStride && w[i + 3] != 16) goto unknown;
                else if (op == OpConstant && n == 4 && w[i + 2] < bound && w[i + 3] < 4096) value[w[i + 2]] = w[i + 3] + 1;
                continue;
            }
            if (op == OpName || op == OpMemberName || op == OpEntryPoint || op == OpConstant || op == OpVariable || op == OpDecorate || op == OpMemberDecorate) continue;
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n >= 6 && w[i + 3] == cb) {
                if (w[i + 4] >= bound || value[w[i + 4]] != 1 || w[i + 5] >= bound || !value[w[i + 5]]) goto unknown;
                if (value[w[i + 5]] > top) top = value[w[i + 5]];
                continue;
            }
            for (uint32_t k = 1; k < n; ++k) if (w[i + k] == cb) goto unknown;     /* also a number that only looks like it */
        }
        if (!pass && !cb) goto unknown;
    }
    free(value);
    return top ? top * 16u : 16u;                                                  /* declared and never read: something small */
unknown:
    free(value);
    return 0;
}
#endif
