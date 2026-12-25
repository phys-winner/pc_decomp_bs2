#ifndef FMOD_SYNTH_CORE_H
#define FMOD_SYNTH_CORE_H
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

/* The synthesis window of bioshock_fmod_synth.c, shared with the off-lock copies (offlock_native.h). */
/* b, w: 64 values each as 16 columns of four rows. flip: column k of w is 15 - k. */
static inline void synth_four(const float *const b[4], const float *const w[4], int back, int16_t out[4])
{
    float32x4_t bc[16], wc[16];
    for (int k = 0; k < 16; k += 4) {
        float32x4x4_t t;
        for (int pass = 0; pass < 2; ++pass) {
            const float *const *s = pass ? w : b;
            float32x4_t r0 = vld1q_f32(s[0] + k), r1 = vld1q_f32(s[1] + k), r2 = vld1q_f32(s[2] + k), r3 = vld1q_f32(s[3] + k);
            float32x4x2_t p = vtrnq_f32(r0, r1), q = vtrnq_f32(r2, r3);
            t.val[0] = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0]));
            t.val[1] = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1]));
            t.val[2] = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0]));
            t.val[3] = vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1]));
            for (int i = 0; i < 4; ++i) {
                if (!pass) bc[k + i] = t.val[i];
                else wc[back ? 15 - (k + i) : k + i] = t.val[i];
            }
        }
    }
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (int k = 0; k < 16; ++k) {
        float64x2_t lo = vcvt_f64_f32(vget_low_f32(acc)), hi = vcvt_high_f64_f32(acc);
        float64x2_t bl = vcvt_f64_f32(vget_low_f32(bc[k])), bh = vcvt_high_f64_f32(bc[k]);
        float64x2_t wl = vcvt_f64_f32(vget_low_f32(wc[k])), wh = vcvt_high_f64_f32(wc[k]);
        if (back || (k & 1)) { lo = vfmsq_f64(lo, wl, bl); hi = vfmsq_f64(hi, wh, bh); }
        else { lo = vfmaq_f64(lo, wl, bl); hi = vfmaq_f64(hi, wh, bh); }
        acc = vcvt_high_f32_f64(vcvt_f32_f64(lo), hi);
    }
    float64x2_t scale = vdupq_n_f64(32767.0);
    float32x4_t v = vcvt_high_f32_f64(vcvt_f32_f64(vmulq_f64(vcvt_f64_f32(vget_low_f32(acc)), scale)),
                                      vmulq_f64(vcvt_high_f64_f32(acc), scale));
    vst1_s16(out, vqmovn_s32(vcvtnq_s32_f32(v)));
}

static void synth_run(const float *b, const float *w, uint32_t bo1, int16_t out[32])
{
    const float *br[4], *wr[4];
    for (int row = 0; row < 16; row += 4) {
        for (int i = 0; i < 4; ++i) { br[i] = b + 16 * (row + i); wr[i] = w + 32 * (row + i); }
        synth_four(br, wr, 0, out + row);
    }
    const float *bm = b + 256, *wm = w + 512;
    float acc = (float)((double)wm[0] * bm[0]);
    for (int k = 2; k < 16; k += 2) acc = (float)((double)wm[k] * bm[k] + acc);
    float v = (float)(acc * 32767.0);
    int32_t n = vcvtns_s32_f32(v);
    out[16] = (int16_t)(n > 32767 ? 32767 : n < -32768 ? -32768 : n);
    /* first w row: wm[2 * bo1 - 34 + 1 - k], so its lowest address (k = 15) is wm + 2 * bo1 - 48 */
    for (int row = 0; row < 15; row += 4) {
        int16_t four[4];
        for (int i = 0; i < 4; ++i) {
            int r = row + i > 14 ? 14 : row + i;
            br[i] = bm - 16 - 16 * r;
            wr[i] = wm + 2 * (int)bo1 - 48 - 32 * r;
        }
        synth_four(br, wr, 1, four);
        memcpy(out + 17 + row, four, (row == 12 ? 3u : 4u) * 2u);
    }
}

#endif
