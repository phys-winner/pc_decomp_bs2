#include "host.h"
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

/* BS2: Bink's YV12 -> 32-bit row conversion, binkw32 0x18008000 (MMX, called
 * through the pointer at 0x18030AC4 for every row of a movie texture; 6 % of
 * the render thread in the cutscene with the hotel sign).
 *   cdecl f(cell, count, phase) -> EAX pixels the caller still has to do
 *   cell: { dst, y, u, v }, all four advanced by what was converted
 * A count of 8 or more: (8 - phase) & 7 pixels singly, then blocks of 8.
 * Fewer: count - ((phase ^ count) & 1) pixels, or the only one. The single
 * part takes an odd pixel first (with its own u and v), then pairs.
 *   Y = y*64 * c0 >> 16, U = u*32 * c1 >> 16, V = v*16 * c1 >> 16
 *   A = 2U + Y + kA, B = Y - (U + V) + kB, C = 5V + Y + kC (signed saturation)
 *   each: minus 7000h (unsigned saturation), >> 4; A << sA | B << 8 | C << sC
 * The constants belong to the pixel format and are read on every call; values
 * the packed 16-bit form cannot represent go to the lifted body.
 * QA switch BIOSHOCK_BINK_YUV (perf-flags.env): 0 = lifted body, 1 or absent =
 * native, 2 = verify (native into a host buffer, then the lifted body). */

#define YUV_MAX_COUNT 0x4000u

void sub_18008000(void);

static int yuv_mode = -1;
static __thread int yuv_inner;
static uint64_t yuv_calls, yuv_pixels, yuv_bad_calls, yuv_bad_regs, yuv_refused;

typedef struct { int16_t c0, c1, ka, kb, kc; uint16_t sub; int a_low; } yuv_format;

static int yuv_lane(uint32_t va, int16_t *out)
{
    uint64_t v = MEM64(va);
    *out = (int16_t)v;
    return v == (v & 0xFFFFu) * 0x0001000100010001ull;
}

/* 1 when every channel stays in 0..255 and never passes a 16-bit limit. */
static int yuv_read_format(yuv_format *f)
{
    int16_t sub;
    if (!yuv_lane(0x1803F800u, &f->c0) || !yuv_lane(0x1803F808u, &f->c1) || !yuv_lane(0x1803F810u, &sub) ||
        !yuv_lane(0x1802FE40u, &f->ka) || !yuv_lane(0x1802FE50u, &f->kb) || !yuv_lane(0x1802FE60u, &f->kc))
        return 0;
    uint64_t sa = MEM64(0x1802FE00u), sc = MEM64(0x1802FE10u);
    if (!((sa == 0 && sc == 16) || (sa == 16 && sc == 0))) return 0;
    f->a_low = sa == 0;
    f->sub = (uint16_t)sub;
    if (f->c0 < 0 || f->c1 < 0 || sub < 0x7000) return 0;
    int u = 255 * 32 * f->c1 >> 16, v = 255 * 16 * f->c1 >> 16, y = 255 * 64 * f->c0 >> 16;
    return 2 * u + y <= 32767 && 5 * v + y <= 32767 && f->ka >= 0 && f->kc >= 0 && f->kb >= u + v;
}

static inline uint32_t yuv_channel(int value, int k, int sub)
{
    value += k;
    if (value > 32767) value = 32767;
    value -= sub;
    return value > 0 ? (uint32_t)value >> 4 : 0;
}

static inline uint32_t yuv_pixel(const yuv_format *f, int y, int u, int v)
{
    y = y * 64 * f->c0 >> 16; u = u * 32 * f->c1 >> 16; v = v * 16 * f->c1 >> 16;
    uint32_t a = yuv_channel(2 * u + y, f->ka, f->sub), b = yuv_channel(y - (u + v), f->kb, f->sub);
    uint32_t c = yuv_channel(5 * v + y, f->kc, f->sub);
    return (f->a_low ? a | c << 16 : a << 16 | c) | b << 8;
}

static inline void yuv_eight(uint8_t *dst, int16x8_t y, int16x8_t u2, int16x8_t uv, int16x8_t v5,
                             int16x8_t ka, int16x8_t kb, int16x8_t kc, uint16x8_t sub, int a_low)
{
    uint16x8_t a = vshrq_n_u16(vqsubq_u16(vreinterpretq_u16_s16(vqaddq_s16(vaddq_s16(u2, y), ka)), sub), 4);
    uint16x8_t b = vshrq_n_u16(vqsubq_u16(vreinterpretq_u16_s16(vqaddq_s16(vsubq_s16(y, uv), kb)), sub), 4);
    uint16x8_t c = vshrq_n_u16(vqsubq_u16(vreinterpretq_u16_s16(vqaddq_s16(vaddq_s16(v5, y), kc)), sub), 4);
    uint16x8_t low = vsliq_n_u16(a_low ? a : c, b, 8), high = a_low ? c : a;
    vst1q_u8(dst, vreinterpretq_u8_u16(vzip1q_u16(low, high)));
    vst1q_u8(dst + 16, vreinterpretq_u8_u16(vzip2q_u16(low, high)));
}

/* x * c >> 16, signed; c is positive, so the doubled product cannot saturate. */
static inline int16x8_t yuv_mulhi(int16x8_t x, int16_t c) { return vshrq_n_s16(vqdmulhq_n_s16(x, c), 1); }

static void yuv_blocks(const yuv_format *f, uint8_t *dst, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                       uint32_t blocks)
{
    int16x8_t ka = vdupq_n_s16(f->ka), kb = vdupq_n_s16(f->kb), kc = vdupq_n_s16(f->kc);
    uint16x8_t sub = vdupq_n_u16(f->sub);
    int a_low = f->a_low;
    while (blocks) {
        int two = blocks >= 2;
        uint8x8_t u8, v8;
        if (two) { u8 = vld1_u8(u); v8 = vld1_u8(v); }
        else {
            uint32_t w;
            memcpy(&w, u, 4); u8 = vreinterpret_u8_u32(vdup_n_u32(w));
            memcpy(&w, v, 4); v8 = vreinterpret_u8_u32(vdup_n_u32(w));
        }
        int16x8_t us = yuv_mulhi(vreinterpretq_s16_u16(vshll_n_u8(u8, 5)), f->c1);
        int16x8_t vs = yuv_mulhi(vreinterpretq_s16_u16(vshll_n_u8(v8, 4)), f->c1);
        int16x8_t uv = vaddq_s16(us, vs), u2 = vaddq_s16(us, us), v5 = vaddq_s16(vshlq_n_s16(vs, 2), vs);
        yuv_eight(dst, yuv_mulhi(vreinterpretq_s16_u16(vshll_n_u8(vld1_u8(y), 6)), f->c0),
                  vzip1q_s16(u2, u2), vzip1q_s16(uv, uv), vzip1q_s16(v5, v5), ka, kb, kc, sub, a_low);
        if (!two) break;
        yuv_eight(dst + 32, yuv_mulhi(vreinterpretq_s16_u16(vshll_n_u8(vld1_u8(y + 8), 6)), f->c0),
                  vzip2q_s16(u2, u2), vzip2q_s16(uv, uv), vzip2q_s16(v5, v5), ka, kb, kc, sub, a_low);
        dst += 64; y += 16; u += 8; v += 8; blocks -= 2;
    }
}

static int yuv_apart(uint32_t a, uint64_t a_size, uint32_t b, uint64_t b_size)
{
    return (uint64_t)a + a_size <= b || (uint64_t)b + b_size <= a;
}

/* From the first instruction of 0x18008000; 1 = done, the lifted body returns. */
int void_bs2_bink_yuv_row(void)
{
    if (yuv_inner) return 0;
    if (yuv_mode < 0) {
        const char *env = getenv("BIOSHOCK_BINK_YUV");
        yuv_mode = env && *env ? atoi(env) : 1;
        void_log("[void] Bink YUV rows: BIOSHOCK_BINK_YUV=%d", yuv_mode);
    }
    if (yuv_mode != 1 && yuv_mode != 2) return 0;
    uint32_t esp = g_esp, cell = MEM32(esp + 4u), count = MEM32(esp + 8u), phase = MEM32(esp + 12u);
    yuv_format f;
    if (!count || count > YUV_MAX_COUNT || !yuv_read_format(&f)) goto refuse;
    uint32_t head = count >= 8 ? (8u - phase) & 7u : count == 1 ? 1u : count - ((phase ^ count) & 1u);
    uint32_t blocks = (count - head) >> 3, left = (count - head) & 7u;
    uint32_t done = head + blocks * 8u, chroma = (head & 1u) + (head >> 1) + blocks * 4u;
    uint32_t dst = MEM32(cell), y = MEM32(cell + 4u), u = MEM32(cell + 8u), v = MEM32(cell + 12u);
    const uint32_t from[5] = { y, u, v, cell, esp - 0x40u };
    const uint32_t size[5] = { done, chroma, chroma, 16u, 0x50u };
    if ((uint64_t)dst + done * 4u > 0x100000000ull) goto refuse;
    for (int i = 0; i < 5; ++i)
        if ((uint64_t)from[i] + size[i] > 0x100000000ull || !yuv_apart(dst, done * 4ull, from[i], size[i])) goto refuse;

    uint8_t *tmp = NULL, *out = (uint8_t *)GPTR(dst);
    if (yuv_mode == 2) { if (!(tmp = malloc(done * 4u + 1u))) return 0; out = tmp; }
    const uint8_t *yp = (const uint8_t *)GPTR(y), *up = (const uint8_t *)GPTR(u), *vp = (const uint8_t *)GPTR(v);
    uint32_t i = 0, c = 0, px;
    if (head & 1u) { px = yuv_pixel(&f, yp[0], up[0], vp[0]); memcpy(out, &px, 4); i = c = 1; }
    for (; i < head; i += 2, ++c) {
        px = yuv_pixel(&f, yp[i], up[c], vp[c]); memcpy(out + i * 4u, &px, 4);
        px = yuv_pixel(&f, yp[i + 1], up[c], vp[c]); memcpy(out + i * 4u + 4, &px, 4);
    }
    yuv_blocks(&f, out + head * 4u, yp + head, up + c, vp + c, blocks);

    if (yuv_mode == 1) {
        MEM32(cell) = dst + done * 4u; MEM32(cell + 4u) = y + done;
        MEM32(cell + 8u) = u + chroma; MEM32(cell + 12u) = v + chroma;
        g_eax = left; g_ecx = u + chroma; g_edx = y + done;
        g_esp = esp + 4u;
        return 1;
    }
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    yuv_inner = 1;
    sub_18008000();
    yuv_inner = 0;
    const uint8_t *got = (const uint8_t *)GPTR(dst);
    ++yuv_calls; yuv_pixels += done;
    if (memcmp(got, tmp, done * 4u)) {
        uint32_t first = 0, a, b;
        while (got[first] == tmp[first]) ++first;
        first >>= 2;
        memcpy(&a, got + first * 4u, 4); memcpy(&b, tmp + first * 4u, 4);
        if (++yuv_bad_calls <= 16)
            void_log("[void] Bink YUV verify: pixel %u of %u (phase %u) lifted %08X native %08X", first, count, phase, a, b);
    }
    if ((g_eax != left || g_ecx != u + chroma || g_edx != y + done || g_esp != esp + 4u || g_ebx != ebx ||
         g_esi != esi || g_edi != edi || g_ebp != ebp || MEM32(cell) != dst + done * 4u || MEM32(cell + 4u) != y + done ||
         MEM32(cell + 8u) != u + chroma || MEM32(cell + 12u) != v + chroma) && ++yuv_bad_regs <= 16)
        void_log("[void] Bink YUV verify regs: count %u phase %u eax %u/%u ecx %08X/%08X edx %08X/%08X", count, phase,
                 g_eax, left, g_ecx, u + chroma, g_edx, y + done);
    if ((yuv_calls & 16383u) == 1)
        void_log("[void] Bink YUV verify: %llu rows, %llu pixels, %llu rows with other pixels, %llu with other registers, %llu refused",
                 (unsigned long long)yuv_calls, (unsigned long long)yuv_pixels, (unsigned long long)yuv_bad_calls,
                 (unsigned long long)yuv_bad_regs, (unsigned long long)yuv_refused);
    free(tmp);
    return 1;
refuse:
    if (++yuv_refused <= 4)
        void_log("[void] Bink YUV: row left to the lifted body (count %u phase %u, constants %04X %04X %04X %04X %04X, shifts %u %u)",
                 count, phase, MEM32(0x1803F810u) & 0xFFFFu, MEM32(0x1802FE40u) & 0xFFFFu, MEM32(0x1802FE50u) & 0xFFFFu,
                 MEM32(0x1802FE60u) & 0xFFFFu, MEM32(0x1803F808u) & 0xFFFFu, MEM32(0x1802FE00u), MEM32(0x1802FE10u));
    return 0;
}
