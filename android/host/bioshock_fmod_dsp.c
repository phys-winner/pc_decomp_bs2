#include "host.h"
#include <math.h>

/* BS2 FMOD DSP, entered at the concrete lifted symbols (build_android.py).
 * BIOSHOCK_FMOD_NATIVE: 0 lifted, 1 native (default), 2 compare with lifted.
 * No allocation, clock, VM handoff or logging in the steady native path.
 * Arithmetic follows the lifted double x87 intermediates and float stores;
 * compile with -ffp-contract=off. NaN payloads may differ, no other tolerance.
 * EAX, flags and x87 C1 reproduce each accepted lifted exit; ECX/EDX are scratch.
 * Unusual layouts/aliases/parameter-update paths retain the lifted body.
 */
extern void sub_10FA6F7C(void), sub_10FE896D(void), sub_10FE8EAA(void), sub_10FED2C8(void);
static int fmod_mode = -1;
static _Thread_local int fmod_inner;
static uint64_t fmod_calls[4], fmod_bad[4];
/* Mode-2 only. Oracle recursion is excluded, so calls means accepted entries.
 * Stable rejection codes: 1 stack, 2 control, 3 args, 4 range/alias/VM,
 * 5 parameters, 6 scratch layout, 7 rings, 8 x87 slots, 9 allocation. */
enum { DSP_OK, DSP_STACK, DSP_CONTROL, DSP_ARGS, DSP_RANGE, DSP_PARAMS,
       DSP_SCRATCH, DSP_RINGS, DSP_X87, DSP_ALLOC, DSP_REASONS };
static const uint32_t fmod_va[4] = {0x10FA6F7Cu, 0x10FE896Du, 0x10FE8EAAu, 0x10FED2C8u};
static uint64_t fmod_rejected[4], fmod_reasons[4][DSP_REASONS];

/* Optional in the standalone host harness; installed only in mode 2. */
extern void void_fmod_yield_diag_enable(void) __attribute__((weak));
extern void void_fmod_yield_diag_counts(uint64_t *, uint64_t *) __attribute__((weak));
typedef struct {
    uint64_t yields, handoffs; double st[8]; int64_t shadow[8];
    int depth; unsigned top; uint16_t tags;
} dsp_diag;
static void dsp_diag_before(dsp_diag *d)
{
    d->yields = d->handoffs = 0;
    if (void_fmod_yield_diag_counts) void_fmod_yield_diag_counts(&d->yields, &d->handoffs);
    memcpy(d->st, g_st, sizeof d->st);
    memcpy(d->shadow, g_st_i64, sizeof d->shadow);
    d->depth = g_fp_top; d->top = lift32_top(); d->tags = g_fpu_tw;
}
/* The window base is a host implementation detail, and a VM handoff reloads
 * all eight logical values at the then-current base. TOP remains architectural
 * (FNSTENV sees it). Compare every logical tag and every payload/shadow,
 * including empty registers: FLDENV may make their retained payload visible. */
static int dsp_x87_same(const dsp_diag *d)
{
    if (g_fp_sp < 0 || g_fp_sp > RECOMP_X87_SLOTS - 8 || g_fp_top != d->depth || lift32_top() != d->top)
        return 0;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned got_tag = (g_fpu_tw >> (2u * ((lift32_top() + i) & 7u))) & 3u;
        unsigned want_tag = (d->tags >> (2u * ((d->top + i) & 7u))) & 3u;
        if (got_tag != want_tag || memcmp(&g_st[i], &d->st[i], sizeof(double)) || g_st_i64[i] != d->shadow[i])
            return 0;
    }
    return 1;
}
static void dsp_diag_context(unsigned id, const dsp_diag *d)
{
    uint64_t y = 0, h = 0;
    if (void_fmod_yield_diag_counts) void_fmod_yield_diag_counts(&y, &h);
    void_log("[native-ports] FMOD %08X exit mismatch yields=%llu handoffs=%llu counters=%s",
             fmod_va[id], (unsigned long long)(y-d->yields), (unsigned long long)(h-d->handoffs),
             void_fmod_yield_diag_counts ? "available" : "unavailable");
    if (g_fp_sp < 0 || g_fp_sp > RECOMP_X87_SLOTS - 8) return;
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t got, want;
        memcpy(&got, &g_st[i], 8); memcpy(&want, &d->st[i], 8);
        if (got != want || g_st_i64[i] != d->shadow[i])
            void_log("[native-ports] FMOD %08X ST%u lifted=%016llX:%016llX native=%016llX:%016llX",
                     fmod_va[id], i, (unsigned long long)got, (unsigned long long)g_st_i64[i],
                     (unsigned long long)want, (unsigned long long)d->shadow[i]);
    }
}
#define DSP_DIFF(id, name, got, want) do { \
    uint64_t _got = (uint64_t)(got), _want = (uint64_t)(want); \
    if (_got != _want) void_log("[native-ports] FMOD %08X field %s lifted=%llX native=%llX", \
        fmod_va[id], name, (unsigned long long)_got, (unsigned long long)_want); \
} while (0)
#define DSP_EXIT_FIELDS(id, esp, ebx, esi, edi, ebp, mx, cw, sw, tags, sp, top, bias, cmp, eax, fk, fa, fb, fc) do { \
    DSP_DIFF(id, "esp", g_esp, esp); DSP_DIFF(id, "ebx", g_ebx, ebx); \
    DSP_DIFF(id, "esi", g_esi, esi); DSP_DIFF(id, "edi", g_edi, edi); DSP_DIFF(id, "ebp", g_ebp, ebp); \
    DSP_DIFF(id, "mxcsr", g_mxcsr, mx); DSP_DIFF(id, "cw", g_fpu_cw, cw); DSP_DIFF(id, "sw", g_fpu_sw, sw); \
    DSP_DIFF(id, "tags", g_fpu_tw, tags); DSP_DIFF(id, "fp_sp", g_fp_sp, sp); \
    DSP_DIFF(id, "fp_top", g_fp_top, top); DSP_DIFF(id, "top_bias", g_fpu_top_bias, bias); \
    DSP_DIFF(id, "cmp", void_fpu_cmp, cmp); DSP_DIFF(id, "eax", g_eax, eax); \
    DSP_DIFF(id, "flag_k", g_flag_k, fk); DSP_DIFF(id, "flag_a", g_flag_a, fa); \
    DSP_DIFF(id, "flag_b", g_flag_b, fb); DSP_DIFF(id, "flag_cf", g_flag_cf, fc); \
} while (0)

static void dsp_log_counts(unsigned id, unsigned reason)
{
    void_log("[native-ports] FMOD %08X calls=%llu mismatches=%llu accepted=%llu rejected=%llu reason=%u reason_rejected=%llu",
             fmod_va[id], (unsigned long long)fmod_calls[id], (unsigned long long)fmod_bad[id],
             (unsigned long long)fmod_calls[id], (unsigned long long)fmod_rejected[id], reason,
             (unsigned long long)fmod_reasons[id][reason]);
}
static int dsp_reject(unsigned id, unsigned reason)
{
    if (fmod_mode == 2) {
        uint64_t total = ++fmod_rejected[id], count = ++fmod_reasons[id][reason];
        if (count == 1u || !(total & 4095u)) dsp_log_counts(id, reason);
    }
    return 0;
}

static float dsp_f(uint32_t a) { float v; memcpy(&v, GPTR(a), 4); return v; }
static double dsp_d(uint32_t a) { double v; memcpy(&v, GPTR(a), 8); return v; }
static void dsp_put(uint32_t a, float v) { memcpy(GPTR(a), &v, 4); }
static int dsp_apart(uint64_t a, uint64_t n, uint64_t b, uint64_t m)
{ return !n || !m || a + n <= b || b + m <= a; }

typedef struct { uint32_t a, n; int write; } dsp_range;
typedef struct { dsp_range r[20]; unsigned count; size_t bytes; } dsp_plan;

/* Input/output may be exactly in-place. Every other alias, wrap or overlap
 * with the lifted stack frame falls back before any guest write. */
static int dsp_range_add(dsp_plan *p, uint32_t a, uint64_t n, int write)
{
    if (!n) return 1;
    if (!a || (a & 3u) || n > 16u * 1024u * 1024u || (uint64_t)a + n > 0x100000000ull ||
        !dsp_apart(a, n, (uint64_t)g_esp - 256u, 512u) || p->count == 20) return 0;
    for (unsigned j = 0; j < p->count; ++j)
        if (!dsp_apart(a, n, p->r[j].a, p->r[j].n)) return 0;
    if (fmod_mode == 2 && (!void_vm_readable(a, (uint32_t)n) ||
        (write && !void_vm_writable(a, (uint32_t)n)))) return 0;
    p->r[p->count++] = (dsp_range){ a, (uint32_t)n, write };
    if (write) p->bytes += (size_t)n;
    return 1;
}
static int dsp_io(dsp_plan *p, uint32_t in, uint32_t out, uint64_t bytes)
{
    return dsp_range_add(p, out, bytes, 1) &&
           (in == out || dsp_range_add(p, in, bytes, 0));
}
/* Original 10FE9CFB..10FE9D25 constructor aligns two arrays INSIDE state.
 * The existing state range already checks permissions/aliases and snapshots
 * them once. No other contained/partial overlap earns this exception.
 * Disjoint external scratch retains the previous range/alias checks. */
static int dsp_reverb_scratch(dsp_plan *p, uint32_t s, uint32_t a,
                              uint32_t n, unsigned alignment_offset)
{
    if (dsp_apart(a, n, s, 0x5acu)) return dsp_range_add(p, a, n, 1);
    uint64_t expected = ((uint64_t)s + alignment_offset) & ~15ull;
    return p->count && p->r[0].a == s && p->r[0].n == 0x5acu && p->r[0].write &&
           a == expected && a >= s && (uint64_t)a + n <= (uint64_t)s + 0x5acu;
}
static int dsp_ring(dsp_plan *p, uint32_t ptr, uint32_t mask)
{
    /* Power-of-two geometry, including the one-element ring. */
    return mask < 1048576u && !(mask & (mask + 1u)) &&
           dsp_range_add(p, ptr, ((uint64_t)mask + 1u) * 4u, 1);
}
static uint32_t dsp_dec(uint32_t cell, uint32_t mask)
{ uint32_t i = (MEM32(cell) - 1u) & mask; MEM32(cell) = i; return i; }

/* A raw lift needs these physical temporary slots even when caller tags have
 * holes (FLDENV). Apply the same conservative guard to rewritten bodies.
 * Avoid window recentring too: it would change the lifted return's SP. */
static int dsp_x87_slots(unsigned count)
{
    if (!count) return 1;
    if (g_fp_sp < 8 + (int)count || g_fp_sp > RECOMP_X87_SLOTS - 9) return 0;
    unsigned top = lift32_top();
    for (unsigned j = 1; j <= count; ++j)
        if (((g_fpu_tw >> (2u * ((top - j) & 7u))) & 3u) != 3u) return 0;
    return 1;
}

/* Only actual floating output cells may ignore a NaN's payload/sign. State
 * pointers, flags, counts and ring indices always compare as integer bits. */
static int dsp_float_word(unsigned id, uint32_t s, uint32_t a)
{
    if (id == 1 || a < s || (uint64_t)a >= (uint64_t)s + (id == 0 ? 0x254u : 0x5acu)) return 1;
    unsigned x = a - s;
    if (id == 0) return x >= 0x13cu && x < 0x23cu;
    uint64_t h = ((uint64_t)s + 0x1a3u) & ~15ull;
    uint64_t b = ((uint64_t)s + 0x103u) & ~15ull;
    if ((MEM32(s + 0x1f4u) == h && a >= h && (uint64_t)a + 4u <= h + 32u) ||
        (MEM32(s + 0x1f8u) == b && a >= b && (uint64_t)a + 4u <= b + 96u)) return 1;
    return (x >= 0x18u && x <= 0x28u) || x == 0x44u || x == 0x48u ||
           (x >= 0x74u && x < 0xf4u) || (x >= 0x21cu && x < 0x27cu) ||
           (x >= 0x284u && x <= 0x28cu) || (x >= 0x29cu && x <= 0x2a4u) ||
           (x >= 0x2acu && x <= 0x2b4u) || (x >= 0x2c0u && x <= 0x2c8u);
}

/* 10FE896D: downmix to the reverb's mono scratch. The 6/8-channel fast
 * paths truncate the frame count to a multiple of four and use a DOUBLE
 * sum (with channels 0/1 reversed after each first frame in that group).
 * Other channel counts round to float after EVERY channel addition. */
static void dsp_downmix(uint32_t s, uint32_t in, uint32_t n, uint32_t ch)
{
    uint32_t out = MEM32(s + 4u);
    if (ch == 1) { memcpy(GPTR(out), GPTR(in), n * 4u); return; }
    uint32_t count = ch == 6 || ch == 8 ? n & ~3u : n, i = 0;
#if defined(__aarch64__)
    if (ch == 2) for (; i + 4u <= n; i += 4u) {                 /* a sum of two floats: once rounded from double, or done in float */
        float32x4x2_t v = vld2q_f32((float *)GPTR(in + i * 8u));
        vst1q_f32((float *)GPTR(out + i * 4u), vaddq_f32(v.val[1], vaddq_f32(v.val[0], vdupq_n_f32(0.0f))));
    }
#endif
    for (; i < count; ++i) {
        uint32_t src = in + i * ch * 4u;
        if (ch == 6 || ch == 8) {
            unsigned first = (i & 3u) ? 1u : 0u;
            double v = (double)dsp_f(src + first * 4u) + dsp_f(src + (first ^ 1u) * 4u);
            for (unsigned c = 2; c < ch; ++c) v += dsp_f(src + c * 4u);
            dsp_put(out + i * 4u, (float)v);
        } else {
            float v = 0.0f;
            for (unsigned c = 0; c < ch; ++c) v = (float)((double)dsp_f(src + c * 4u) + v);
            dsp_put(out + i * 4u, v);
        }
    }
}

/* 10FA6F7C: direct-form-I biquad, stable coefficients only. Parameter
 * recalculation calls trig/CRT helpers and remains lifted for that block.
 * All masks/channels 1..16 are supported; unrolled mono/stereo/6/8 paths
 * toggle the anti-denormal bias per FRAME, generic code per CHANNEL/sample.
 * Retain that unusual ordering even when the bias is normally inaudible. */
static void dsp_biquad(uint32_t s, uint32_t in, uint32_t out, uint32_t n, uint32_t ch)
{
    unsigned mask = MEM16(s + 0x24u), full = (1u << ch) - 1u;
    double b0 = dsp_f(s + 0x248), b1 = dsp_f(s + 0x24c), b2 = dsp_f(s + 0x250);
    double a0 = dsp_f(s + 0x23c), a1 = dsp_f(s + 0x240), a2 = dsp_f(s + 0x244);
    float bias = dsp_f(0x116e0b88u);
    int interleaved = (ch == 1 || ch == 2 || ch == 6 || ch == 8) && (mask & full) == full;
#if defined(__aarch64__)
    /* Two independent channels per NEON vector. Double lanes preserve the
     * lifted x87 intermediate precision; float SIMD/FMA would change it. */
    if (interleaved && ch != 1) {
        for (uint32_t i = 0; i < n; ++i) {
            for (unsigned c = 0; c < ch; c += 2) {
                uint32_t at = (i * ch + c) * 4u, h = s + 0x13cu + c * 4u;
                float32x2_t old_x = vld1_f32((float *)GPTR(h));
                float32x2_t old_y = vld1_f32((float *)GPTR(h + 0x80u));
                float32x2_t x = vcvt_f32_f64(vaddq_f64(vcvt_f64_f32(vld1_f32((float *)GPTR(in + at))),
                                                     vdupq_n_f64(bias)));
                float64x2_t y = vaddq_f64(vmulq_n_f64(vcvt_f64_f32(x), b0),
                                         vmulq_n_f64(vcvt_f64_f32(old_x), b1));
                y = vaddq_f64(y, vmulq_n_f64(vcvt_f64_f32(vld1_f32((float *)GPTR(h + 0x40u))), b2));
                y = vsubq_f64(y, vmulq_n_f64(vcvt_f64_f32(old_y), a1));
                y = vsubq_f64(y, vmulq_n_f64(vcvt_f64_f32(vld1_f32((float *)GPTR(h + 0xc0u))), a2));
                float32x2_t v = vcvt_f32_f64(vdivq_f64(y, vdupq_n_f64(a0)));
                vst1_f32((float *)GPTR(h + 0x40u), old_x); vst1_f32((float *)GPTR(h), x);
                vst1_f32((float *)GPTR(h + 0xc0u), old_y); vst1_f32((float *)GPTR(h + 0x80u), v);
                vst1_f32((float *)GPTR(out + at), v);
            }
            bias = -bias;
        }
        dsp_put(0x116e0b88u, bias);
        return;
    }
#endif
    for (unsigned outer = 0; outer < (interleaved ? n : ch); ++outer) {
        for (unsigned inner = 0; inner < (interleaved ? ch : n); ++inner) {
            unsigned c = interleaved ? inner : outer, i = interleaved ? outer : inner;
            uint32_t at = (i * ch + c) * 4u, h = s + 0x13cu + c * 4u;
            float x = dsp_f(in + at);
            if (!(mask & (1u << c))) { dsp_put(out + at, x); continue; }
            x = (float)((double)x + bias);
            double y = b0 * x + b1 * dsp_f(h);
            y += b2 * dsp_f(h + 0x40u);
            y -= a1 * dsp_f(h + 0x80u);
            y -= a2 * dsp_f(h + 0xc0u);
            float v = (float)(y / a0);
            dsp_put(h + 0x40u, dsp_f(h)); dsp_put(h, x);
            dsp_put(h + 0xc0u, dsp_f(h + 0x80u)); dsp_put(h + 0x80u, v);
            dsp_put(out + at, v);
            if (!interleaved) bias = -bias;
        }
        if (interleaved) bias = -bias;
    }
    dsp_put(0x116e0b88u, bias);
}

/* A ramp has a target, a current value, the previous target and old value.
 * Comparing as C floats also gives the lifted unordered/NaN branch. */
static void dsp_ramp_setup(uint32_t s, unsigned target, unsigned flag,
                            unsigned current, unsigned old, unsigned previous)
{
    float v = dsp_f(s + target);
    dsp_put(s + current, v);
    MEM8(s + flag) = (uint8_t)(v != dsp_f(s + previous));
    if (MEM8(s + flag)) {
        dsp_put(s + old, dsp_f(s + previous)); dsp_put(s + previous, v);
    }
}
static float dsp_ramp(uint32_t s, unsigned flag, unsigned current, unsigned old,
                      uint32_t i, uint32_t remain, float inv)
{
    if (!MEM8(s + flag)) return dsp_f(s + current);
    return (float)(((double)dsp_f(s + old) * remain + (double)dsp_f(s + current) * i) * inv);
}

#if defined(__aarch64__)
/* The same block when nothing ramps (all flags of the set-up are 0) and all eight lines run: what a room sounds like until its parameters change.
 * State in locals, the eight lines in vectors. Rounding: a sum, difference or product of two floats is the same rounded once from double or done in
 * float; a product of two floats is exact in double, so a fused multiply-add in double is the separate one. Every other step keeps its double. */
static inline float32x4_t dsp_mad4(float32x4_t a, float32x4_t b, float64x2_t k)          /* (float)((double)b * k + a) */
{
    return vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_f64(vcvt_f64_f32(vget_low_f32(a)), vcvt_f64_f32(vget_low_f32(b)), k)),
                             vfmaq_f64(vcvt_high_f64_f32(a), vcvt_high_f64_f32(b), k));
}
static inline float32x4_t dsp_msb4(float32x4_t a, float32x4_t b, float64x2_t k)          /* (float)((double)a - (double)b * k) */
{
    return vcvt_high_f32_f64(vcvt_f32_f64(vfmsq_f64(vcvt_f64_f32(vget_low_f32(a)), vcvt_f64_f32(vget_low_f32(b)), k)),
                             vfmsq_f64(vcvt_high_f64_f32(a), vcvt_high_f64_f32(b), k));
}
static inline float32x4_t dsp_mad4v(float32x4_t a, float32x4_t b, const float64x2_t *k)
{
    return vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_f64(vcvt_f64_f32(vget_low_f32(a)), vcvt_f64_f32(vget_low_f32(b)), k[0])),
                             vfmaq_f64(vcvt_high_f64_f32(a), vcvt_high_f64_f32(b), k[1]));
}
static void dsp_reverb_steady(uint32_t s, uint32_t in, uint32_t out, uint32_t ch, uint32_t n, float dry, unsigned mask)
{
    enum { WRITE = 0x3bc, READ = 0x3dc, LATE = 0x41c, TAP = 0x4cc, EARLY = 0x554 };
    const float *mono = GPTR(MEM32(s + 4u)), *input = GPTR(in);
    float *delay = GPTR(MEM32(s + 0x43cu)), *early = GPTR(MEM32(s + 0x510u)), *output = GPTR(out), *line[8], *pass[2];
    const uint32_t main_mask = MEM32(s + 0x4c0u), early_mask = MEM32(s + 0x550u), delay_at = MEM32(s + 0x4c4u), first_at = MEM32(s + 0x4c8u);
    uint32_t m[8], write[8], read[8], late[8], tap[8], tap_early[8], pass_mask[2], pass_write[2], pass_read[2];
    float64x2_t gain_line[4], direct[4], keep[4];
    for (unsigned j = 0; j < 8; ++j) {
        const uint32_t b = s + j * 4u;
        line[j] = GPTR(MEM32(b + 0x2d4u)); m[j] = MEM32(b + 0x39cu);
        write[j] = MEM32(b + WRITE); read[j] = MEM32(b + READ); late[j] = MEM32(b + LATE); tap[j] = MEM32(b + TAP); tap_early[j] = MEM32(b + EARLY);
    }
    for (unsigned j = 0; j < 2; ++j) {
        const uint32_t a = s + 0x594u + j * 4u;
        pass[j] = GPTR(MEM32(a - 0x20u)); pass_mask[j] = MEM32(a); pass_write[j] = MEM32(a + 8u); pass_read[j] = MEM32(a + 0x10u);
    }
    for (unsigned j = 0; j < 4; ++j) {
        gain_line[j] = vcvt_f64_f32(vld1_f32(GPTR(s + 0x21cu + j * 8u)));
        direct[j] = vcvt_f64_f32(vld1_f32(GPTR(s + 0x74u + j * 8u)));
        keep[j] = vcvt_f64_f32(vld1_f32(GPTR(s + 0x94u + j * 8u)));
    }
    const double lp = dsp_f(s + 0x18u), complement = (float)(1.0 - lp), all_pass = dsp_f(s + 0x2ccu), dry_gain = dry;
    const float64x2_t spread = vdupq_n_f64((double)dsp_f(s + 0x284u));
    const float wet = dsp_f(s + 0x2c0u), gain_first = dsp_f(s + 0x2acu), gain_tap = dsp_f(s + 0x29cu);
    const int filter = 0.0 != dsp_f(s + 0x40u), stereo = ch == 2 && (mask & 3u) == 3u;
    const double c0 = dsp_f(s + 0x2cu), c1 = dsp_f(s + 0x30u), c2 = dsp_f(s + 0x34u), c3 = dsp_f(s + 0x38u), c4 = dsp_f(s + 0x3cu);
    float low1 = dsp_f(s + 0x24u), low2 = dsp_f(s + 0x28u), z1 = dsp_f(s + 0x44u), z2 = dsp_f(s + 0x48u);
    float *history = GPTR(MEM32(s + 0x1f4u)), *butterfly = GPTR(MEM32(s + 0x1f8u));
    float32x4_t h0 = vld1q_f32(history), h1 = vld1q_f32(history + 4), x0 = h0, x1 = h1, y0 = h0, y1 = h1, w0 = h0, w1 = h1;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t back = i + 1u;
        low1 = (float)__builtin_fma(lp, mono[i], (double)low1 * complement);
        low2 = (float)__builtin_fma(lp, low1, (double)low2 * complement);
        float v = low2;
        if (filter) {
            const float t = (float)__builtin_fma(c0, v, z1);
            const double q = __builtin_fma(c1, v, z2);
            z1 = (float)__builtin_fma(c3, t, q);
            z2 = (float)__builtin_fma(c4, t, (double)v * c2);
            v = t;
        }
        delay[(delay_at - back) & main_mask] = v;
        v = delay[(first_at - back) & main_mask] * gain_first;
        for (unsigned j = 0; j < 2; ++j) {
            const float t = (float)__builtin_fma(-all_pass, v, pass[j][(pass_read[j] - back) & pass_mask[j]]);
            pass[j][(pass_write[j] - back) & pass_mask[j]] = (float)__builtin_fma(all_pass, t, v);
            v = t;
        }
        early[(tap_early[0] - back) & early_mask] = v;
#define DSP_LANE(j, k) (vld1q_lane_f32(delay + ((tap[j] - back) & main_mask), t, k))
#define DSP_LINE(j, k) (vld1q_lane_f32(line[j] + ((read[j] - back) & m[j]), r, k))
        float32x4_t t = vdupq_n_f32(0), r = t;
        t = DSP_LANE(0, 0); t = DSP_LANE(1, 1); t = DSP_LANE(2, 2); t = DSP_LANE(3, 3);
        r = DSP_LINE(0, 0); r = DSP_LINE(1, 1); r = DSP_LINE(2, 2); r = DSP_LINE(3, 3);
        h0 = vmulq_n_f32(dsp_mad4v(vmulq_n_f32(t, gain_tap), r, gain_line), wet);
        h0 = vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_f64(vmulq_f64(keep[0], vcvt_f64_f32(vget_low_f32(w0))), direct[0], vcvt_f64_f32(vget_low_f32(h0)))),
                               vfmaq_f64(vmulq_f64(keep[1], vcvt_high_f64_f32(w0)), direct[1], vcvt_high_f64_f32(h0)));
        t = DSP_LANE(4, 0); t = DSP_LANE(5, 1); t = DSP_LANE(6, 2); t = DSP_LANE(7, 3);
        r = DSP_LINE(4, 0); r = DSP_LINE(5, 1); r = DSP_LINE(6, 2); r = DSP_LINE(7, 3);
        h1 = vmulq_n_f32(dsp_mad4v(vmulq_n_f32(t, gain_tap), r, gain_line + 2), wet);
        h1 = vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_f64(vmulq_f64(keep[2], vcvt_f64_f32(vget_low_f32(w1))), direct[2], vcvt_f64_f32(vget_low_f32(h1)))),
                               vfmaq_f64(vmulq_f64(keep[3], vcvt_high_f64_f32(w1)), direct[3], vcvt_high_f64_f32(h1)));
#undef DSP_LANE
#undef DSP_LINE
        w0 = h0; w1 = h1;                                       /* the history for the next frame */
        float32x4_t a = vuzp1q_f32(h0, h1), b = vuzp2q_f32(h0, h1), p = dsp_mad4(a, b, spread), q = dsp_msb4(b, a, spread);
        x0 = vzip1q_f32(p, q); x1 = vzip2q_f32(p, q);
        a = vcombine_f32(vget_low_f32(x0), vget_low_f32(x1)); b = vcombine_f32(vget_high_f32(x0), vget_high_f32(x1));
        p = dsp_mad4(a, b, spread); q = dsp_msb4(b, a, spread);
        y0 = vcombine_f32(vget_low_f32(p), vget_low_f32(q)); y1 = vcombine_f32(vget_high_f32(p), vget_high_f32(q));
        const float32x4_t e0 = dsp_mad4(y0, y1, spread), e1 = dsp_msb4(y1, y0, spread);
        if (back == n) { vst1q_f32(butterfly + 16, e0); vst1q_f32(butterfly + 20, e1); }
#define DSP_STORE(j, e, k) vst1q_lane_f32(line[j] + ((write[j] - back) & m[j]), e, k)
        DSP_STORE(0, e0, 1); DSP_STORE(1, e0, 2); DSP_STORE(2, e0, 3); DSP_STORE(3, e1, 0);
        DSP_STORE(4, e1, 1); DSP_STORE(5, e1, 2); DSP_STORE(6, e1, 3); DSP_STORE(7, e0, 0);
#undef DSP_STORE
        if (stereo) {
            float32x2_t late_sum = vdup_n_f32(0), early_sum = late_sum;
            for (unsigned j = 0; j < 8; j += 2) {
                float32x2_t l = vld1_dup_f32(line[j] + ((late[j] - back) & m[j])), e = j ? vld1_dup_f32(early + ((tap_early[j] - back) & early_mask)) : vdup_n_f32(v);
                l = vld1_lane_f32(line[j + 1] + ((late[j + 1] - back) & m[j + 1]), l, 1);
                e = vld1_lane_f32(early + ((tap_early[j + 1] - back) & early_mask), e, 1);
                late_sum = vadd_f32(l, late_sum); early_sum = vadd_f32(early_sum, e);
            }
            float64x2_t result = vcvt_f64_f32(early_sum);
            if (dry != 0.0f) result = vfmaq_n_f64(result, vcvt_f64_f32(vld1_f32(input + 2u * i)), dry_gain);
            vst1_f32(output + 2u * i, vcvt_f32_f64(vaddq_f64(result, vcvt_f64_f32(late_sum))));
            continue;
        }
        for (unsigned c = 0; c < ch; ++c) {
            const uint32_t at = i * ch + c;
            if (!(mask & (1u << c))) { output[at] = input[at]; continue; }
            float late_sum = 0.0f, early_sum = 0.0f;
            for (unsigned tt = c; tt < 8u / ch * ch; tt += ch) {
                late_sum = line[tt][(late[tt] - back) & m[tt]] + late_sum;
                early_sum = early_sum + (tt ? early[(tap_early[tt] - back) & early_mask] : v);
            }
            const double result = dry != 0.0f ? __builtin_fma(dry_gain, input[at], early_sum) : early_sum;
            output[at] = (float)(result + late_sum);
        }
    }
    vst1q_f32(history, h0); vst1q_f32(history + 4, h1);
    vst1q_f32(butterfly, x0); vst1q_f32(butterfly + 4, x1); vst1q_f32(butterfly + 8, y0); vst1q_f32(butterfly + 12, y1);
    dsp_put(s + 0x24u, low1); dsp_put(s + 0x28u, low2);
    if (filter) { dsp_put(s + 0x44u, z1); dsp_put(s + 0x48u, z2); }
    MEM32(s + 0x4c4u) = (delay_at - n) & main_mask; MEM32(s + 0x4c8u) = (first_at - n) & main_mask;
    for (unsigned j = 0; j < 2; ++j) {
        MEM32(s + 0x59cu + j * 4u) = (pass_write[j] - n) & pass_mask[j]; MEM32(s + 0x5a4u + j * 4u) = (pass_read[j] - n) & pass_mask[j];
    }
    for (unsigned j = 0; j < 8; ++j) {
        const uint32_t b = s + j * 4u;
        MEM32(b + WRITE) = (write[j] - n) & m[j]; MEM32(b + READ) = (read[j] - n) & m[j];
        MEM32(b + TAP) = (tap[j] - n) & main_mask; MEM32(b + EARLY) = (tap_early[j] - n) & early_mask;
    }
    for (unsigned c = 0; c < ch; ++c)
        if (mask & (1u << c)) for (unsigned t = c; t < 8u / ch * ch; t += ch) MEM32(s + LATE + t * 4u) = (late[t] - n) & m[t];
}
static int dsp_reverb_is_steady(uint32_t s)
{
    uint32_t moving = MEM8(s + 0x14u) | MEM8(s + 0x280u) | MEM8(s + 0x298u) | MEM8(s + 0x2a8u) | MEM8(s + 0x2bcu) | MEM8(s + 0x4b0u);
    for (unsigned j = 0; j < 8; ++j) moving |= MEM8(s + 0x4b1u + j) | MEM8(s + 0x394u + j) | MEM8(s + 0x6cu + j);
    return !moving && MEM32(s + 0x2d0u) == 8u;
}
#endif

/* 10FE8EAA: FMOD network reverb. Nine early taps, eight feedback delay
 * lines with parameter/damping ramps, two all-pass stages and an 8-way
 * butterfly. Locals remove the per-instruction VM register/stack traffic.
 * Every explicit (float) corresponds to an x87 FST/FSTP dword in the body.
 */
static void dsp_reverb(uint32_t s, uint32_t in, uint32_t out, uint32_t ch,
                       uint32_t n, float dry, unsigned mask)
{
    double bias = dsp_d(0x1154d130u);
    float inv = (float)(1.0 / (double)n);
    unsigned scalar_from = 0;
#if defined(__aarch64__)
    if (!(ch & 1u)) {
        float64x2_t shift = vdupq_n_f64(bias);
        const float *from = GPTR(in); float *to = GPTR(out);
        for (uint32_t i = 0; i < n; ++i, from += ch, to += ch, shift = vnegq_f64(shift))
            for (unsigned c = 0; c < ch; c += 2) vst1_f32(to + c, vcvt_f32_f64(vaddq_f64(vcvt_f64_f32(vld1_f32(from + c)), shift)));
        scalar_from = ch;
    }
#endif
    for (unsigned c = scalar_from; c < ch; ++c)
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t at = (i * ch + c) * 4u;
            dsp_put(out + at, (float)((double)dsp_f(in + at) + ((i & 1u) ? -bias : bias)));
        }
    dsp_downmix(s, out, n, ch);
    unsigned main_mask = MEM32(s + 0x4c0u), cursor = MEM32(s + 0x4c4u);
    for (unsigned j = 0; j < 9; ++j) {
        uint32_t a = s + 0x468u + j * 4u;
        MEM32(a + 0x60u) = (MEM32(a) + cursor - 1u) & main_mask;
        MEM8(s + 0x4b0u + j) = (uint8_t)(MEM32(a) != MEM32(a + 0x24u));
        if (MEM8(s + 0x4b0u + j)) {
            MEM32(a + 0x84u) = (MEM32(a + 0x24u) + cursor - 1u) & main_mask;
            MEM32(a + 0x24u) = MEM32(a);
        }
    }
    for (unsigned j = 0; j < 8; ++j) {
        unsigned b = j * 4u;
        uint32_t a = s + 0x314u + b;
        unsigned m = MEM32(a + 0x88u), pos = MEM32(a + 0xa8u);
        MEM32(a + 0xc8u) = (pos + MEM32(a) - 1u) & m;
        MEM32(a + 0x108u) = (pos + MEM32(a + 0x40u) - 1u) & m;
        MEM8(s + 0x394u + j) = (uint8_t)(MEM32(a) != MEM32(a + 0x20u));
        if (MEM8(s + 0x394u + j)) {
            MEM32(a + 0xe8u) = (pos + MEM32(a + 0x20u) - 1u) & m;
            MEM32(a + 0x20u) = MEM32(a);
        }
        float target = dsp_f(s + 0x1fcu + b);
        dsp_put(s + 0x21cu + b, target);
        if (target == dsp_f(s + 0x23cu + b)) dsp_put(s + 0x25cu + b, target);
        else {
            if (!MEM8(s + 0x394u + j)) {
                MEM8(s + 0x394u + j) = 1;
                MEM32(a + 0xe8u) = (MEM32(a + 0x20u) + pos - 1u) & m;
            }
            dsp_put(s + 0x25cu + b, dsp_f(s + 0x23cu + b));
            dsp_put(s + 0x23cu + b, target);
        }
        target = dsp_f(s + 0x4cu + b);
        dsp_put(s + 0x74u + b, target);
        dsp_put(s + 0x94u + b, (float)(1.0 - (double)target));
        MEM8(s + 0x6cu + j) = (uint8_t)(target != dsp_f(s + 0xd4u + b));
        if (MEM8(s + 0x6cu + j)) {
            dsp_put(s + 0xb4u + b, dsp_f(s + 0xd4u + b));
            dsp_put(s + 0xd4u + b, target);
        }
    }
    dsp_ramp_setup(s, 0x294, 0x298, 0x29c, 0x2a0, 0x2a4);
    dsp_ramp_setup(s, 0x290, 0x2a8, 0x2ac, 0x2b0, 0x2b4);
    dsp_ramp_setup(s, 0x10, 0x14, 0x18, 0x1c, 0x20);
    dsp_ramp_setup(s, 0x27c, 0x280, 0x284, 0x288, 0x28c);
    dsp_ramp_setup(s, 0x2b8, 0x2bc, 0x2c0, 0x2c4, 0x2c8);

#if defined(__aarch64__)
    if (dsp_reverb_is_steady(s)) { dsp_reverb_steady(s, in, out, ch, n, dry, mask); return; }
#endif
    uint32_t mono = MEM32(s + 4u), delay = MEM32(s + 0x43cu);
    uint32_t early = MEM32(s + 0x510u), early_mask = MEM32(s + 0x550u);
    uint32_t history = MEM32(s + 0x1f4u), butterfly = MEM32(s + 0x1f8u);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t remain = n - i;
        float lp = dsp_ramp(s, 0x14, 0x18, 0x1c, i, remain, inv);
        float spread = dsp_ramp(s, 0x280, 0x284, 0x288, i, remain, inv);
        float wet = dsp_ramp(s, 0x2bc, 0x2c0, 0x2c4, i, remain, inv);
        float complement = (float)(1.0 - (double)lp);
        float v = (float)((double)dsp_f(s + 0x24u) * complement + (double)lp * dsp_f(mono + i * 4u));
        dsp_put(s + 0x24u, v);
        v = (float)((double)dsp_f(s + 0x28u) * complement + (double)v * lp);
        dsp_put(s + 0x28u, v);
        if (0.0 != dsp_f(s + 0x40u)) {
            float t = (float)((double)dsp_f(s + 0x2cu) * v + dsp_f(s + 0x44u));
            double q = (double)dsp_f(s + 0x30u) * v + dsp_f(s + 0x48u);
            q += (double)dsp_f(s + 0x38u) * t;
            dsp_put(s + 0x44u, (float)q);
            dsp_put(s + 0x48u, (float)((double)v * dsp_f(s + 0x34u) + (double)dsp_f(s + 0x3cu) * t));
            v = t;
        }
        dsp_put(delay + dsp_dec(s + 0x4c4u, main_mask) * 4u, v);
        uint32_t idx = dsp_dec(s + 0x4c8u, main_mask);
        float gain = dsp_ramp(s, 0x2a8, 0x2ac, 0x2b0, i, remain, inv);
        v = (float)((double)dsp_f(delay + idx * 4u) * gain);
        if (MEM8(s + 0x4b0u)) {
            idx = dsp_dec(s + 0x4ecu, main_mask);
            float old = (float)((double)dsp_f(delay + idx * 4u) * gain);
            v = (float)(((double)old * remain + (double)i * v) * inv);
        }
        for (unsigned j = 0; j < 2; ++j) {
            uint32_t a = s + 0x594u + j * 4u;
            uint32_t m = MEM32(a), buf = MEM32(a - 0x20u);
            uint32_t wr = dsp_dec(a + 8u, m), rd = dsp_dec(a + 0x10u, m);
            float t = (float)((double)dsp_f(buf + rd * 4u) - (double)dsp_f(s + 0x2ccu) * v);
            dsp_put(buf + wr * 4u, (float)((double)dsp_f(s + 0x2ccu) * t + v));
            v = t;
        }
        float taps[8]; taps[0] = v;
        dsp_put(early + dsp_dec(s + 0x554u, early_mask) * 4u, v);
        for (unsigned j = 1; j < 8; ++j)
            taps[j] = dsp_f(early + dsp_dec(s + 0x554u + j * 4u, early_mask) * 4u);
        for (unsigned j = 0; j < MEM32(s + 0x2d0u); ++j) {
            unsigned b = j * 4u;
            idx = dsp_dec(s + 0x4ccu + b, main_mask);
            v = dsp_f(delay + idx * 4u);
            if (MEM8(s + 0x4b1u + j)) {
                idx = dsp_dec(s + 0x4f0u + b, main_mask);
                v = (float)(((double)dsp_f(delay + idx * 4u) * remain + (double)i * v) * inv);
            }
            gain = dsp_ramp(s, 0x298, 0x29c, 0x2a0, i, remain, inv);
            v = (float)((double)gain * v);
            unsigned m = MEM32(s + 0x39cu + b);
            uint32_t buf = MEM32(s + 0x2d4u + b);
            idx = dsp_dec(s + 0x3dcu + b, m);
            double q;
            if (MEM8(s + 0x394u + j)) {
                float current = (float)((double)dsp_f(buf + idx * 4u) * dsp_f(s + 0x21cu + b));
                idx = dsp_dec(s + 0x3fcu + b, m);
                float old = (float)((double)dsp_f(buf + idx * 4u) * dsp_f(s + 0x25cu + b));
                q = ((double)current * i + (double)old * remain) * inv;
            } else q = (double)dsp_f(buf + idx * 4u) * dsp_f(s + 0x21cu + b);
            v = (float)(q + v);
            v = (float)((double)wet * v);
            if (MEM8(s + 0x6cu + j)) {
                float d = (float)(((double)dsp_f(s + 0xb4u + b) * remain + (double)dsp_f(s + 0x74u + b) * i) * inv);
                float dc = (float)(1.0 - (double)d);
                v = (float)((double)dc * dsp_f(history + b) + (double)d * v);
            } else v = (float)((double)dsp_f(s + 0x74u + b) * v + (double)dsp_f(s + 0x94u + b) * dsp_f(history + b));
            dsp_put(history + b, v);
            dsp_dec(s + 0x3bcu + b, m);
        }
        /* Three butterfly stages, preserving the store after every sum. */
        for (unsigned j = 0; j < 8; j += 2) {
            float a = dsp_f(history + j * 4u), b = dsp_f(history + (j + 1u) * 4u);
            dsp_put(butterfly + j * 4u, (float)((double)b * spread + a));
            dsp_put(butterfly + (j + 1u) * 4u, (float)((double)b - (double)a * spread));
        }
        for (unsigned j = 0; j < 8; ++j) {
            unsigned a = j & ~2u, b = a + 2u;
            double q = j & 2u ? (double)dsp_f(butterfly + b * 4u) - (double)dsp_f(butterfly + a * 4u) * spread :
                                (double)dsp_f(butterfly + b * 4u) * spread + dsp_f(butterfly + a * 4u);
            dsp_put(butterfly + (8u + j) * 4u, (float)q);
        }
        for (unsigned j = 0; j < 8; ++j) {
            unsigned a = 8u + (j & 3u), b = a + 4u;
            double q = j & 4u ? (double)dsp_f(butterfly + b * 4u) - (double)dsp_f(butterfly + a * 4u) * spread :
                                (double)dsp_f(butterfly + b * 4u) * spread + dsp_f(butterfly + a * 4u);
            dsp_put(butterfly + (16u + j) * 4u, (float)q);
        }
        for (unsigned j = 0; j < 8; ++j) {
            uint32_t buf = MEM32(s + 0x2d4u + j * 4u), wr = MEM32(s + 0x3bcu + j * 4u);
            dsp_put(buf + wr * 4u, dsp_f(butterfly + (16u + ((j + 1u) & 7u)) * 4u));
        }
        for (unsigned c = 0; c < ch; ++c) {
            uint32_t at = (i * ch + c) * 4u;
            if (!(mask & (1u << c))) { dsp_put(out + at, dsp_f(in + at)); continue; }
            float late_sum = 0.0f, early_sum = 0.0f;
            for (unsigned j = 0; j < 8u / ch; ++j) {
                unsigned t = c + j * ch, b = t * 4u;
                idx = dsp_dec(s + 0x41cu + b, MEM32(s + 0x39cu + b));
                uint32_t buf = MEM32(s + 0x2d4u + b);
                late_sum = (float)((double)dsp_f(buf + idx * 4u) + late_sum);
                early_sum = (float)((double)early_sum + taps[t]);
            }
            double result = dry != 0.0f ? (double)dsp_f(in + at) * dry + early_sum : early_sum;
            dsp_put(out + at, (float)(result + late_sum));
        }
    }
}

/* 10FED2C8: FMOD's mpg123-derived Layer III III_dequantize_sample(fr=ECX,
 * xr, scf, gr_info, sfreq, part2bits), ret 0x14. Huffman-decodes one
 * granule/channel into xr[576] and dequantizes ispow[x]*gain. Integer bit
 * reader; every float is (float)((double)ispow * (double)gain), exact in
 * double, so its single rounding equals the lift under any control word.
 * The lift keeps x87 in locals (bounded) or pushes/pops two balanced slots
 * (raw); its FLDZ clears C1 in status and tagged comparator on every path
 * except the early region1>region2 exit. Native runs on locals
 * and a private xr copy, then commits. Any xr write outside [xr, xr+0x900),
 * map/table walk leaving the PE image, max[lwin] with lwin > 3, or read that
 * could observe the lift's own writes (xr, bit-reader cells, its stack
 * frame) abandons the attempt before any guest mutation. */
#define MP3_IMG_LO 0x10900000u
#define MP3_IMG_HI 0x11D5F000u
#define MP3_ISPOW 0x11A67B88u
typedef struct {
    uint32_t esp, fr, R, xr, scf, gr, sfreq, p2bits;
    uint32_t wp, bi, eax, k, a, b, cf, grv[5], grmask, dirty, fp;
    uint32_t buf[0x240];
} mp3_job;
static int mp3_img(uint32_t a, uint32_t n) { return a >= MP3_IMG_LO && (uint64_t)a + n <= MP3_IMG_HI; }
/* 1 when [a,a+n) could observe a write of the lifted body. */
static int mp3_hit(const mp3_job *j, uint32_t a, uint32_t n)
{
    return !dsp_apart(a, n, j->xr, 0x900u) || !dsp_apart(a, n, j->R + 0x48b4u, 8u) ||
           !dsp_apart(a, n, j->esp - 0x100u, 0x118u);
}
static inline uint32_t mp3_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline uint32_t mp3_mul(uint32_t idx, uint32_t mask, float v)
{
    double s = (double)dsp_f(MP3_ISPOW + idx * 4u);
    if ((int32_t)mask < 0) s = -s;
    return mp3_bits((float)(s * (double)v));
}
#define MP3_REFILL() do { if ((int32_t)num < 24) { \
        p2r += (uint32_t)-8 - (((23u - num) >> 3) << 3); \
        do { mask |= (uint32_t)MEM8(wp) << ((24u - num) & 31u); ++wp; num += 8u; } while ((int32_t)num < 24); \
    } } while (0)
#define MP3_WALK(tp, y) do { for (;;) { y = (int32_t)(int16_t)MEM16(tp); if (y >= 0) break; \
        tp += 2u; if ((int32_t)mask < 0) tp += (uint32_t)(-y) * 2u; --num; mask <<= 1; } } while (0)
#define MP3_PUT(u) do { uint32_t o_ = xrpnt - j->xr; if (o_ >= 0x900u) return DSP_RANGE; \
        j->buf[o_ >> 2] = (u); } while (0)
/* Escape: value = 15 + linbits field; the sign bit is consumed with it. */
#define MP3_ESC(e) do { MP3_REFILL(); e = (mask >> ((32u - lin) & 31u)) + 15u; \
        num += (uint32_t)-1 - lin; mask <<= lin & 31u; \
        if (!mp3_img(MP3_ISPOW + e * 4u, 4u)) return DSP_RANGE; } while (0)
#define MP3_GAIN(addr) do { uint32_t g_ = (addr); if (mp3_hit(j, g_, 4u)) return DSP_RANGE; \
        v = (float)(double)dsp_f(g_); } while (0)
#define MP3_SCF(out) do { if (mp3_hit(j, scf, 4u)) return DSP_RANGE; out = MEM32(scf); scf += 4u; } while (0)

static unsigned mp3_run(mp3_job *j)
{
    const uint32_t gr = j->gr, xr = j->xr, sf = j->sfreq;
    const uint32_t shift = (MEM32(gr + 0x50u) + 1u) & 31u;
    uint32_t wp = MEM32(j->R + 0x48b8u), bi = MEM32(j->R + 0x48b4u);
    uint32_t num = (0u - bi) & 7u, mask = 0, lo = wp, hi = wp;
    if (num) { /* getbits(num), 10FEA914 */
        uint32_t r = (uint32_t)MEM8(wp) << 16 | (uint32_t)MEM8(wp + 1u) << 8 | MEM8(wp + 2u);
        r <<= bi & 31u; hi = wp + 3u;
        bi += num; wp += (uint32_t)((int32_t)bi >> 3); bi &= 7u;
        mask = ((r & 0xffffffu) >> ((24u - num) & 31u)) << ((32u - num) & 31u);
    }
    uint32_t p2r = MEM32(gr + 4u) - j->p2bits - num, xrpnt = xr, scf = j->scf;
    uint32_t bv = MEM32(gr + 8u), r1 = MEM32(gr + 0x44u), r2 = MEM32(gr + 0x48u);
    j->dirty = 0; j->grmask = 0; j->fp = 0;
    if ((int32_t)r1 > (int32_t)r2) { /* 10FED31D, before FLDZ */
        j->eax = 0x13u; j->k = FK_CMP; j->a = r1; j->b = r2; j->cf = r1 < r2;
        goto bits;
    }
    uint32_t l[3], l3 = (uint32_t)((int32_t)(0x120u - bv) >> 1);
    if ((int32_t)bv <= (int32_t)r1) { l[0] = bv; l[1] = 0; l[2] = 0; }
    else if ((int32_t)bv <= (int32_t)r2) { l[0] = r1; l[1] = bv - r1; l[2] = 0; }
    else { l[0] = r1; l[1] = r2 - r1; l[2] = bv - r2; }
    for (unsigned i = 0; i < 3; ++i) if ((int32_t)l[i] < 0) l[i] = 0;
    uint32_t mc = 0, cb = 0, m, idx, tp, lin, e;
    int32_t y, x;
    float v = 0.0f;
    j->dirty = 1; j->fp = 1;
    if (MEM32(gr + 0x10u) == 2u) {
        /* Short/mixed: map entries {count, offset, window, band}. */
        uint32_t lwin = 3, step = 0, me;
        int32_t mx[4];
        memcpy(j->buf, GPTR(xr), 0x900u);
        if (MEM32(gr + 0x14u)) {
            mx[3] = -1; mx[0] = mx[1] = mx[2] = 2;
            m = MEM32(0x11A66318u + sf * 12u); me = MEM32(0x11A71E00u + sf * 12u);
        } else {
            mx[0] = mx[1] = mx[2] = mx[3] = -1;
            m = MEM32(0x11A6631Cu + sf * 12u); me = MEM32(0x11A71E04u + sf * 12u);
        }
#define MP3_SFETCH() do { if (!mp3_img(m, 16u)) return DSP_RANGE; \
        mc = MEM32(m); xrpnt = xr + MEM32(m + 4u) * 4u; lwin = MEM32(m + 8u); cb = MEM32(m + 12u); m += 16u; \
        if (lwin > 3u) return DSP_RANGE; \
        MP3_SCF(idx); idx <<= shift; \
        if (lwin == 3u) { step = 1; MP3_GAIN(MEM32(gr + 0x64u) + idx * 4u); } \
        else { step = 3; MP3_GAIN(MEM32(gr + lwin * 4u + 0x58u) + idx * 4u); } } while (0)
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t lp = l[i], h = 0x116E5358u + MEM32(gr + 0x18u + i * 4u) * 8u;
            if (!lp) continue;
            if (!mp3_img(h, 8u) || !mp3_img(MEM32(h + 4u), 2u)) return DSP_RANGE;
            lin = MEM32(h);
            do {
                if (!mc) MP3_SFETCH();
                tp = MEM32(h + 4u);
                MP3_REFILL();
                MP3_WALK(tp, y);
                x = y >> 4; y &= 15;
                if (x == 15 && lin) {
                    mx[lwin] = (int32_t)cb; MP3_ESC(e);
                    MP3_PUT(mp3_mul(e, mask, v)); mask <<= 1;
                } else if (x) {
                    mx[lwin] = (int32_t)cb; MP3_PUT(mp3_mul((uint32_t)x, mask, v)); --num; mask <<= 1;
                } else MP3_PUT(0u);
                xrpnt += step * 4u;
                if (y == 15 && lin) {
                    mx[lwin] = (int32_t)cb; MP3_ESC(e);
                    MP3_PUT(mp3_mul(e, mask, v)); mask <<= 1;
                } else if (y) {
                    mx[lwin] = (int32_t)cb; MP3_PUT(mp3_mul((uint32_t)y, mask, v)); --num; mask <<= 1;
                } else MP3_PUT(0u);
                xrpnt += step * 4u;
                --mc;
            } while (--lp);
        }
        if (l3 && (int32_t)(p2r + num) > 0) {
            uint32_t hc = 0x116E545Cu + MEM32(gr + 0x54u) * 8u;
            if (!mp3_img(hc, 4u) || !mp3_img(MEM32(hc), 2u)) return DSP_RANGE;
            do {
                if (xrpnt >= xr + 0x914u) { /* 10FED83A */
                    j->eax = 0x13u; j->k = FK_CMP; j->a = xrpnt; j->b = xr + 0x914u; j->cf = 0;
                    goto bits;
                }
                tp = MEM32(hc);
                MP3_REFILL();
                MP3_WALK(tp, y);
                int32_t rem = (int32_t)(num + p2r);
                if (rem <= 0) { num = 0u - p2r; break; }
                for (unsigned i = 0; i < 4; ++i) {
                    if (!(i & 1u)) { if (!mc) MP3_SFETCH(); --mc; }
                    if (y & (8 >> i)) {
                        mx[lwin] = (int32_t)cb;
                        if (rem <= 0) break;
                        MP3_PUT(mp3_bits((int32_t)mask < 0 ? (float)-(double)v : v));
                        --num; --rem; mask <<= 1;
                    } else MP3_PUT(0u);
                    xrpnt += step * 4u;
                }
            } while (--l3 && (int32_t)(p2r + num) > 0);
        }
#undef MP3_SFETCH
        if ((int32_t)lwin < 3) for (;;) { /* zero the remaining short-window lines */
            for (; (int32_t)mc > 0; --mc) { MP3_PUT(0u); xrpnt += 12u; MP3_PUT(0u); xrpnt += 12u; }
            if (m >= me) break;
            if (!mp3_img(m, 12u)) return DSP_RANGE;
            mc = MEM32(m); xrpnt = xr + MEM32(m + 4u) * 4u;
            if (!MEM32(m + 8u)) break;
            m += 16u;
        }
        for (unsigned i = 0; i < 4; ++i) j->grv[i] = (uint32_t)mx[i] + 1u;
        int32_t all = mx[0] > mx[1] ? mx[0] : mx[1];
        all = all > mx[2] ? all : mx[2];
        uint32_t limit = (uint32_t)all + 1u ? 0x11A6FBE8u + (sf * 14u + (uint32_t)all + 1u) * 4u
                                 : 0x11A6638Cu + (sf * 23u + (uint32_t)mx[3]) * 4u;
        if (!mp3_img(limit, 4u)) return DSP_RANGE;
        j->grv[4] = MEM32(limit); j->grmask = 0x1fu;
    } else {
        /* Long: map entries {count, band}; band 21 has zero gain. */
        uint32_t pretab = MEM32(gr + 0x4cu) ? 0x116E5468u : 0x11A734A0u;
        int32_t mxl = -1;
        m = MEM32(0x11A66320u + sf * 12u);
#define MP3_LFETCH() do { if (!mp3_img(m, 8u)) return DSP_RANGE; \
        mc = MEM32(m); cb = MEM32(m + 4u); m += 8u; \
        if (cb == 21u) v = 0.0f; else { \
            if (!mp3_img(pretab, 4u)) return DSP_RANGE; \
            MP3_SCF(idx); idx = (idx + MEM32(pretab)) << shift; pretab += 4u; \
            MP3_GAIN(MEM32(gr + 0x64u) + idx * 4u); } } while (0)
        for (unsigned i = 0; i < 3; ++i) {
            uint32_t lp = l[i], h = 0x116E5358u + MEM32(gr + 0x18u + i * 4u) * 8u;
            if (!lp) continue;
            if (!mp3_img(h, 8u) || !mp3_img(MEM32(h + 4u), 2u)) return DSP_RANGE;
            lin = MEM32(h);
            do {
                if (!mc) MP3_LFETCH();
                tp = MEM32(h + 4u);
                MP3_REFILL();
                MP3_WALK(tp, y);
                x = y >> 4; y &= 15;
                if (x == 15 && lin) {
                    mxl = (int32_t)cb; MP3_ESC(e);
                    MP3_PUT(mp3_mul(e, mask, v)); mask <<= 1;
                } else if (x) {
                    mxl = (int32_t)cb; MP3_PUT(mp3_mul((uint32_t)x, mask, v)); --num; mask <<= 1;
                } else MP3_PUT(0u);
                xrpnt += 4u;
                if (y == 15 && lin) {
                    mxl = (int32_t)cb; MP3_ESC(e);
                    MP3_PUT(mp3_mul(e, mask, v)); mask <<= 1;
                } else if (y) {
                    mxl = (int32_t)cb; MP3_PUT(mp3_mul((uint32_t)y, mask, v)); --num; mask <<= 1;
                } else MP3_PUT(0u);
                xrpnt += 4u;
                --mc;
            } while (--lp);
        }
        if (l3 && (int32_t)(p2r + num) > 0) {
            uint32_t hc = 0x116E545Cu + MEM32(gr + 0x54u) * 8u;
            if (!mp3_img(hc, 4u) || !mp3_img(MEM32(hc), 2u)) return DSP_RANGE;
            do {
                tp = MEM32(hc);
                MP3_REFILL();
                MP3_WALK(tp, y);
                int32_t rem = (int32_t)(num + p2r);
                if (rem <= 0) { num = 0u - p2r; break; }
                for (unsigned i = 0; i < 4; ++i) {
                    if (!(i & 1u)) { if (!mc) MP3_LFETCH(); --mc; }
                    if (y & (8 >> i)) {
                        mxl = (int32_t)cb;
                        if (rem <= 0) break;
                        MP3_PUT(mp3_bits((int32_t)mask < 0 ? (float)-(double)v : v));
                        --num; --rem; mask <<= 1;
                    } else MP3_PUT(0u);
                    xrpnt += 4u;
                }
            } while (--l3 && (int32_t)(p2r + num) > 0);
        }
#undef MP3_LFETCH
        uint32_t limit = 0x11A66388u + (sf * 23u + (uint32_t)mxl + 1u) * 4u;
        if (!mp3_img(limit, 4u)) return DSP_RANGE;
        j->grv[3] = (uint32_t)mxl + 1u; j->grv[4] = MEM32(limit); j->grmask = 0x18u;
    }
    /* 10FEDD2D: backbits(num), zero the tail, skip part2 stuffing. */
    if (wp < lo) return DSP_RANGE;
    hi = hi > wp ? hi : wp;
    bi -= num; wp += (uint32_t)((int32_t)bi >> 3); bi &= 7u;
    p2r += num;
    if (xrpnt < xr + 0x900u) {
        if (xrpnt < xr) return DSP_RANGE;
        memset(j->buf + ((xrpnt - xr) >> 2), 0, xr + 0x900u - xrpnt);
    }
    if ((int32_t)p2r > 16) {
        uint32_t n = ((p2r - 17u) >> 4) + 1u;
        p2r -= n * 16u;
        do { bi += 16u; wp += (uint32_t)((int32_t)bi >> 3); bi &= 7u; } while (--n);
    }
    if ((int32_t)p2r < 0) { j->eax = 0x13u; j->k = FK_CMP; j->a = p2r; j->b = 0; j->cf = 0; }
    else {
        if (p2r) { bi += p2r; wp += (uint32_t)((int32_t)bi >> 3); bi &= 7u; }
        j->eax = 0; j->k = FK_TEST; j->a = 0; j->b = 0; j->cf = 0;
    }
    j->wp = wp; j->bi = bi;
    return mp3_hit(j, lo, hi - lo) ? DSP_RANGE : DSP_OK;
bits:
    /* Error exits keep the bits consumed so far; no backbits or tail. */
    hi = hi > wp ? hi : wp;
    j->wp = wp; j->bi = bi;
    return wp < lo || mp3_hit(j, lo, hi - lo) ? DSP_RANGE : DSP_OK;
}
#undef MP3_REFILL
#undef MP3_WALK
#undef MP3_PUT
#undef MP3_ESC
#undef MP3_GAIN
#undef MP3_SCF

static void mp3_commit(const mp3_job *j)
{
    if (j->dirty) memcpy(GPTR(j->xr), j->buf, 0x900u);
    for (unsigned i = 0; i < 5; ++i)
        if (j->grmask & (1u << i)) MEM32(j->gr + 0x30u + i * 4u) = j->grv[i];
    MEM32(j->R + 0x48b4u) = j->bi; MEM32(j->R + 0x48b8u) = j->wp;
}

static int dsp_mp3_leaf(void)
{
    enum { ID = 3 };
    mp3_job j;
    j.esp = g_esp;
    if (j.esp < 0x1000u || j.esp > UINT32_MAX - 0x100u) return dsp_reject(ID, DSP_STACK);
    j.fr = g_ecx; j.xr = ARG(0); j.scf = ARG(1); j.gr = ARG(2); j.sfreq = ARG(3); j.p2bits = ARG(4);
    if (j.sfreq >= 9u || ((j.xr | j.scf | j.gr) & 3u) || j.xr > UINT32_MAX - 0x900u ||
        j.gr > UINT32_MAX - 0x68u || j.fr > UINT32_MAX - 0x108u) return dsp_reject(ID, DSP_ARGS);
    if (fmod_mode == 2 && !void_vm_readable(j.fr + 0x104u, 4u)) return dsp_reject(ID, DSP_RANGE);
    j.R = MEM32(j.fr + 0x104u);
    const uint32_t img = MP3_IMG_HI - MP3_IMG_LO, frame = j.esp - 0x100u;
    /* xr, the bit-reader cells and the frame must be disjoint from each other,
     * from the image (static tables) and from gr_info/fr->+104 reads; gr_info
     * results are written after their last reader but before the tail reads fr. */
    if (j.R > UINT32_MAX - 0x48bcu ||
        !dsp_apart(j.xr, 0x900u, j.R + 0x48b4u, 8u) || !dsp_apart(j.xr, 0x900u, frame, 0x118u) ||
        !dsp_apart(j.R + 0x48b4u, 8u, frame, 0x118u) || !dsp_apart(j.xr, 0x900u, MP3_IMG_LO, img) ||
        !dsp_apart(j.R + 0x48b4u, 8u, MP3_IMG_LO, img) || !dsp_apart(frame, 0x118u, MP3_IMG_LO, img) ||
        mp3_hit(&j, j.gr, 0x68u) || mp3_hit(&j, j.fr + 0x104u, 4u) ||
        !dsp_apart(j.gr + 0x30u, 0x14u, j.fr + 0x104u, 4u)) return dsp_reject(ID, DSP_RANGE);
    if (fmod_mode == 2 && (!void_vm_writable(j.xr, 0x900u) || !void_vm_writable(j.R + 0x48b4u, 8u) ||
                           !void_vm_writable(j.gr, 0x68u))) return dsp_reject(ID, DSP_RANGE);
    if (MEM32(j.R + 0x48b4u) > 7u || MEM32(j.gr + 8u) > 288u) return dsp_reject(ID, DSP_PARAMS);
    /* Raw-lift parity: two physical slots, no window recentring. */
    if (!dsp_x87_slots(2)) return dsp_reject(ID, DSP_X87);
    unsigned why = mp3_run(&j);
    if (why) return dsp_reject(ID, why);
    if (fmod_mode != 2) {
        mp3_commit(&j);
        if (j.fp) lift32_clear_c1();
        g_eax = j.eax; g_flag_k = j.k; g_flag_a = j.a; g_flag_b = j.b; g_flag_cf = j.cf;
        g_esp += 24u;
        return 1;
    }
    /* Mode 2: commit native, capture, restore, run the authoritative lift, compare. */
    const uint32_t at[3] = { j.xr, j.R + 0x48b4u, j.gr }, len[3] = { 0x900u, 8u, 0x68u };
    uint8_t *saved = malloc(0x970u), *expected = malloc(0x970u);
    if (!saved || !expected) { free(saved); free(expected); return dsp_reject(ID, DSP_ALLOC); }
    for (unsigned r = 0, k = 0; r < 3; k += len[r++]) memcpy(saved + k, GPTR(at[r]), len[r]);
    mp3_commit(&j);
    for (unsigned r = 0, k = 0; r < 3; k += len[r++]) {
        memcpy(expected + k, GPTR(at[r]), len[r]); memcpy(GPTR(at[r]), saved + k, len[r]);
    }
    uint32_t sp = g_esp, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, mx = g_mxcsr;
    uint16_t cw = g_fpu_cw, sw = g_fpu_sw, tags = g_fpu_tw;
    int fp_sp = g_fp_sp, fp_top = g_fp_top, cmp = void_fpu_cmp;
    unsigned bias = g_fpu_top_bias;
    if (j.fp) { sw &= ~0x200u; if (cmp >= 0x10000) cmp &= ~0x200; }
    dsp_diag diag; dsp_diag_before(&diag);
    fmod_inner = 1; sub_10FED2C8(); fmod_inner = 0;
    int bad = g_esp != sp + 24u || g_ebx != ebx || g_esi != esi || g_edi != edi || g_ebp != ebp || g_mxcsr != mx ||
              g_fpu_cw != cw || g_fpu_sw != sw || !dsp_x87_same(&diag) || void_fpu_cmp != cmp || g_eax != j.eax ||
              g_flag_k != j.k || g_flag_a != j.a || g_flag_b != j.b || g_flag_cf != j.cf;
    if (bad && fmod_bad[ID] < 16u) {
        dsp_diag_context(ID, &diag);
        DSP_EXIT_FIELDS(ID, sp + 24u, ebx, esi, edi, ebp, mx, cw, sw, tags, fp_sp, fp_top, bias, cmp,
                        j.eax, j.k, j.a, j.b, j.cf);
    }
    unsigned mem_bad = 0;
    for (unsigned r = 0, k = 0; r < 3; k += len[r++])
        for (uint32_t i = 0; i < len[r]; i += 4u) {
            uint32_t want, got = MEM32(at[r] + i);
            memcpy(&want, expected + k + i, 4);
            /* Only xr float cells may differ in NaN payload/sign. */
            int both_nan = !r && (want & 0x7fffffffu) > 0x7f800000u && (got & 0x7fffffffu) > 0x7f800000u;
            if (got != want && !both_nan) {
                if (mem_bad++ < 8u && fmod_bad[ID] < 16u)
                    void_log("[native-ports] FMOD 10FED2C8 mismatch at=%08X lifted=%08X native=%08X", at[r] + i, got, want);
                bad = 1;
            }
        }
    if (mem_bad > 8u && fmod_bad[ID] < 16u)
        void_log("[native-ports] FMOD 10FED2C8 memory differences=%u (first 8 shown)", mem_bad);
    ++fmod_calls[ID]; fmod_bad[ID] += bad;
    if (fmod_calls[ID] == 1u || (bad && fmod_bad[ID] <= 16u) || !(fmod_calls[ID] & 4095u))
        dsp_log_counts(ID, DSP_OK);
    free(saved); free(expected);
    return 1;
}

static __attribute__((cold, noinline)) void dsp_load_mode(void)
{
    const char *e = getenv("BIOSHOCK_FMOD_NATIVE");
    fmod_mode = e && *e ? atoi(e) : 1;
    if (fmod_mode != 1 && fmod_mode != 2) fmod_mode = 0;
    void_log("[native-ports] FMOD BIOSHOCK_FMOD_NATIVE=%d", fmod_mode);
    /* Explicit zero rows distinguish a leaf never called from a rejected one. */
    if (fmod_mode == 2) {
        if (void_fmod_yield_diag_enable) void_fmod_yield_diag_enable();
        for (unsigned id = 0; id < 4; ++id) dsp_log_counts(id, DSP_OK);
    }
}

int void_bs2_fmod_leaf(uint32_t va)
{
    if (__builtin_expect(fmod_mode < 0, 0)) dsp_load_mode();
    if (!fmod_mode || fmod_inner) return 0;
    if (va == fmod_va[3]) return dsp_mp3_leaf();
    unsigned id;
    if (va == fmod_va[0]) id = 0;
    else if (va == fmod_va[1]) id = 1;
    else if (va == fmod_va[2]) id = 2;
    else return 0;
    if (g_esp < 256u || g_esp > UINT32_MAX - 256u) return dsp_reject(id, DSP_STACK);
    /* Native doubles require the normal 53/64-bit, round-to-nearest contract.
     * The lifted bodies also use host arithmetic; unusual control stays lifted. */
    if ((g_fpu_cw & 0xf00u) != 0x200u && (g_fpu_cw & 0xf00u) != 0x300u) return dsp_reject(id, DSP_CONTROL);
    dsp_plan p = {0};
    uint32_t s = g_ecx, in, out, n, ch, pop;
    float dry = 0.0f; unsigned mask = 0;
    int want_fpu_cmp = void_fpu_cmp;
    uint32_t want_eax = g_eax, want_k = FK_CMP, want_a = 0, want_b = 0, want_cf = 0;
    void_fn lifted;
    if (va == 0x10FA6F7Cu) {
        pop = 24u; lifted = sub_10FA6F7C;
        in = ARG(0); out = ARG(1); n = ARG(2); ch = ARG(3);
        if (!ch || ch > 16u || n > 65536u || !in) return dsp_reject(id, DSP_ARGS);
        if (!dsp_range_add(&p, s, 0x254u, 1)) return dsp_reject(id, DSP_RANGE);
        /* Includes bypass/cutoff-zero and coefficient updates in fallback. */
        if (dsp_f(s + 0x134) != dsp_f(s + 0x138) || dsp_f(s + 0x12c) != dsp_f(s + 0x130) ||
            !isfinite(dsp_f(s + 0x12c)) ||
            dsp_f(s + 0x12c) < dsp_f(0x11481f80u) ||
            dsp_f(s + 0x12c) == dsp_f(0x1154a630u) ||
            !(MEM16(s + 0x24) & ((1u << ch) - 1u)) ||
            !isfinite(dsp_f(s + 0x23c)) || dsp_f(s + 0x23c) == 0.0f) return dsp_reject(id, DSP_PARAMS);
        if (!dsp_io(&p, in, out, (uint64_t)n * ch * 4u) ||
            !dsp_range_add(&p, 0x116e0b88u, 4u, 1)) return dsp_reject(id, DSP_RANGE);
        want_fpu_cmp = FPU_CMP((double)dsp_f(0x1154a630u), (double)dsp_f(s + 0x12c));
        want_eax = 0; want_k = FK_TEST;
    } else if (va == 0x10FE896Du) {
        pop = 20u; lifted = sub_10FE896D;
        n = ARG(0); ch = ARG(1); in = ARG(2);
        if (!ch || ch > 16u || n > 65536u) return dsp_reject(id, DSP_ARGS);
        if (!dsp_range_add(&p, s, 8u, 0)) return dsp_reject(id, DSP_RANGE);
        out = MEM32(s + 4u);
        if (!dsp_range_add(&p, in, (uint64_t)n * ch * 4u, 0) ||
            !dsp_range_add(&p, out, (uint64_t)n * 4u, 1)) return dsp_reject(id, DSP_RANGE);
        if (ch == 1) {
            /* memcpy returns its destination; ADD ESP,12 follows its ret. */
            want_eax = out; want_k = FK_ADD; want_a = g_esp - 16u; want_b = 12u;
        } else if (ch == 6 || ch == 8) {
            if (n < 4u) {
                want_k = FK_EFLAGS; want_cf = (n >> 1u) & 1u;
                want_a = recomp_flags_pack(n >> 2u, want_cf, 0, 0);
            } else {
                uint32_t count = n & ~3u;
                want_eax = in + 8u + count * ch * 4u;
                want_k = FK_DEC; want_a = want_b = 1u;
                want_cf = (uint64_t)out + (uint64_t)count * 4u >= 0x100000000ull;
            }
        } else {
            want_a = want_b = n;
            if (n) want_eax = ch * 4u;
        }
    } else if (va == 0x10FE8EAAu) {
        pop = 32u; lifted = sub_10FE8EAA;
        in = ARG(0); out = ARG(1); ch = ARG(2); n = ARG(3);
        dry = dsp_f(g_esp + 24u); mask = ARG(6) & 0xffffu;
        if (!ch || ch > 8u || !n || n > 65536u) return dsp_reject(id, DSP_ARGS);
        if (!dsp_range_add(&p, s, 0x5acu, 1)) return dsp_reject(id, DSP_RANGE);
        if ((int32_t)MEM32(s + 0x2d0) < 0 || MEM32(s + 0x2d0) > 8u) return dsp_reject(id, DSP_PARAMS);
        if (!dsp_io(&p, in, out, (uint64_t)n * ch * 4u) ||
            !dsp_range_add(&p, MEM32(s + 4u), n * 4u, 1)) return dsp_reject(id, DSP_RANGE);
        if (!dsp_reverb_scratch(&p, s, MEM32(s + 0x1f4u), 32u, 0x1a3u) ||
            !dsp_reverb_scratch(&p, s, MEM32(s + 0x1f8u), 96u, 0x103u)) return dsp_reject(id, DSP_SCRATCH);
        if (!dsp_ring(&p, MEM32(s + 0x43cu), MEM32(s + 0x4c0u)) ||
            !dsp_ring(&p, MEM32(s + 0x510u), MEM32(s + 0x550u))) return dsp_reject(id, DSP_RINGS);
        for (unsigned j = 0; j < 2; ++j)
            if (!dsp_ring(&p, MEM32(s + 0x574u + j * 4u), MEM32(s + 0x594u + j * 4u))) return dsp_reject(id, DSP_RINGS);
        for (unsigned j = 0; j < 8; ++j)
            if (MEM32(s + 0x3bcu + j * 4u) > MEM32(s + 0x39cu + j * 4u) ||
                !dsp_ring(&p, MEM32(s + 0x2d4u + j * 4u), MEM32(s + 0x39cu + j * 4u))) return dsp_reject(id, DSP_RINGS);
        want_fpu_cmp = FPU_CMP(0.0, (mask & ((1u << ch) - 1u)) ? (double)dry : (double)dsp_f(s + 0x40u));
        want_eax = n; want_a = want_b = n;
    } else return 0;

    unsigned slots = id == 0 ? 3u : id == 2 ? 7u :
                     ch != 1 && ((ch == 6 || ch == 8) ? n >= 4u : n != 0u);
    if (!dsp_x87_slots(slots)) return dsp_reject(id, DSP_X87);
    uint16_t incoming_sw = g_fpu_sw;
    int incoming_cmp = void_fpu_cmp;
    uint16_t want_sw = slots ? incoming_sw & ~0x200u : incoming_sw;
    if (id == 1 && slots && want_fpu_cmp >= 0x10000) want_fpu_cmp &= ~0x200;

    uint8_t *saved = NULL, *expected = NULL;
    if (fmod_mode == 2) {
        saved = malloc(p.bytes); expected = malloc(p.bytes);
        if (!saved || !expected) { free(saved); free(expected); return dsp_reject(id, DSP_ALLOC); }
        size_t k = 0;
        for (unsigned j = 0; j < p.count; ++j) if (p.r[j].write) {
            memcpy(saved + k, GPTR(p.r[j].a), p.r[j].n); k += p.r[j].n;
        }
    }
    /* No guest state changes until all rejection/allocation paths are past. */
    if (slots) lift32_clear_c1();
    if (id == 0) dsp_biquad(s, in, out, n, ch);
    else if (id == 1) dsp_downmix(s, in, n, ch);
    else dsp_reverb(s, in, out, ch, n, dry, mask);

    if (fmod_mode == 2) {
        size_t k = 0;
        for (unsigned j = 0; j < p.count; ++j) if (p.r[j].write) {
            memcpy(expected + k, GPTR(p.r[j].a), p.r[j].n);
            memcpy(GPTR(p.r[j].a), saved + k, p.r[j].n); k += p.r[j].n;
        }
        uint32_t sp = g_esp, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, mx = g_mxcsr;
        uint16_t cw = g_fpu_cw;
        int fp_sp = g_fp_sp, fp_top = g_fp_top;
        uint16_t tags = g_fpu_tw; unsigned bias = g_fpu_top_bias;
        g_fpu_sw = incoming_sw; void_fpu_cmp = incoming_cmp;
        dsp_diag diag; dsp_diag_before(&diag);
        fmod_inner = 1; lifted(); fmod_inner = 0;
        int bad = g_esp != sp + pop || g_ebx != ebx || g_esi != esi || g_edi != edi || g_ebp != ebp || g_mxcsr != mx ||
                  g_fpu_cw != cw || !dsp_x87_same(&diag) ||
                  void_fpu_cmp != want_fpu_cmp || g_fpu_sw != want_sw || g_eax != want_eax ||
                  g_flag_k != want_k || g_flag_a != want_a || g_flag_b != want_b || g_flag_cf != want_cf;
        if (bad && fmod_bad[id] < 16u) {
            dsp_diag_context(id, &diag);
            DSP_EXIT_FIELDS(id, sp + pop, ebx, esi, edi, ebp, mx, cw, want_sw, tags, fp_sp, fp_top, bias,
                            want_fpu_cmp, want_eax, want_k, want_a, want_b, want_cf);
        }
        unsigned mem_bad = 0;
        k = 0;
        for (unsigned j = 0; j < p.count; ++j) if (p.r[j].write) {
            for (uint32_t i = 0; i < p.r[j].n; i += 4u) {
                uint32_t want; memcpy(&want, expected + k + i, 4);
                uint32_t got = MEM32(p.r[j].a + i);
                /* As in the skin/Freeverb ports, ignore only NaN payload/sign. */
                int both_nan = dsp_float_word(id, s, p.r[j].a + i) &&
                               (want & 0x7fffffffu) > 0x7f800000u && (got & 0x7fffffffu) > 0x7f800000u;
                if (got != want && !both_nan) {
                    if (mem_bad++ < 8u && fmod_bad[id] < 16u)
                        void_log("[native-ports] FMOD %08X mismatch at=%08X lifted=%08X native=%08X", va, p.r[j].a + i, got, want);
                    bad = 1;
                }
            }
            k += p.r[j].n;
        }
        if (mem_bad > 8u && fmod_bad[id] < 16u)
            void_log("[native-ports] FMOD %08X memory differences=%u (first 8 shown)", va, mem_bad);
        ++fmod_calls[id]; fmod_bad[id] += bad;
        if (fmod_calls[id] == 1u || (bad && fmod_bad[id] <= 16u) || !(fmod_calls[id] & 4095u))
            dsp_log_counts(id, DSP_OK);
        free(saved); free(expected);
    } else {
        void_fpu_cmp = want_fpu_cmp;
        g_eax = want_eax; g_flag_k = want_k; g_flag_a = want_a; g_flag_b = want_b; g_flag_cf = want_cf;
        g_esp += pop;
    }
    return 1;
}
