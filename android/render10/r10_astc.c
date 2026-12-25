/* BC1-3 and BC5 blocks as ASTC 4x4 blocks, for GPUs without BC textures (Mali, PowerVR).
 *
 * Decoded RGBA8 takes 4 bytes per texel; an ASTC 4x4 block takes one, and the GPU's texture cache and bandwidth see
 * a quarter of the data.  There is no search over encodings: each block kind has one or two ASTC layouts that hold
 * what the BC block says.
 *   BC1, four colours           RGB endpoints with 8 bits, 2-bit weights: weights 21/64 and 43/64 for 1/3 and 2/3.
 *   BC1, three colours, opaque  3-level weights (0, 1/2, 1): exact.
 *   BC1 with transparent texels RGBA endpoints with 7 bits, a second weight plane for alpha.
 *   BC2/3, one alpha value      RGBA endpoints with 8 bits, 2-bit weights: as precise as BC1.
 *   BC2/3, one colour           endpoints of 192 levels, weights with 8 levels carry alpha.
 *   BC2/3, both vary            two weight planes with 4 levels each, endpoints of 48 levels, or one plane with 8
 *                               levels along the block's RGBA line, whichever is nearer.
 * BC5 (normal maps) becomes RG8, two bytes per texel and exact: ASTC would need a view swizzle and five levels per block.
 * Khronos Data Format 1.3, chapter 23, is the layout's source; tests decode with an independent decoder. */
#include "r10.h"
#include <string.h>

typedef struct { uint64_t lo, hi; } astc_block;

/* Puts `n` bits of v at bit `at` (counted from the block's bit 0). */
static inline void put_bits(astc_block *b, unsigned at, unsigned n, uint64_t v)
{
    v &= n < 64 ? (UINT64_C(1) << n) - 1 : ~UINT64_C(0);
    if (at < 64) { b->lo |= v << at; if (at + n > 64) b->hi |= v >> (64 - at); }
    else b->hi |= v << (at - 64);
}

static inline uint64_t reverse64(uint64_t v) { return __builtin_bitreverse64(v); }

static uint8_t trit_code[243];                        /* the T byte of five trits */
static uint8_t q48_of[256], q48_value[48];            /* nearest index of a value with 48 levels; the value of an index */
static uint8_t q192_of[256], q192_value[192];         /* the same with 192 levels */
static int tables_ready;

static void unpack_trits(unsigned T, unsigned t[5])
{
    unsigned C;
    if (((T >> 2) & 7) == 7) { C = ((T >> 5) & 7) << 2 | (T & 3); t[4] = t[3] = 2; }
    else {
        C = T & 31;
        if (((T >> 5) & 3) == 3) { t[4] = 2; t[3] = (T >> 7) & 1; } else { t[4] = (T >> 7) & 1; t[3] = (T >> 5) & 3; }
    }
    if ((C & 3) == 3) { t[2] = 2; t[1] = (C >> 4) & 1; t[0] = ((C >> 3) & 1) << 1 | (((C >> 2) & 1) & ~((C >> 3) & 1) & 1); }
    else if (((C >> 2) & 3) == 3) { t[2] = 2; t[1] = 2; t[0] = C & 3; }
    else { t[2] = (C >> 4) & 1; t[1] = (C >> 2) & 3; t[0] = ((C >> 1) & 1) << 1 | ((C & 1) & ~((C >> 1) & 1) & 1); }
}

static unsigned unquant48(unsigned i)
{
    unsigned a = i & 1 ? 0x1FFu : 0, b = (i >> 1) & 1, c = (i >> 2) & 1, d = (i >> 3) & 1, D = i >> 4;
    unsigned B = d << 8 | c << 7 | b << 6 | d << 2 | c << 1 | b, T = D * 22 + B;
    T ^= a;
    return (a & 0x80) | T >> 2;
}

static unsigned unquant192(unsigned i)
{
    unsigned a = i & 1 ? 0x1FFu : 0, m = (i >> 1) & 31, D = i >> 6;
    unsigned B = m << 4 | m >> 4, T = D * 5 + B;     /* fedcb000f */
    T ^= a;
    return (a & 0x80) | T >> 2;
}

static void nearest(const uint8_t *value, unsigned n, uint8_t of[256])
{
    for (int v = 0; v < 256; ++v) {
        int best = 1 << 20;
        for (unsigned i = 0; i < n; ++i) { int e = value[i] - v; if (e < 0) e = -e; if (e < best) { best = e; of[v] = (uint8_t)i; } }
    }
}

static void make_tables(void)
{
    if (tables_ready) return;
    /* The first code of a combination: leftover groups then keep zeros in the bits that are not stored. */
    for (int T = 255; T >= 0; --T) {
        unsigned t[5];
        unpack_trits((unsigned)T, t);
        if (t[0] < 3 && t[1] < 3 && t[2] < 3 && t[3] < 3 && t[4] < 3) trit_code[t[0] + 3 * t[1] + 9 * t[2] + 27 * t[3] + 81 * t[4]] = (uint8_t)T;
    }
    for (unsigned i = 0; i < 48; ++i) q48_value[i] = (uint8_t)unquant48(i);
    for (unsigned i = 0; i < 192; ++i) q192_value[i] = (uint8_t)unquant192(i);
    nearest(q48_value, 48, q48_of);
    nearest(q192_value, 192, q192_of);
    __atomic_store_n(&tables_ready, 1, __ATOMIC_RELEASE);
}

/* Weight stream of `n` trits (3 levels), n = 16 or 32; returns the bits. */
static unsigned trit_stream(const uint8_t *w, unsigned n, uint64_t *out)
{
    uint64_t s = 0;
    unsigned at = 0, i = 0;
    for (; i + 5 <= n; i += 5, at += 8) s |= (uint64_t)trit_code[w[i] + 3 * w[i + 1] + 9 * w[i + 2] + 27 * w[i + 3] + 81 * w[i + 4]] << at;
    if (n - i == 1) { s |= (uint64_t)(trit_code[w[i]] & 3) << at; at += 2; }
    else if (n - i == 2) { s |= (uint64_t)(trit_code[w[i] + 3 * w[i + 1]] & 15) << at; at += 4; }
    *out = s;
    return at;
}

static inline void expand565(unsigned c, int out[3])
{
    unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    out[0] = (int)(r << 3 | r >> 2); out[1] = (int)(g << 2 | g >> 4); out[2] = (int)(b << 3 | b >> 2);
}

/* 2-bit weights of BC colour indices 0, 1, 2 (1/3), 3 (2/3), as the stream the block stores. */
static inline uint32_t weights_of_bc(uint32_t idx)
{
    return (idx & 0x55555555u) << 1 | ((idx ^ (idx >> 1)) & 0x55555555u);
}

/* Block modes with 4x4 weights; R = r2 r1 r0 is the number of weight levels (011: 3, 100: 4, 101: 5, 111: 8), M_DUAL a second plane. */
enum { M_DUAL = 0x400 };
#define MODE(r2, r1, r0) ((r1) | (r2) << 1 | (r0) << 4 | 2 << 5)      /* W = 4 (B 0), H = 4 (A 2) */

static void store(uint8_t *out, const astc_block *b) { memcpy(out, b, 16); }

static void encode_bc1(const uint8_t *src, uint8_t *out)
{
    unsigned c0 = (unsigned)src[0] | (unsigned)src[1] << 8, c1 = (unsigned)src[2] | (unsigned)src[3] << 8;
    uint32_t idx;
    memcpy(&idx, src + 4, 4);
    int e0[3], e1[3];
    astc_block b = { 0, 0 };
    expand565(c0, e0);
    expand565(c1, e1);
    int swap = e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2];
    const int *a = swap ? e1 : e0, *z = swap ? e0 : e1;
    if (c0 > c1) {
        uint32_t w = weights_of_bc(idx);
        if (swap) w = ~w;
        b.lo = MODE(1, 0, 0) | 8u << 13;
        put_bits(&b, 17, 48, (uint64_t)a[0] | (uint64_t)z[0] << 8 | (uint64_t)a[1] << 16 | (uint64_t)z[1] << 24 | (uint64_t)a[2] << 32 | (uint64_t)z[2] << 40);
        b.hi |= reverse64(w);
        store(out, &b);
        return;
    }
    uint32_t transparent = idx & (idx >> 1) & 0x55555555u;
    uint8_t w[32];
    uint64_t s;
    if (!transparent) {
        for (int i = 0; i < 16; ++i) { unsigned k = (idx >> (2 * i)) & 3; w[i] = k == 2 ? 1 : (k == 1) != swap ? 2 : 0; }
        trit_stream(w, 16, &s);
        b.lo = MODE(0, 1, 1) | 8u << 13;      /* R = 011: 3 levels */
        put_bits(&b, 17, 48, (uint64_t)a[0] | (uint64_t)z[0] << 8 | (uint64_t)a[1] << 16 | (uint64_t)z[1] << 24 | (uint64_t)a[2] << 32 | (uint64_t)z[2] << 40);
        b.hi |= reverse64(s);
        store(out, &b);
        return;
    }
    if (transparent == 0x55555555u) {         /* nothing to see: zero endpoints */
        b.lo = MODE(1, 0, 0) | 12u << 13;
        store(out, &b);
        return;
    }
    /* Direct3D gives transparent texels black: the darker endpoint is the nearest colour of the line. */
    int sa = 0, sz = 0;                       /* the sums of the endpoints as the decoder expands their 7 bits */
    for (int i = 0; i < 3; ++i) { sa += (a[i] >> 1) << 1 | a[i] >> 7; sz += (z[i] >> 1) << 1 | z[i] >> 7; }
    if (sz < sa) { const int *t = a; a = z; z = t; swap = !swap; }
    for (int i = 0; i < 16; ++i) {
        unsigned k = (idx >> (2 * i)) & 3;
        w[2 * i] = k == 3 ? 0 : k == 2 ? 1 : (k == 1) != swap ? 2 : 0;
        w[2 * i + 1] = k == 3 ? 0 : 2;
    }
    trit_stream(w, 32, &s);                   /* 52 bits */
    b.lo = MODE(0, 1, 1) | M_DUAL | 12u << 13;
    uint64_t c = 0;
    for (int i = 0; i < 3; ++i) c |= (uint64_t)(a[i] >> 1) << (14 * i) | (uint64_t)(z[i] >> 1) << (14 * i + 7);
    c |= (uint64_t)127 << 49;                 /* alpha 0 .. 255 */
    put_bits(&b, 17, 56, c);
    put_bits(&b, 128 - 52 - 2, 2, 3);         /* the second plane is alpha */
    b.hi |= reverse64(s);
    store(out, &b);
}

/* Eight colour values of `m` low bits and a trit each: 45 bits with 48 levels (m = 4), 61 with 192 (m = 6). */
static uint64_t ise_trits(const uint8_t q[8], unsigned m)
{
    unsigned T0 = trit_code[(q[0] >> m) + 3 * (q[1] >> m) + 9 * (q[2] >> m) + 27 * (q[3] >> m) + 81 * (q[4] >> m)];
    unsigned T1 = trit_code[(q[5] >> m) + 3 * (q[6] >> m) + 9 * (q[7] >> m)];
    uint64_t s = 0;
    unsigned at = 0;
#define P(v, n) (s |= (uint64_t)((v) & ((1u << (n)) - 1)) << at, at += (n))
    P(q[0], m); P(T0, 2); P(q[1], m); P(T0 >> 2, 2); P(q[2], m); P(T0 >> 4, 1); P(q[3], m); P(T0 >> 5, 2); P(q[4], m); P(T0 >> 7, 1);
    P(q[5], m); P(T1, 2); P(q[6], m); P(T1 >> 2, 2); P(q[7], m); P(T1 >> 4, 1);
#undef P
    return s;
}

/* RGBA endpoints with 192 levels under 8 weight levels in one plane; the decoder wants the darker colour first. */
static void store_line8(uint8_t *out, const int l[4], const int h[4], const uint8_t k[16])
{
    uint8_t q[8];
    astc_block b = { 0, 0 };
    uint64_t s = 0;
    int ls = 0, hs = 0;
    for (int j = 0; j < 4; ++j) { q[2 * j] = q192_of[l[j]]; q[2 * j + 1] = q192_of[h[j]]; }
    for (int j = 0; j < 3; ++j) { ls += q192_value[q[2 * j]]; hs += q192_value[q[2 * j + 1]]; }
    int flip = hs < ls;
    if (flip) for (int j = 0; j < 4; ++j) { uint8_t t = q[2 * j]; q[2 * j] = q[2 * j + 1]; q[2 * j + 1] = t; }
    for (int i = 0; i < 16; ++i) s |= (uint64_t)(flip ? 7 - k[i] : k[i]) << (3 * i);
    b.lo = MODE(1, 1, 1) | 12u << 13;
    put_bits(&b, 17, 61, ise_trits(q, 6));
    b.hi |= reverse64(s);
    memcpy(out, &b, 16);
}

static inline int iabs(int v) { return v < 0 ? -v : v; }

static void bc3_alpha(const uint8_t *b, uint8_t a[16])
{
    int v[8];
    v[0] = b[0]; v[1] = b[1];
    if (v[0] > v[1]) for (int i = 1; i < 7; ++i) v[i + 1] = ((7 - i) * v[0] + i * v[1] + 3) / 7;
    else { for (int i = 1; i < 5; ++i) v[i + 1] = ((5 - i) * v[0] + i * v[1] + 2) / 5; v[6] = 0; v[7] = 255; }
    uint64_t bits = 0;
    memcpy(&bits, b + 2, 6);
    for (int i = 0; i < 16; ++i) a[i] = (uint8_t)v[(bits >> (3 * i)) & 7];
}

/* Endpoints and 4-level weights for 16 values: starts from the range, one least-squares step. Returns the error. */
static int fit4(const uint8_t v[16], int *lo, int *hi, uint8_t w[16])
{
    static const int wt[4] = { 0, 21, 43, 64 };
    int mn = 255, mx = 0;
    for (int i = 0; i < 16; ++i) { if (v[i] < mn) mn = v[i]; if (v[i] > mx) mx = v[i]; }
    int best = 1 << 30;
    int l = mn, h = mx;
    for (int pass = 0; pass < 3; ++pass) {
        int ql = q48_value[q48_of[l]], qh = q48_value[q48_of[h]];
        if (ql > qh) { int t = ql; ql = qh; qh = t; }
        int lv[4], err = 0;
        uint8_t k[16];
        for (int j = 0; j < 4; ++j) lv[j] = (ql * (64 - wt[j]) + qh * wt[j] + 32) >> 6;
        for (int i = 0; i < 16; ++i) {
            int e = 1 << 20, at = 0;
            for (int j = 0; j < 4; ++j) { int d = iabs(lv[j] - v[i]); if (d < e) { e = d; at = j; } }
            k[i] = (uint8_t)at;
            err += e * e;
        }
        if (err < best) { best = err; *lo = ql; *hi = qh; memcpy(w, k, 16); } else break;
        if (!err) break;
        /* Least squares of lo and hi for these weights. */
        int64_t aa = 0, ab = 0, bb = 0, av = 0, bv = 0;
        for (int i = 0; i < 16; ++i) { int t = wt[k[i]], u = 64 - t; aa += u * u; ab += u * t; bb += t * t; av += u * v[i]; bv += t * v[i]; }
        int64_t det = aa * bb - ab * ab;
        if (det <= 0) break;
        int64_t nl = (av * bb - bv * ab) * 64 / det, nh = (bv * aa - av * ab) * 64 / det;
        l = nl < 0 ? 0 : nl > 255 ? 255 : (int)nl;
        h = nh < 0 ? 0 : nh > 255 ? 255 : (int)nh;
    }
    return best;
}

static void encode_bc23(const uint8_t *src, int bc, uint8_t *out)
{
    uint8_t alpha[16];
    if (bc == 2) for (int i = 0; i < 16; ++i) alpha[i] = (uint8_t)(((src[i / 2] >> (4 * (i & 1))) & 15) * 17);
    else bc3_alpha(src, alpha);
    unsigned c0 = (unsigned)src[8] | (unsigned)src[9] << 8, c1 = (unsigned)src[10] | (unsigned)src[11] << 8;
    uint32_t idx;
    memcpy(&idx, src + 12, 4);
    int e0[3], e1[3], mn = 255, mx = 0;
    expand565(c0, e0);
    expand565(c1, e1);
    int swap = e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2];
    const int *a = swap ? e1 : e0, *z = swap ? e0 : e1;
    uint32_t cw = weights_of_bc(idx);         /* per texel: how far from c0 to c1, in thirds */
    if (swap) cw = ~cw;
    for (int i = 0; i < 16; ++i) { if (alpha[i] < mn) mn = alpha[i]; if (alpha[i] > mx) mx = alpha[i]; }
    astc_block b = { 0, 0 };
    if (mx - mn <= 1) {
        b.lo = MODE(1, 0, 0) | 12u << 13;
        put_bits(&b, 17, 64, (uint64_t)a[0] | (uint64_t)z[0] << 8 | (uint64_t)a[1] << 16 | (uint64_t)z[1] << 24 | (uint64_t)a[2] << 32 |
                                 (uint64_t)z[2] << 40 | (uint64_t)mn << 48 | (uint64_t)mn << 56);
        b.hi |= reverse64(cw);
        store(out, &b);
        return;
    }
    uint32_t first = (cw & 3) * 0x55555555u;
    if (c0 == c1 || cw == first) {
        /* One colour: 8 weight levels for alpha (a BC3 block has 8 values at sevenths, as ASTC's 8 levels). */
        static const int at[4] = { 0, 21, 43, 64 };
        int t = at[cw & 3];
        int l[4], h[4];
        uint8_t k[16];
        for (int i = 0; i < 16; ++i) k[i] = (uint8_t)(((alpha[i] - mn) * 14 + (mx - mn)) / (2 * (mx - mn)));
        for (int i = 0; i < 3; ++i) l[i] = h[i] = (a[i] * (64 - t) + z[i] * t + 32) >> 6;
        l[3] = mn; h[3] = mx;
        store_line8(out, l, h, k);
        return;
    }
    /* Both vary. Two planes: the colour weights as they are, alpha fitted to 4 levels. */
    static const int wt4[4] = { 0, 21, 43, 64 }, wt8[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
    int al, ah;
    uint8_t aw[16], q[8];
    int err2 = fit4(alpha, &al, &ah, aw);
    for (int i = 0; i < 3; ++i) { q[2 * i] = q48_of[a[i]]; q[2 * i + 1] = q48_of[z[i]]; }
    int s0 = q48_value[q[0]] + q48_value[q[2]] + q48_value[q[4]], s1 = q48_value[q[1]] + q48_value[q[3]] + q48_value[q[5]];
    for (int k = 0; k < 4; ++k) {
        int n = __builtin_popcount(((cw ^ ~((uint32_t)k * 0x55555555u)) >> 1) & (cw ^ ~((uint32_t)k * 0x55555555u)) & 0x55555555u);
        if (!n) continue;
        for (int i = 0; i < 3; ++i) {
            int was = (a[i] * (64 - wt4[k]) + z[i] * wt4[k] + 32) >> 6;
            int is = (q48_value[q[2 * i]] * (64 - wt4[k]) + q48_value[q[2 * i + 1]] * wt4[k] + 32) >> 6;
            err2 += n * (was - is) * (was - is);
        }
    }
    /* One plane with 8 levels from the alpha minimum to its maximum, colour fitted by least squares: near when colour
     * follows alpha. */
    if (err2 > 16 * 4 * 6) {
        int texel[4][3], l[4], h[4], err1 = 0;
        uint8_t k8[16];
        int64_t aa = 0, ab = 0, bb = 0, sw[3] = { 0 }, su[3] = { 0 };
        for (int k = 0; k < 4; ++k) for (int i = 0; i < 3; ++i) texel[k][i] = (a[i] * (64 - wt4[k]) + z[i] * wt4[k] + 32) >> 6;
        for (int i = 0; i < 16; ++i) {
            k8[i] = (uint8_t)(((alpha[i] - mn) * 14 + (mx - mn)) / (2 * (mx - mn)));
            int t = wt8[k8[i]], u = 64 - t;
            const int *c = texel[(cw >> (2 * i)) & 3];
            aa += u * u; ab += u * t; bb += t * t;
            for (int j = 0; j < 3; ++j) { su[j] += u * c[j]; sw[j] += t * c[j]; }
        }
        int64_t det = aa * bb - ab * ab;
        if (det > 0) {
            for (int j = 0; j < 3; ++j) {
                int64_t nl = (su[j] * bb - sw[j] * ab) * 64 / det, nh = (sw[j] * aa - su[j] * ab) * 64 / det;
                l[j] = q192_value[q192_of[nl < 0 ? 0 : nl > 255 ? 255 : (int)nl]];
                h[j] = q192_value[q192_of[nh < 0 ? 0 : nh > 255 ? 255 : (int)nh]];
            }
            l[3] = q192_value[q192_of[mn]]; h[3] = q192_value[q192_of[mx]];
            for (int i = 0; i < 16 && err1 < err2; ++i) {
                int t = wt8[k8[i]];
                const int *c = texel[(cw >> (2 * i)) & 3];
                for (int j = 0; j < 4; ++j) { int v = ((l[j] * (64 - t) + h[j] * t + 32) >> 6) - (j < 3 ? c[j] : alpha[i]); err1 += v * v; }
            }
            if (err1 < err2) { store_line8(out, l, h, k8); return; }
        }
    }
    q[6] = q48_of[al]; q[7] = q48_of[ah];
    if (s1 < s0) {                            /* the quantized sums decide the order the decoder expects */
        for (int i = 0; i < 4; ++i) { uint8_t t = q[2 * i]; q[2 * i] = q[2 * i + 1]; q[2 * i + 1] = t; }
        cw = ~cw;
        for (int i = 0; i < 16; ++i) aw[i] = 3 - aw[i];
    }
    uint64_t s = 0;
    for (int i = 0; i < 16; ++i) s |= (uint64_t)((cw >> (2 * i)) & 3) << (4 * i) | (uint64_t)aw[i] << (4 * i + 2);
    b.lo = MODE(1, 0, 0) | M_DUAL | 12u << 13;
    put_bits(&b, 17, 45, ise_trits(q, 4));
    put_bits(&b, 62, 2, 3);
    b.hi |= reverse64(s);
    store(out, &b);
}

void r10_bc5_to_rg8(const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *out, uint32_t out_pitch)
{
    for (uint32_t y = 0; y < h; y += 4) for (uint32_t x = 0; x < w; x += 4) {
        const uint8_t *s = src + (size_t)(y / 4) * pitch + (size_t)(x / 4) * 16;
        uint8_t v[2][16];
        bc3_alpha(s, v[0]);
        bc3_alpha(s + 8, v[1]);
        uint32_t cw = w - x < 4 ? w - x : 4, ch = h - y < 4 ? h - y : 4;
        for (uint32_t j = 0; j < ch; ++j) for (uint32_t i = 0; i < cw; ++i) {
            uint8_t *o = out + (size_t)(y + j) * out_pitch + (size_t)(x + i) * 2;
            o[0] = v[0][4 * j + i]; o[1] = v[1][4 * j + i];
        }
    }
}

void r10_bc_to_astc(int bc, const uint8_t *src, uint32_t bw, uint32_t bh, uint32_t pitch, uint8_t *out)
{
    if (!__atomic_load_n(&tables_ready, __ATOMIC_ACQUIRE)) make_tables();
    for (uint32_t y = 0; y < bh; ++y) {
        const uint8_t *s = src + (size_t)y * pitch;
        if (bc == 1) for (uint32_t x = 0; x < bw; ++x, s += 8, out += 16) encode_bc1(s, out);
        else for (uint32_t x = 0; x < bw; ++x, s += 16, out += 16) encode_bc23(s, bc, out);
    }
}
