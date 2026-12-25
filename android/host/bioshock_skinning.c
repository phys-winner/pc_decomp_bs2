#include "host.h"
#include "input.h"
#ifdef UT3_ANDROID_APP
#include <jni.h>
#endif
#if BS2_BS1_HOOKS
#include "host.h"
#include <arm_neon.h>

/* BioShock's CPU vertex skinning, 0x10B99DC0 (__stdcall, `ret 18h`), as
 * native NEON code with the lifted body's arithmetic, operation for
 * operation and in the same order (tests/test_skinning_native.py compares
 * both bit for bit on the device):
 *
 *   (rigid, rigid_count, soft, soft_count, bones, out) -> EAX past the output
 *   rigid  36 bytes: position xyz, three byte vectors at +0C/+10/+14, two
 *          dwords at +18/+1C copied through, bone byte at +20
 *   soft   40 bytes: the same up to +1F, four bone bytes at +20, four weight
 *          bytes at +24
 *   bones  64-byte matrices (rows r0..r3); out: 32 bytes per vertex
 *
 * The original body is SSE with MMX unpacking and an x87 weight. In the
 * lifted body every mulps/addps/subps is an IEEE single operation with the
 * host's rounding (MXCSR.RC is not applied to arithmetic), cvtps2pi
 * truncates under the RC=chop the function installs (NaN and |x| >= 2^31
 * give the integer indefinite 0x80000000), packssdw/packuswb saturate, and
 * the weight is (float)((double)byte * C) with the double C at 0x10FEB9C8.
 * The byte vectors unpack as byte * S - B and pack as sat(trunc(v * K + K))
 * with S, B and K the runtime vectors at 0x112BE120, 0x112BE130 and
 * 0x112BE110 (1/127.5, 1.0 and 127.5 in xyz; read on every call).
 *
 * Built with -ffp-contract=off: no multiply-add is fused, as in the lifted
 * body. The function runs on the caller's thread with the guest machine
 * held, like the lifted body. Overlapping input/output/stack ranges, counts
 * beyond any real mesh and wrapping ranges keep the lifted body. */

#define SKIN_RIGID 0x24u
#define SKIN_SOFT 0x28u
#define SKIN_OUT 0x20u
#define SKIN_BONES (256u * 64u)
#define SKIN_FRAME 0x400u          /* the lifted frame lies within [ESP-0x1D0, ESP) */
#define SKIN_MAX_COUNT 0x01000000u

static inline float32x4_t skin_row(uint32_t va)
{
    return vld1q_f32((const float *)GPTR(va));
}

static inline float guest_f32(uint32_t va)
{
    float value;
    memcpy(&value, GPTR(va), sizeof value);
    return value;
}

/* punpcklbw/punpck[lh]wd with zero, cvtpi2ps, mulps S, subps B. */
static inline float32x4_t skin_unpack(uint32_t va, float32x4_t scale, float32x4_t bias)
{
    uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(MEM32(va)));
    float32x4_t values = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(bytes))));
    return vsubq_f32(vmulq_f32(values, scale), bias);
}

/* mulps K, addps K, cvtps2pi (chop) x2, packssdw, packuswb with zero. */
static inline uint32_t skin_pack(float32x4_t value, float32x4_t k)
{
    float32x4_t q = vaddq_f32(vmulq_f32(value, k), k);
    /* FCVTZS saturates >= 2^31 to INT32_MAX where x86 gives 0x80000000
     * (which packs to 0); NaN already converts to 0 here, as the indefinite
     * packs to 0 there. */
    uint32x4_t indefinite = vcgeq_f32(q, vdupq_n_f32(2147483648.0f));
    int32x4_t ints = vbicq_s32(vcvtq_s32_f32(q), vreinterpretq_s32_u32(indefinite));
    int16x4_t words = vqmovn_s32(ints);
    uint8x8_t bytes = vqmovun_s16(vcombine_s16(words, words));
    return vget_lane_u32(vreinterpret_u32_u8(bytes), 0);
}

static inline void skin_store(uint32_t out, float32x4_t position, uint32_t t0, uint32_t t1, uint32_t t2,
                              uint32_t uv0, uint32_t uv1)
{
    uint32x4_t low = vsetq_lane_u32(t0, vreinterpretq_u32_f32(position), 3);
    uint32x4_t high = { t1, t2, uv0, uv1 };
    vst1q_u32((uint32_t *)GPTR(out), low);
    vst1q_u32((uint32_t *)GPTR(out + 16u), high);
}

static void skin_rigid(uint32_t vertex, uint32_t count, uint32_t bones, uint32_t out,
                       float32x4_t scale, float32x4_t bias, float32x4_t k)
{
    for (; count; --count, vertex += SKIN_RIGID, out += SKIN_OUT) {
        float px = guest_f32(vertex), py = guest_f32(vertex + 4u), pz = guest_f32(vertex + 8u);
        float32x4_t n0 = skin_unpack(vertex + 0x0Cu, scale, bias);
        float32x4_t n1 = skin_unpack(vertex + 0x10u, scale, bias);
        float32x4_t n2 = skin_unpack(vertex + 0x14u, scale, bias);
        uint32_t matrix = bones + ((uint32_t)MEM8(vertex + 0x20u) << 6);
        float32x4_t r0 = skin_row(matrix), r1 = skin_row(matrix + 0x10u);
        float32x4_t r2 = skin_row(matrix + 0x20u), r3 = skin_row(matrix + 0x30u);
        /* ((x*r0 + y*r1) + z*r2) + r3 */
        float32x4_t position = vaddq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(r0, px), vmulq_n_f32(r1, py)),
                                                   vmulq_n_f32(r2, pz)), r3);
        /* (n.y*r1 + n.x*r0) + n.z*r2 */
        float32x4_t t0 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n0, 1), vmulq_laneq_f32(r0, n0, 0)),
                                   vmulq_laneq_f32(r2, n0, 2));
        float32x4_t t1 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n1, 1), vmulq_laneq_f32(r0, n1, 0)),
                                   vmulq_laneq_f32(r2, n1, 2));
        float32x4_t t2 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n2, 1), vmulq_laneq_f32(r0, n2, 0)),
                                   vmulq_laneq_f32(r2, n2, 2));
        skin_store(out, position, skin_pack(t0, k), skin_pack(t1, k), skin_pack(t2, k),
                   MEM32(vertex + 0x18u), MEM32(vertex + 0x1Cu));
    }
}

static void skin_soft(uint32_t vertex, uint32_t count, uint32_t bones, uint32_t out,
                      float32x4_t scale, float32x4_t bias, float32x4_t k, double c)
{
    for (; count; --count, vertex += SKIN_SOFT, out += SKIN_OUT) {
        float px = guest_f32(vertex), py = guest_f32(vertex + 4u), pz = guest_f32(vertex + 8u);
        float32x4_t n0 = skin_unpack(vertex + 0x0Cu, scale, bias);
        float32x4_t n1 = skin_unpack(vertex + 0x10u, scale, bias);
        float32x4_t n2 = skin_unpack(vertex + 0x14u, scale, bias);
        float32x4_t position = vdupq_n_f32(0.0f), a0 = position, a1 = position, a2 = position;
        for (uint32_t i = 0; i < 4u; ++i) {
            /* fild byte; fmul st(1) (C); fstp dword */
            float weight = (float)((double)MEM8(vertex + 0x24u + i) * c);
            uint32_t matrix = bones + ((uint32_t)MEM8(vertex + 0x20u + i) << 6);
            float32x4_t r0 = skin_row(matrix), r1 = skin_row(matrix + 0x10u);
            float32x4_t r2 = skin_row(matrix + 0x20u), r3 = skin_row(matrix + 0x30u);
            /* (((r1*y + r0*x) + r2*z) + r3) * w + accumulator */
            float32x4_t p = vaddq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(r1, py), vmulq_n_f32(r0, px)),
                                                vmulq_n_f32(r2, pz)), r3);
            position = vaddq_f32(vmulq_n_f32(p, weight), position);
            /* ((r0*n.x + r1*n.y) + n.z*r2) * w + accumulator */
            float32x4_t t0 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n0, 0), vmulq_laneq_f32(r1, n0, 1)),
                                       vmulq_laneq_f32(r2, n0, 2));
            float32x4_t t1 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n1, 0), vmulq_laneq_f32(r1, n1, 1)),
                                       vmulq_laneq_f32(r2, n1, 2));
            float32x4_t t2 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n2, 0), vmulq_laneq_f32(r1, n2, 1)),
                                       vmulq_laneq_f32(r2, n2, 2));
            a2 = vaddq_f32(vmulq_n_f32(t2, weight), a2);
            a0 = vaddq_f32(vmulq_n_f32(t0, weight), a0);
            a1 = vaddq_f32(vmulq_n_f32(t1, weight), a1);
        }
        skin_store(out, position, skin_pack(a0, k), skin_pack(a1, k), skin_pack(a2, k),
                   MEM32(vertex + 0x18u), MEM32(vertex + 0x1Cu));
    }
}

static int skin_disjoint(uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size)
{
    return !a_size || !b_size || a + a_size <= b || b + b_size <= a;
}

/* Called at the lifted body's first instruction (tools/lift_game.py).
 * Returns 0 to run the lifted body instead. On 1 the guest state is the one
 * the original leaves at its `ret 18h`: EAX past the output, ECX/EDX as its
 * last moves left them, EBX/ESI/EDI/EBP and MXCSR restored, the x87 stack
 * as found, the flags of its final `test ecx, ecx` (no soft vertices) or
 * `sub ebx, 1`. XMM and MMX registers are caller-saved in the 32-bit MSVC
 * ABI (and EMMS ends the original); its two callers (0x10B41DA1,
 * 0x10B9A470) write them before any read. */
int void_bioshock_skin_vertices(void)
{
    uint32_t esp = g_esp;
    uint32_t rigid = MEM32(esp + 4u), rigid_count = MEM32(esp + 8u), soft = MEM32(esp + 12u);
    uint32_t soft_count = MEM32(esp + 16u), bones = MEM32(esp + 20u), out = MEM32(esp + 24u);
    if (rigid_count > SKIN_MAX_COUNT || soft_count > SKIN_MAX_COUNT) return 0;
    uint64_t out_size = (uint64_t)SKIN_OUT * ((uint64_t)rigid_count + soft_count);
    uint64_t rigid_size = (uint64_t)SKIN_RIGID * rigid_count, soft_size = (uint64_t)SKIN_SOFT * soft_count;
    uint64_t bones_size = rigid_count || soft_count ? SKIN_BONES : 0;
    uint64_t frame = (uint64_t)esp - SKIN_FRAME, frame_size = SKIN_FRAME + 0x1Cu;
    if (esp < SKIN_FRAME || (uint64_t)out + out_size > 0x100000000ull ||
        (uint64_t)rigid + rigid_size > 0x100000000ull || (uint64_t)soft + soft_size > 0x100000000ull ||
        (uint64_t)bones + bones_size > 0x100000000ull)
        return 0;
    if (!skin_disjoint(out, out_size, rigid, rigid_size) || !skin_disjoint(out, out_size, soft, soft_size) ||
        !skin_disjoint(out, out_size, bones, bones_size) || !skin_disjoint(out, out_size, frame, frame_size) ||
        !skin_disjoint(rigid, rigid_size, frame, frame_size) || !skin_disjoint(soft, soft_size, frame, frame_size) ||
        !skin_disjoint(bones, bones_size, frame, frame_size))
        return 0;
    float32x4_t k = skin_row(0x112BE110u), scale = skin_row(0x112BE120u), bias = skin_row(0x112BE130u);
    if (rigid_count) {
        skin_rigid(rigid, rigid_count, bones, out, scale, bias, k);
        g_edx = MEM32(rigid + SKIN_RIGID * (rigid_count - 1u) + 0x1Cu);
    }
    if (soft_count) {
        double c;
        memcpy(&c, GPTR(0x10FEB9C8u), sizeof c);
        skin_soft(soft, soft_count, bones, out + SKIN_OUT * rigid_count, scale, bias, k, c);
        g_ecx = MEM32(soft + SKIN_SOFT * (soft_count - 1u) + 0x1Cu);
        g_edx = soft + 0x10u + SKIN_SOFT * soft_count;
        g_flag_k = FK_CMP; g_flag_a = 1; g_flag_b = 1; g_flag_cf = 0;      /* sub ebx, 1 reaching 0 */
    } else {
        g_ecx = 0;                                                          /* mov ecx, [ebp+14h] */
        g_flag_k = FK_TEST; g_flag_a = 0; g_flag_b = 0; g_flag_cf = 0;      /* test ecx, ecx */
    }
    g_eax = out + SKIN_OUT * (rigid_count + soft_count);
    g_esp = esp + 0x1Cu;
    return 1;
}

#else
/* BS2: do not access BS1 globals, UObject/Flash offsets or lifted functions. */
int void_bioshock_skin_vertices(void) { return 0; }

#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

/* BS2 CPU vertex skinning leaves (VertexSkinTask, render thread, machine
 * held), work/combat-perf-2026-12-14/skin-notes.md. Both are __cdecl
 *   f(count, bones, &src, &idx, &out)
 * src 32 bytes/vertex: xyz, three byte vectors at +0C/+10/+14, +18..+1F
 * copied; idx 8 bytes/vertex: four bone bytes, four weight bytes; out 32
 * bytes/vertex; the three pointer cells advance by 32/8/32 per vertex.
 *   0x10C6A6F0 rigid: bone idx[0], position ((y*r1 + x*r0) + z*r2) + r3
 *   0x10C6A9E0 soft: four bones, w = (float)(byte * dbl_1148D270),
 *              sum of ((((x*r0 + y*r1) + z*r2) + r3) * w)
 * The arithmetic is the BS1 skin (0x10B99DC0) operation for operation:
 * unpack byte * S - B, pack sat(trunc(v * K + K)), S/K/B the runtime vectors
 * at 0x1183A340/0x1183A350/0x1183A370 (read on every call).
 * QA switch BIOSHOCK_SKIN_NATIVE (perf-flags.env): 0 = lifted bodies,
 * 1/absent = native (default since 2026-12-15), 2 = verify (native into a host buffer, then the lifted body,
 * then compare memory, registers and flags; mismatches are logged). */

#define BS2_SKIN_VERTEX 0x20u
#define BS2_SKIN_INDEX 0x08u
#define BS2_SKIN_BONES (256u * 64u)
#define BS2_SKIN_FRAME 0x200u      /* lifted frames: soft ~0x190 below ESP */
#define BS2_SKIN_MAX_COUNT 0x00100000u

void sub_10C6A6F0(void);
void sub_10C6A9E0(void);

static int bs2_skin_mode = -1;
static __thread int bs2_skin_inner;
static uint64_t bs2_skin_calls, bs2_skin_verts, bs2_skin_bad_calls, bs2_skin_bad_regs;

static inline float32x4_t bs2_row(uint32_t va) { return vld1q_f32((const float *)GPTR(va)); }

static inline float bs2_f32(uint32_t va)
{
    float value;
    memcpy(&value, GPTR(va), sizeof value);
    return value;
}

static inline float32x4_t bs2_unpack(uint32_t va, float32x4_t scale, float32x4_t bias)
{
    uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(MEM32(va)));
    float32x4_t values = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(bytes))));
    return vsubq_f32(vmulq_f32(values, scale), bias);
}

static inline uint32_t bs2_pack(float32x4_t value, float32x4_t k)
{
    float32x4_t q = vaddq_f32(vmulq_f32(value, k), k);
    uint32x4_t indefinite = vcgeq_f32(q, vdupq_n_f32(2147483648.0f));
    int32x4_t ints = vbicq_s32(vcvtq_s32_f32(q), vreinterpretq_s32_u32(indefinite));
    int16x4_t words = vqmovn_s32(ints);
    uint8x8_t bytes = vqmovun_s16(vcombine_s16(words, words));
    return vget_lane_u32(vreinterpret_u32_u8(bytes), 0);
}

static inline void bs2_store(uint8_t *dst, float32x4_t position, uint32_t t0, uint32_t t1, uint32_t t2,
                             uint32_t uv0, uint32_t uv1)
{
    uint32x4_t low = vsetq_lane_u32(t0, vreinterpretq_u32_f32(position), 3);
    uint32x4_t high = { t1, t2, uv0, uv1 };
    vst1q_u32((uint32_t *)dst, low);
    vst1q_u32((uint32_t *)(dst + 16), high);
}

static void bs2_skin_rigid(uint32_t src, uint32_t idx, uint32_t count, const uint8_t *bones, uint8_t *dst,
                           float32x4_t scale, float32x4_t bias, float32x4_t k)
{
    for (; count; --count, src += BS2_SKIN_VERTEX, idx += BS2_SKIN_INDEX, dst += 32) {
        float px = bs2_f32(src), py = bs2_f32(src + 4u), pz = bs2_f32(src + 8u);
        float32x4_t n0 = bs2_unpack(src + 0x0Cu, scale, bias);
        float32x4_t n1 = bs2_unpack(src + 0x10u, scale, bias);
        float32x4_t n2 = bs2_unpack(src + 0x14u, scale, bias);
        const float *matrix = (const float *)(bones + ((size_t)MEM8(idx) << 6));
        float32x4_t r0 = vld1q_f32(matrix), r1 = vld1q_f32(matrix + 4);
        float32x4_t r2 = vld1q_f32(matrix + 8), r3 = vld1q_f32(matrix + 12);
        float32x4_t position = vaddq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(r1, py), vmulq_n_f32(r0, px)),
                                                   vmulq_n_f32(r2, pz)), r3);
        float32x4_t t0 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n0, 1), vmulq_laneq_f32(r0, n0, 0)),
                                   vmulq_laneq_f32(r2, n0, 2));
        float32x4_t t1 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n1, 1), vmulq_laneq_f32(r0, n1, 0)),
                                   vmulq_laneq_f32(r2, n1, 2));
        float32x4_t t2 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r1, n2, 1), vmulq_laneq_f32(r0, n2, 0)),
                                   vmulq_laneq_f32(r2, n2, 2));
        bs2_store(dst, position, bs2_pack(t0, k), bs2_pack(t1, k), bs2_pack(t2, k),
                  MEM32(src + 0x18u), MEM32(src + 0x1Cu));
    }
}

static void bs2_skin_soft(uint32_t src, uint32_t idx, uint32_t count, const uint8_t *bones, uint8_t *dst,
                          float32x4_t scale, float32x4_t bias, float32x4_t k, double c)
{
    for (; count; --count, src += BS2_SKIN_VERTEX, idx += BS2_SKIN_INDEX, dst += 32) {
        float px = bs2_f32(src), py = bs2_f32(src + 4u), pz = bs2_f32(src + 8u);
        float32x4_t n0 = bs2_unpack(src + 0x0Cu, scale, bias);
        float32x4_t n1 = bs2_unpack(src + 0x10u, scale, bias);
        float32x4_t n2 = bs2_unpack(src + 0x14u, scale, bias);
        float32x4_t position = vdupq_n_f32(0.0f), a0 = position, a1 = position, a2 = position;
        for (uint32_t i = 0; i < 4u; ++i) {
            float weight = (float)((double)MEM8(idx + 4u + i) * c);
            const float *matrix = (const float *)(bones + ((size_t)MEM8(idx + i) << 6));
            float32x4_t r0 = vld1q_f32(matrix), r1 = vld1q_f32(matrix + 4);
            float32x4_t r2 = vld1q_f32(matrix + 8), r3 = vld1q_f32(matrix + 12);
            float32x4_t p = vaddq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(r0, px), vmulq_n_f32(r1, py)),
                                                vmulq_n_f32(r2, pz)), r3);
            position = vaddq_f32(vmulq_n_f32(p, weight), position);
            float32x4_t t0 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n0, 0), vmulq_laneq_f32(r1, n0, 1)),
                                       vmulq_laneq_f32(r2, n0, 2));
            float32x4_t t1 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n1, 0), vmulq_laneq_f32(r1, n1, 1)),
                                       vmulq_laneq_f32(r2, n1, 2));
            float32x4_t t2 = vaddq_f32(vaddq_f32(vmulq_laneq_f32(r0, n2, 0), vmulq_laneq_f32(r1, n2, 1)),
                                       vmulq_laneq_f32(r2, n2, 2));
            a0 = vaddq_f32(vmulq_n_f32(t0, weight), a0);
            a1 = vaddq_f32(vmulq_n_f32(t1, weight), a1);
            a2 = vaddq_f32(vmulq_n_f32(t2, weight), a2);
        }
        bs2_store(dst, position, bs2_pack(a0, k), bs2_pack(a1, k), bs2_pack(a2, k),
                  MEM32(src + 0x18u), MEM32(src + 0x1Cu));
    }
}

/* For bioshock_skin_async.c: the same kernels, bones in host memory. */
void void_bs2_skin_vertices(int soft, uint32_t src, uint32_t idx, uint32_t count, const uint8_t *bones, uint8_t *dst)
{
    const float32x4_t k = bs2_row(0x1183A350u), scale = bs2_row(0x1183A340u), bias = bs2_row(0x1183A370u);
    double c;
    memcpy(&c, GPTR(0x1148D270u), sizeof c);
    if (soft) bs2_skin_soft(src, idx, count, bones, dst, scale, bias, k, c);
    else bs2_skin_rigid(src, idx, count, bones, dst, scale, bias, k);
}

static int bs2_disjoint(uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size)
{
    return !a_size || !b_size || a + a_size <= b || b + b_size <= a;
}

/* Called before the first instruction of the lifted leaf (SEAMS in
 * tools/build_android.py). Returns 1 when the guest state is the one the
 * original leaves at its `ret` (EAX/ECX/EDX, ESP past the return address,
 * the flags of the loop's final `sub [esp+..], 1`; EBX/ESI/EDI/EBP, MXCSR
 * and the x87 stack unchanged), 0 to run the lifted body. */
int void_bs2_skin_leaf(uint32_t va)
{
    if (bs2_skin_inner) return 0;
    if (bs2_skin_mode < 0) {
        const char *env = getenv("BIOSHOCK_SKIN_NATIVE");
        bs2_skin_mode = (env && *env) ? atoi(env) : 1; /* default native (owner 2026-12-15) */
        void_log("[void] BS2 skin: BIOSHOCK_SKIN_NATIVE=%d", bs2_skin_mode);
    }
    if (bs2_skin_mode != 1 && bs2_skin_mode != 2) return 0;
    uint32_t esp = g_esp;
    uint32_t count = MEM32(esp + 4u), bones = MEM32(esp + 8u);
    uint32_t c_src = MEM32(esp + 12u), c_idx = MEM32(esp + 16u), c_out = MEM32(esp + 20u);
    if (!count || count > BS2_SKIN_MAX_COUNT || esp < BS2_SKIN_FRAME) return 0;
    uint32_t src = MEM32(c_src), idx = MEM32(c_idx), out = MEM32(c_out);
    uint64_t vsize = (uint64_t)BS2_SKIN_VERTEX * count, isize = (uint64_t)BS2_SKIN_INDEX * count;
    uint64_t frame = (uint64_t)esp - BS2_SKIN_FRAME, fsize = BS2_SKIN_FRAME + 0x18u;
    if ((uint64_t)src + vsize > 0x100000000ull || (uint64_t)idx + isize > 0x100000000ull ||
        (uint64_t)out + vsize > 0x100000000ull || (uint64_t)bones + BS2_SKIN_BONES > 0x100000000ull ||
        (uint64_t)c_src + 4u > 0x100000000ull || (uint64_t)c_idx + 4u > 0x100000000ull ||
        (uint64_t)c_out + 4u > 0x100000000ull)
        return 0;
    const uint64_t ra[7] = { out, c_src, c_idx, c_out, frame, src, idx };
    const uint64_t rs[7] = { vsize, 4u, 4u, 4u, fsize, vsize, isize };
    /* Written ranges (out, the three cells, the lifted frame) against all others. */
    for (int w = 0; w < 5; ++w) {
        for (int o = 0; o < 7; ++o)
            if (o != w && !bs2_disjoint(ra[w], rs[w], ra[o], rs[o])) return 0;
        if (!bs2_disjoint(ra[w], rs[w], bones, BS2_SKIN_BONES)) return 0;
    }
    float32x4_t k = bs2_row(0x1183A350u), scale = bs2_row(0x1183A340u), bias = bs2_row(0x1183A370u);
    int soft = va == 0x10C6A9E0u;
    double c = 0.0;
    if (soft) memcpy(&c, GPTR(0x1148D270u), sizeof c);
    uint32_t last = MEM32(src + BS2_SKIN_VERTEX * (count - 1u) + 0x1Cu);
    uint32_t want_eax = soft ? last : c_out, want_ecx = soft ? g_mxcsr : last, want_edx = soft ? c_out : g_mxcsr;
    if (bs2_skin_mode == 1) {
        uint8_t *dst = (uint8_t *)GPTR(out);
        if (soft) bs2_skin_soft(src, idx, count, (const uint8_t *)GPTR(bones), dst, scale, bias, k, c);
        else bs2_skin_rigid(src, idx, count, (const uint8_t *)GPTR(bones), dst, scale, bias, k);
        MEM32(c_src) = src + (uint32_t)vsize;
        MEM32(c_idx) = idx + (uint32_t)isize;
        MEM32(c_out) = out + (uint32_t)vsize;
        g_eax = want_eax; g_ecx = want_ecx; g_edx = want_edx;
        g_flag_k = FK_CMP; g_flag_a = 1; g_flag_b = 1; g_flag_cf = 0;      /* sub [esp+..], 1 reaching 0 */
        g_esp = esp + 4u;
        return 1;
    }
    /* Verify: native into a host buffer, then the lifted body on the same input. */
    uint8_t stack_buf[64 * 32];
    uint8_t *tmp = vsize <= sizeof stack_buf ? stack_buf : (uint8_t *)malloc((size_t)vsize);
    if (!tmp) return 0;
    if (soft) bs2_skin_soft(src, idx, count, (const uint8_t *)GPTR(bones), tmp, scale, bias, k, c);
    else bs2_skin_rigid(src, idx, count, (const uint8_t *)GPTR(bones), tmp, scale, bias, k);
    uint32_t mxcsr = g_mxcsr, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    bs2_skin_inner = 1;
    if (soft) sub_10C6A9E0(); else sub_10C6A6F0();
    bs2_skin_inner = 0;
    const uint8_t *got = (const uint8_t *)GPTR(out);
    uint32_t bad = 0, first = 0;
    for (uint32_t i = 0; i < (uint32_t)vsize; ++i)
        if (got[i] != tmp[i]) { if (!bad) first = i; ++bad; }
    int regs_bad = g_eax != want_eax || g_ecx != want_ecx || g_edx != want_edx || g_esp != esp + 4u ||
                   g_mxcsr != mxcsr || g_ebx != ebx || g_esi != esi || g_edi != edi || g_ebp != ebp ||
                   MEM32(c_src) != src + (uint32_t)vsize || MEM32(c_idx) != idx + (uint32_t)isize ||
                   MEM32(c_out) != out + (uint32_t)vsize;
    int flags_bad = g_flag_k != FK_CMP || g_flag_a != 1 || g_flag_b != 1 || g_flag_cf != 0;
    ++bs2_skin_calls; bs2_skin_verts += count;
    if (bad) {
        ++bs2_skin_bad_calls;
        if (bs2_skin_bad_calls <= 16) {
            uint32_t g4, t4;
            memcpy(&g4, got + (first & ~3u), 4); memcpy(&t4, tmp + (first & ~3u), 4);
            void_log("[void] BS2 skin verify %s: %u/%u bytes differ, first vertex %u +0x%02X lifted %08X native %08X",
                     soft ? "soft" : "rigid", bad, (uint32_t)vsize, first / 32u, first % 32u, g4, t4);
        }
    }
    if (regs_bad || flags_bad) {
        ++bs2_skin_bad_regs;
        if (bs2_skin_bad_regs <= 16)
            void_log("[void] BS2 skin verify %s regs: eax %08X/%08X ecx %08X/%08X edx %08X/%08X esp %08X/%08X "
                     "flags k%u a%08X b%08X cf%u", soft ? "soft" : "rigid", g_eax, want_eax, g_ecx, want_ecx,
                     g_edx, want_edx, g_esp, esp + 4u, g_flag_k, g_flag_a, g_flag_b, g_flag_cf);
    }
    if ((bs2_skin_calls & 4095u) == 0)
        void_log("[void] BS2 skin verify: %llu calls, %llu vertices, %llu calls with byte diffs, %llu with reg diffs",
                 (unsigned long long)bs2_skin_calls, (unsigned long long)bs2_skin_verts,
                 (unsigned long long)bs2_skin_bad_calls, (unsigned long long)bs2_skin_bad_regs);
    if (tmp != stack_buf) free(tmp);
    return 1;
}
#endif
