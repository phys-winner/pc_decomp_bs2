/* Host oracle for the native 10FED2C8 (FMOD Layer III Huffman/dequantize)
 * port: production seam and direct helper versus the untouched lifted body
 * (raw or bounded-x87), on the original PE image with its runtime tables
 * rebuilt exactly as 10FEC0C8 builds them. Built by test_bs2_fmod_dsp.py. */
#define _GNU_SOURCE
#define RECOMP_GENERATED_CODE
#define RECOMP_X87_WINDOW
#define VOID_GUEST_BASE 0x300000000000ull
#include "host.h"
#include <assert.h>
#include <math.h>
#include <sys/mman.h>
#include <time.h>
static int test_fail_alloc;
static void *test_malloc(size_t n) { return test_fail_alloc ? NULL : malloc(n); }
#define malloc test_malloc
#include "bioshock_fmod_dsp.c"
#undef malloc

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_cur_func, g_backedges, g_fs_base;
uint64_t g_mm[8], g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp = 128, g_fp_top, void_fpu_cmp = 1;
uint16_t g_fpu_cw = 0x27f, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
void (*recomp_yield_hook)(void), (*recomp_spin_hook)(void);
static unsigned log_mismatches, zero_rows, reason_logs[DSP_REASONS];
static uint64_t logged_accepted, logged_rejected;
static int test_corrupt;
static uint32_t test_deny_address, test_corrupt_address;
void void_log(const char *format, ...) {
    char text[1024]; va_list ap; va_start(ap, format);
    vsnprintf(text, sizeof text, format, ap); va_end(ap);
    if (strstr(text, "accepted=")) {
        unsigned va, reason; unsigned long long calls, bad, accept, reject, count;
        assert(sscanf(text, "[native-ports] FMOD %X calls=%llu mismatches=%llu accepted=%llu rejected=%llu reason=%u reason_rejected=%llu",
                      &va, &calls, &bad, &accept, &reject, &reason, &count) == 7);
        assert(va == 0x10fa6f7c || va == 0x10fe896d || va == 0x10fe8eaa || va == 0x10fed2c8);
        assert(reason < DSP_REASONS && calls == accept);
        if (va == 0x10fed2c8) {
            ++reason_logs[reason]; logged_accepted = accept; logged_rejected = reject;
            if (!accept && !reject) ++zero_rows;
        }
    }
    if (strstr(text, "mismatch at=") || strstr(text, "exit mismatch")) { ++log_mismatches; fprintf(stderr, "%s\n", text); }
}
void void_lift_trap(uint32_t a, const char *why) { fprintf(stderr, "trap %08X %s\n", a, why); abort(); }
int void_vm_readable(uint32_t a, uint32_t n) {
    return a && (uint64_t)a + n <= 0x100000000ull &&
           (!test_deny_address || test_deny_address < a || test_deny_address >= (uint64_t)a + n);
}
int void_vm_writable(uint32_t a, uint32_t n) { return void_vm_readable(a, n); }
void sub_10FA6F7C(void) { abort(); }
void sub_10FE896D(void) { abort(); }
void sub_10FE8EAA(void) { abort(); }
recomp_func_t recomp_lookup(uint32_t a) { (void)a; abort(); }
recomp_func_t void_resolve_site(recomp_icache_t *site, uint32_t a) { (void)site; (void)a; abort(); }
void recomp_dispatch(uint32_t a) { (void)a; abort(); }
#include "mp3_lifted.inc"

enum { LO = 0x100000, HI = 0x180000, FR = 0x100000, RS = 0x101000, BS = 0x110000, BS_N = 0x4000,
       GAIN = 0x118000, SP = 0x170000 };
#define IMG_LO 0x10900000u
#define IMG_HI 0x11D5F000u
#define TAB_LO 0x11A66000u
#define TAB_HI 0x11A74000u
static uint32_t XR, SCF, GR;
static uint32_t rng = 0x2c8u;
static uint32_t next(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static uint8_t *tables;

static void init_tables(const char *image) {
    FILE *f = fopen(image, "rb"); assert(f);
    assert(fread(GPTR(IMG_LO), 1, IMG_HI - IMG_LO, f) == IMG_HI - IMG_LO); fclose(f);
    /* 10FEC0C8 (init_layer3): gainpow2, ispow, maps, mapends, limits. */
    for (int i = -256; i < 122; ++i) dsp_put(0x11A66EE0u + (uint32_t)i * 4u, (float)pow(2.0, (i + 210) * -0.25));
    for (int i = 0; i < 8207; ++i) dsp_put(0x11A67B88u + (uint32_t)i * 4u, (float)pow((double)i, 4.0 / 3.0));
    for (uint32_t j = 0, b = 0x116E3350u; j < 9; ++j, b += 288u) {
#define BAND(k) ((int32_t)MEM32(b + (k) * 4u))
#define ENTRY(n, o, w, c) do { MEM32(mp) = (n); MEM32(mp + 4) = (o); MEM32(mp + 8) = (w); MEM32(mp + 12) = (c); mp += 16; } while (0)
        uint32_t mp = 0x11A71EF8u + j * 152u * 4u; int i = 0;
        MEM32(0x11A66318u + j * 12u) = mp;
        for (int cb = 0; cb < 8; ++cb) { ENTRY(BAND(23 + cb) >> 1, i, 3, cb); i += BAND(23 + cb); }
        for (int cb = 3; cb < 13; ++cb) {
            int l = BAND(59 + cb) >> 1;
            for (int w = 0; w < 3; ++w) ENTRY(l, i + w, w, cb);
            i += 6 * l;
        }
        MEM32(0x11A71E00u + j * 12u) = mp;
        mp = 0x11A701C0u + j * 156u * 4u; i = 0;
        MEM32(0x11A6631Cu + j * 12u) = mp;
        for (int cb = 0; cb < 13; ++cb) {
            int l = BAND(59 + cb) >> 1;
            for (int w = 0; w < 3; ++w) ENTRY(l, i + w, w, cb);
            i += 6 * l;
        }
        MEM32(0x11A71E04u + j * 12u) = mp;
        mp = 0x11A717D0u + j * 44u * 4u;
        MEM32(0x11A66320u + j * 12u) = mp;
        for (int cb = 0; cb < 22; ++cb) { MEM32(mp) = BAND(23 + cb) >> 1; MEM32(mp + 4) = cb; mp += 8; }
        MEM32(0x11A71E08u + j * 12u) = mp;
        for (int k = 0; k < 23; ++k) { int v = (BAND(k) + 7) / 18 + 1; MEM32(0x11A66388u + (j * 23u + k) * 4u) = v > 32 ? 32 : v; }
        for (int k = 0; k < 14; ++k) { int v = (BAND(45 + k) - 1) / 18 + 1; MEM32(0x11A6FBE8u + (j * 14u + k) * 4u) = v > 32 ? 32 : v; }
#undef ENTRY
#undef BAND
    }
    tables = malloc(TAB_HI - TAB_LO); assert(tables);
    memcpy(tables, GPTR(TAB_LO), TAB_HI - TAB_LO);
}

static unsigned trial_no;
static uint16_t test_cw;
/* One granule/channel with mpg123-like side info; edges by trial number. */
static void setup(unsigned t) {
    memset(GPTR(LO), 0x5a, HI - LO);
    unsigned d = t % 5u == 0 ? 0u : (next() & 0xf0u);
    XR = SP + 0x18u + d;                   /* caller frame: xr immediately above the args */
    SCF = XR + 0x900u + 0x10u; GR = SCF + 0x100u;
    for (uint32_t a = XR; a < XR + 0x900u; a += 4) MEM32(a) = next();
    for (unsigned i = 0; i < 64; ++i) MEM32(SCF + i * 4u) = t % 37u == 0 ? 15u : next() % 16u;
    for (uint32_t a = 0; a < BS_N; ++a)
        MEM8(BS + a) = t % 19u == 0 ? 0 : t % 23u == 0 ? 0xff : t % 29u == 0 ? (a & 1 ? 0x80 : 0x7f) : (uint8_t)next();
    unsigned sfreq = t % 9u, bt = (t / 9u) % 4u, mixed = bt == 2 && (t / 36u) % 2u;
    uint32_t b = 0x116E3350u + sfreq * 288u;
    uint32_t p23 = next() % 4096u, bv = t % 41u == 0 ? 288u : next() % 289u;
    uint32_t p2bits = t % 31u == 0 ? p23 + 1u + next() % 64u : next() % (p23 / 2u + 1u);
    uint32_t gg = 120u + next() % 136u, r1, r2;
    if (bt == 2) { r1 = 18; r2 = 288; }
    else {
        unsigned r0c = next() % 16u, r1c = next() % 8u;
        r1 = MEM32(b + (r0c + 1u) * 4u) >> 1;
        unsigned k = r0c + 1u + r1c + 1u; r2 = MEM32(b + (k > 22u ? 22u : k) * 4u) >> 1;
    }
    if (t % 43u == 0) { uint32_t x = r1; r1 = r2 + 1u; r2 = x; }    /* 10FED31D error exit */
    for (uint32_t a = GR; a < GR + 0x68u; a += 4) MEM32(a) = next();
    MEM32(GR + 4) = p23; MEM32(GR + 8) = bv; MEM32(GR + 0x10) = bt; MEM32(GR + 0x14) = mixed;
    for (unsigned i = 0; i < 3; ++i) MEM32(GR + 0x18 + i * 4) = t % 7u == 0 ? 15u + 9u * i : next() % 32u;
    MEM32(GR + 0x44) = r1; MEM32(GR + 0x48) = r2;
    MEM32(GR + 0x4c) = next() & 1u; MEM32(GR + 0x50) = next() & 1u; MEM32(GR + 0x54) = next() & 1u;
    uint32_t pow2 = 0x11A66AE0u + (256u - gg) * 4u;
    if (t % 17u == 0) {
        /* Gain cells with signed zeros, subnormals, Inf/NaN and huge values. */
        const uint32_t bits[] = { 0, 0x80000000u, 1, 0x80000001u, 0x7f800000u, 0xff800000u,
                                  0x7fc12345u, 0x7f812345u, 0x00800000u, 0x7f7fffffu, 0x3f800000u, 0x00400000u };
        for (unsigned i = 0; i < 256; ++i) MEM32(GAIN + i * 4u) = bits[next() % 12u];
        pow2 = GAIN;
    }
    MEM32(GR + 0x64) = pow2;
    for (unsigned i = 0; i < 3; ++i) MEM32(GR + 0x58 + i * 4) = pow2 + (next() % 8u) * 32u;
    MEM32(FR + 0x104) = RS;
    MEM32(RS + 0x48b4) = t & 7u; MEM32(RS + 0x48b8) = BS + (next() % 0x1000u);
    g_esp = SP; g_ecx = FR; g_eax = 0xfeedface; g_edx = 0x12345678;
    g_ebx = 0xb1b1b1b1; g_esi = 0xb2b2b2b2; g_edi = 0xb3b3b3b3; g_ebp = 0xb4b4b4b4;
    g_flag_k = FK_NONE; g_flag_a = g_flag_b = g_flag_cf = 0;
    g_mxcsr = 0x1f80; g_fp_top = 0; g_fp_sp = 128; g_fpu_tw = 0xffff; g_fpu_top_bias = 0; g_fpu_sw = 0;
    memset(g_st_win, 0, sizeof g_st_win);
    if (t % 11u == 0) fp_push(1.25);
    g_fpu_cw = test_cw ? test_cw : t & 1u ? 0x37f : 0x27f;
    g_fpu_sw |= 0x200u; void_fpu_cmp = 0x10200;
    MEM32(SP) = 0x12345678; MEM32(SP + 4) = XR; MEM32(SP + 8) = SCF; MEM32(SP + 12) = GR;
    MEM32(SP + 16) = sfreq; MEM32(SP + 20) = p2bits;
}

typedef struct {
    uint32_t eax, k, a, b, cf, esp, ebx, esi, edi, ebp, mx;
    int cmp, fp_sp, fp_top; uint16_t cw, sw, tw; unsigned bias;
} test_exit;
static test_exit get_exit(void) {
    return (test_exit){g_eax, g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr,
                       void_fpu_cmp, g_fp_sp, g_fp_top, g_fpu_cw, g_fpu_sw, g_fpu_tw, g_fpu_top_bias};
}
static void set_exit(const test_exit *s) {
    g_eax = s->eax; g_flag_k = s->k; g_flag_a = s->a; g_flag_b = s->b; g_flag_cf = s->cf;
    g_esp = s->esp; g_ebx = s->ebx; g_esi = s->esi; g_edi = s->edi; g_ebp = s->ebp; g_mxcsr = s->mx;
    void_fpu_cmp = s->cmp; g_fp_sp = s->fp_sp; g_fp_top = s->fp_top;
    g_fpu_cw = s->cw; g_fpu_sw = s->sw; g_fpu_tw = s->tw; g_fpu_top_bias = s->bias;
}
static void check_exit(const test_exit *w, const char *path) {
    test_exit g = get_exit();
    if (g.eax != w->eax || g.k != w->k || g.a != w->a || g.b != w->b || g.cf != w->cf || g.esp != w->esp ||
        g.ebx != w->ebx || g.esi != w->esi || g.edi != w->edi || g.ebp != w->ebp || g.mx != w->mx ||
        g.cmp != w->cmp || g.fp_sp != w->fp_sp || g.fp_top != w->fp_top || g.cw != w->cw || g.sw != w->sw ||
        g.tw != w->tw || g.bias != w->bias) {
        fprintf(stderr, "exit %s trial=%u eax=%08X/%08X flags=%u,%08X,%08X,%u/%u,%08X,%08X,%u esp=%08X/%08X sw=%X/%X cmp=%X/%X sp=%d/%d\n",
                path, trial_no, g.eax, w->eax, g.k, g.a, g.b, g.cf, w->k, w->a, w->b, w->cf, g.esp, w->esp,
                g.sw, w->sw, g.cmp, w->cmp, g.fp_sp, w->fp_sp);
        exit(7);
    }
}
static int xr_cell(uint32_t a) { return a >= XR && a < XR + 0x900u; }
static int same(uint32_t a, uint32_t want, uint32_t got) {
    return want == got || (xr_cell(a) && (want & 0x7fffffffu) > 0x7f800000u && (got & 0x7fffffffu) > 0x7f800000u);
}
/* Everything but the dead callee frame [SP-0x1000, SP+0x18) must match. */
static unsigned compare(const uint8_t *expected, const char *path) {
    unsigned differences = 0;
    for (uint32_t a = LO; a < HI; a += 4) {
        if (a >= SP - 0x1000u && a < SP + 0x18u) continue;
        uint32_t w; memcpy(&w, expected + a - LO, 4);
        if (!same(a, w, MEM32(a))) {
            if (differences < 20) fprintf(stderr, "%s trial=%u at=%08X lifted=%08X native=%08X\n", path, trial_no, a, w, MEM32(a));
            ++differences;
        }
    }
    if (memcmp(tables, GPTR(TAB_LO), TAB_HI - TAB_LO)) { fprintf(stderr, "%s trial=%u: image tables changed\n", path, trial_no); ++differences; }
    return differences;
}
static uint64_t ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

static void expect_reject(unsigned reason, const char *what) {
    uint8_t *before = malloc(HI - LO); assert(before);
    memcpy(before, GPTR(LO), HI - LO);
    test_exit w = get_exit();
    uint64_t was = fmod_rejected[3], cause = fmod_reasons[3][reason];
    if (void_bs2_fmod_leaf(0x10FED2C8u)) { fprintf(stderr, "guard %s accepted\n", what); exit(9); }
    check_exit(&w, what);
    assert(!memcmp(before, GPTR(LO), HI - LO));
    if (fmod_mode == 2 && (fmod_rejected[3] != was + 1 || fmod_reasons[3][reason] != cause + 1)) {
        fprintf(stderr, "guard %s: reason %u not counted\n", what, reason); exit(9);
    }
    free(before);
}
/* Every rejection is side-effect free; mode 2 counts it under its code. */
static unsigned guards(void) {
    unsigned n = 0;
    trial_no = 4;
    setup(4); g_esp = 0; MEM32(0) = 0; expect_reject(DSP_STACK, "stack"); ++n;
    setup(4); MEM32(SP + 16) = 9; expect_reject(DSP_ARGS, "sfreq"); ++n;
    setup(4); MEM32(SP + 4) = XR + 2u; expect_reject(DSP_ARGS, "xr alignment"); ++n;
    setup(4); MEM32(SP + 4) = SP - 0x80u; expect_reject(DSP_RANGE, "xr in frame"); ++n;
    setup(4); MEM32(SP + 12) = SP - 0x40u; expect_reject(DSP_RANGE, "gr in frame"); ++n;
    setup(4); MEM32(FR + 0x104) = XR + 0x10u - 0x48b4u; expect_reject(DSP_RANGE, "bit cells in xr"); ++n;
    setup(4); MEM32(FR + 0x104) = 0x11A60000u; expect_reject(DSP_RANGE, "bit cells in image"); ++n;
    setup(4); MEM32(SP + 12) = XR + 0x8a0u; expect_reject(DSP_RANGE, "gr overlaps xr"); ++n;
    setup(4); MEM32(RS + 0x48b4) = 8; expect_reject(DSP_PARAMS, "bitindex"); ++n;
    setup(4); MEM32(GR + 8) = 289; expect_reject(DSP_PARAMS, "big_values"); ++n;
    setup(4); g_fp_sp = 8; expect_reject(DSP_X87, "window edge"); ++n;
    setup(4); g_fpu_tw &= ~(3u << (2u * ((lift32_top() - 1u) & 7u)));
    expect_reject(DSP_X87, "tag hole"); ++n;
    /* Data-dependent: gain or scalefactor reads that could see lifted writes. */
    setup(4); MEM32(GR + 8) = 40; MEM32(GR + 0x10) = 0; MEM32(GR + 0x4c) = 0;
    MEM32(GR + 0x64) = XR + 0x100u; MEM32(SCF) = 0; expect_reject(DSP_RANGE, "gain in xr"); ++n;
    setup(4); MEM32(GR + 8) = 40; MEM32(GR + 0x10) = 0; MEM32(SP + 8) = SP - 0x20u;
    expect_reject(DSP_RANGE, "scf in frame"); ++n;
    setup(4); MEM32(RS + 0x48b8) = XR + 0x10u; MEM32(GR + 8) = 40; expect_reject(DSP_RANGE, "bits in xr"); ++n;
    if (fmod_mode == 2) {
        setup(4); test_deny_address = XR + 0x10u; expect_reject(DSP_RANGE, "unwritable xr"); test_deny_address = 0; ++n;
        setup(4); test_fail_alloc = 1; expect_reject(DSP_ALLOC, "allocation"); test_fail_alloc = 0; ++n;
    }
    return n;
}

static void probe(const char *name) {
    if (!strcmp(name, "diagnostics")) {
        assert(fmod_mode == 2);
        assert(!void_bs2_fmod_leaf(0)); assert(zero_rows == 1);
        for (trial_no = 0; trial_no < 64 && !fmod_calls[3]; ++trial_no) { setup(trial_no); sub_10FED2C8(); }
        assert(fmod_calls[3] == 1 && logged_accepted == 1 && !fmod_bad[3]);
        unsigned n = guards();
        assert(fmod_rejected[3] == n && logged_rejected >= 1);
        for (unsigned r = 1; r < DSP_REASONS; ++r)
            if (r != DSP_CONTROL && r != DSP_SCRATCH && r != DSP_RINGS) assert(reason_logs[r] == 1);
        /* Oracle recursion is not counted. */
        uint64_t calls = fmod_calls[3], rejects = fmod_rejected[3];
        setup(1); fmod_inner = 1; assert(!void_bs2_fmod_leaf(0x10FED2C8u)); fmod_inner = 0;
        assert(fmod_calls[3] == calls && fmod_rejected[3] == rejects);
        puts("PASS probe mp3-diagnostics: zero row, accepted row, every applicable reason code, recursion excluded");
        return;
    }
    if (!strcmp(name, "integer") || !strcmp(name, "nan")) {
        /* Corrupt the authoritative lift after it ran: integer cells must be
         * reported, an xr NaN payload change must not. */
        assert(fmod_mode == 2);
        trial_no = 1; setup(1);
        assert(MEM32(GR + 0x10) != 2);
        if (!strcmp(name, "integer")) { test_corrupt = 1; test_corrupt_address = GR + 0x40u; }
        else {
            for (unsigned i = 0; i < 256; ++i) MEM32(GAIN + i * 4u) = 0x7fc12345u;
            MEM32(GR + 0x64) = GAIN;
            for (unsigned i = 0; i < 3; ++i) MEM32(GR + 0x58 + i * 4) = GAIN;
            test_corrupt = 2; test_corrupt_address = XR;
        }
        sub_10FED2C8();
        test_corrupt = 0;
        assert(fmod_calls[3] == 1);
        unsigned nans = 0;
        for (uint32_t a = XR; a < XR + 0x900u; a += 4) nans += (MEM32(a) & 0x7fffffffu) > 0x7f800000u;
        if (!strcmp(name, "integer")) assert(fmod_bad[3] == 1 && log_mismatches >= 1);
        else assert(!fmod_bad[3] && !log_mismatches && nans > 0);
        printf("PASS probe mp3-%s\n", name);
        return;
    }
    fprintf(stderr, "unknown probe %s\n", name); exit(2);
}

int main(int argc, char **argv) {
    assert(argc == 4 || argc == 5);
    setenv("BIOSHOCK_FMOD_NATIVE", argv[1], 1);
    unsigned mode = (unsigned)atoi(argv[1]), trials = (unsigned)atoi(argv[2]);
    void *p = mmap(GPTR(LO), HI - LO, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != GPTR(LO)) { perror("guest mmap"); return 3; }
    p = mmap(GPTR(0), 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); assert(p == GPTR(0));
    p = mmap(GPTR(IMG_LO), IMG_HI - IMG_LO, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(p == GPTR(IMG_LO));
    init_tables(argv[3]);
    if (argc == 5) { void_bs2_fmod_leaf(0); probe(argv[4]); return 0; }
    uint8_t *before = malloc(HI - LO), *expected = malloc(HI - LO); assert(before && expected);
    unsigned accepted = 0, fallback = 0, exits[3] = {0}, block[4] = {0}, why[DSP_REASONS] = {0};
    uint64_t t_lift = 0, t_prod = 0;
    unsigned total = trials * 4u;
    for (trial_no = 0; trial_no < total; ++trial_no) {
        test_cw = 0;
        setup(trial_no);
        memcpy(before, GPTR(LO), HI - LO);
        test_exit start = get_exit();
        double st0 = g_st[0];
        fmod_inner = 1; uint64_t t0 = ns(); lifted_10FED2C8(); t_lift += ns() - t0; fmod_inner = 0;
        assert(g_esp == SP + 24u);
        memcpy(expected, GPTR(LO), HI - LO);
        test_exit want = get_exit();
        for (unsigned pass = 0; pass < 2; ++pass) {
            memcpy(GPTR(LO), before, HI - LO);
            set_exit(&start); g_ecx = FR; g_edx = 0x12345678;
            if (!pass) {
                uint64_t r0[DSP_REASONS]; memcpy(r0, fmod_reasons[3], sizeof r0);
                int took = void_bs2_fmod_leaf(0x10FED2C8u);
                for (unsigned r = 0; r < DSP_REASONS; ++r) why[r] += (unsigned)(fmod_reasons[3][r] - r0[r]);
                if (took) {
                    ++accepted; ++block[MEM32(GR + 0x10) & 3u];
                    ++exits[want.eax ? (want.k == FK_CMP && want.b == 0 ? 2 : 1) : 0];
                } else {
                    ++fallback;
                    if (getenv("MP3_TRACE")) fprintf(stderr, "fallback trial=%u bt=%u mixed=%u bv=%u\n", trial_no, MEM32(GR + 0x10), MEM32(GR + 0x14), MEM32(GR + 8));
                    sub_10FED2C8();
                }
            } else { t0 = ns(); sub_10FED2C8(); t_prod += ns() - t0; }
            if (compare(expected, pass ? "production" : "helper")) return 5;
            check_exit(&want, pass ? "production" : "helper");
            if (trial_no % 11u == 0) assert(g_st[0] == st0 && st0 == 1.25);
        }
    }
    unsigned rejected_guards = guards();
    assert(!log_mismatches && !fmod_bad[3]);
    if (mode) assert(accepted > total * 80u / 100u && exits[0] && exits[2] && block[0] && block[2]);
    else assert(!accepted);
    printf("mode=%u mp3 trials=%u accepted=%u fallback=%u exits ok/r1>r2/part2<0=%u/%u/%u blocks=%u/%u/%u/%u lifted_ms=%.3f production_ms=%.3f verify_calls=%llu mismatches=%llu guards=%u\n",
           mode, total, accepted, fallback, exits[0], exits[1], exits[2], block[0], block[1], block[2], block[3],
           t_lift / 1e6, t_prod / 1e6, (unsigned long long)fmod_calls[3], (unsigned long long)fmod_bad[3], rejected_guards);
    if (mode == 2) {
        printf("mode=2 mp3 fallback reasons:");
        for (unsigned r = 0; r < DSP_REASONS; ++r) printf(" %u=%u", r, why[r]);
        printf("\n");
    }
    printf("PASS FMOD 10FED2C8: %u random/edge granules x helper+production, %u side-effect-free guard rejections\n", total, rejected_guards);
    free(before); free(expected);
    return 0;
}
