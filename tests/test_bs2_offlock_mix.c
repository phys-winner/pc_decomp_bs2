/* FMOD's mix beside the machine (tools/offlock_sources.py copy mix0 / mixC, host/bioshock_offlock.c) against the lifted 0x10F98760: a random graph of DSP
 * units with mixing, matrix ramps, history buffers, FMOD's low pass and callbacks that are not on the list and so go back under the machine. While the
 * copy is beside the machine every register of the machine is poison. All guest bytes and registers must be equal afterwards.
 * tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include <math.h>
#include <stdarg.h>
extern void sub_10F98760(void);
recomp_ehframe_t *g_eh_frames;
uint32_t g_eh_obj, g_eh_info;

static unsigned logged, bad_logged, blocks_left;
void void_log(const char *format, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, format); vsnprintf(line, sizeof line, format, ap); va_end(ap);
    ++logged;
    if (strstr(line, "differs")) { ++bad_logged; fprintf(stderr, "%s\n", line); }
}
void void_fatal(const char *format, ...) { fprintf(stderr, "fatal: %s\n", format); abort(); }
int void_vm_readable(uint32_t a, uint32_t n) { return a >= 0x10000u && a + n >= a; }
int void_vm_writable(uint32_t a, uint32_t n) { return a >= 0x10000u && a + n >= a; }
void void_cpuid_values(uint32_t func, uint32_t leaf, uint32_t r[4]) { memset(r, 0, 16); }
void void_cpuid(uint32_t leaf, uint32_t subleaf) { uint32_t r[4]; (void)subleaf; void_cpuid_values(g_cur_func, leaf, r); g_eax = r[0]; g_ebx = r[1]; g_ecx = r[2]; g_edx = r[3]; }
int void_bs2_fmod_synth_mode(void) { return 1; }

/* the machine */
static int owned = 1, away;                     /* away: how often it was given away */
static void_regs kept, poison;
static void regs_fill(void_regs *r) { for (size_t i = 0; i < sizeof *r / 4; ++i) ((uint32_t *)r)[i] = rnd(); }
void void_regs_save(void_regs *r)
{
    memset(r, 0, sizeof *r);
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->ebx = g_ebx; r->esp = g_esp; r->ebp = g_ebp; r->esi = g_esi; r->edi = g_edi;
    r->fs = g_fs_base; r->cur = g_cur_func; r->flag_k = g_flag_k; r->flag_a = g_flag_a; r->flag_b = g_flag_b; r->flag_cf = g_flag_cf;
    memcpy(r->st, g_st, sizeof g_st); memcpy(r->st_i64, g_st_i64, sizeof g_st_i64);
    r->fp_top = g_fp_top; r->fpu_cmp = void_fpu_cmp; r->fpu_cw = g_fpu_cw; r->fpu_sw = g_fpu_sw; r->fpu_tw = g_fpu_tw; r->fpu_top_bias = g_fpu_top_bias;
    r->fp_round_mask = g_fp_round_mask; r->fp_store_mask = g_fp_store_mask;
    memcpy(r->mm, g_mm, sizeof g_mm); memcpy(r->xmm, g_xmm, sizeof g_xmm); r->mxcsr = g_mxcsr;
}
void void_regs_load(const void_regs *r)
{
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_ebx = r->ebx; g_esp = r->esp; g_ebp = r->ebp; g_esi = r->esi; g_edi = r->edi;
    g_fs_base = r->fs; g_cur_func = r->cur; g_flag_k = r->flag_k; g_flag_a = r->flag_a; g_flag_b = r->flag_b; g_flag_cf = r->flag_cf;
    memcpy(g_st, r->st, sizeof g_st); memcpy(g_st_i64, r->st_i64, sizeof g_st_i64);
    g_fp_top = r->fp_top; void_fpu_cmp = r->fpu_cmp; g_fpu_cw = r->fpu_cw; g_fpu_sw = r->fpu_sw; g_fpu_tw = r->fpu_tw; g_fpu_top_bias = r->fpu_top_bias;
    g_fp_round_mask = r->fp_round_mask; g_fp_store_mask = r->fp_store_mask;
    memcpy(g_mm, r->mm, sizeof g_mm); memcpy(g_xmm, r->xmm, sizeof g_xmm); g_mxcsr = r->mxcsr;
}
static int poison_sp;
void void_blocking_begin(void)
{
    if (!owned) { fprintf(stderr, "given away twice\n"); exit(1); }
    void_regs_save(&kept);
    regs_fill(&poison); poison_sp = g_fp_sp;
    void_regs_load(&poison); void_regs_save(&poison);
    owned = 0; ++away;
}
void void_blocking_end(void)
{
    void_regs now;
    if (owned) { fprintf(stderr, "taken twice\n"); exit(1); }
    void_regs_save(&now);
    if (memcmp(&now, &poison, sizeof now) || g_fp_sp != poison_sp) { fprintf(stderr, "the copy wrote the machine's registers\n"); exit(1); }
    void_regs_load(&kept);
    owned = 1;
}
void void_guest_offload_begin(void) { if (owned) { fprintf(stderr, "moved with the machine\n"); exit(1); } }
void void_guest_offload_end(void) { fprintf(stderr, "the mixer goes back to the fast core\n"); exit(1); }
int void_machine_is_owned(void) { return owned; }
#define NONE(tag) void ol_##tag##_load(void) { abort(); } void ol_##tag##_store(void) { abort(); } void ol_##tag##_run(void) { abort(); }
NONE(fmod0) NONE(fmod1) NONE(fmodC) NONE(bink0) NONE(binkC)
void sub_1801F1F0(void) { abort(); }
#include "../android/host/bioshock_offlock.c"

enum { STACK = 0x100000, STACK_SIZE = 0x10000, TIB = 0x180000, OBJ = 0x200000, OBJ_SIZE = 0x60000,
       SYSTEM = OBJ, UNITS = OBJ + 0x10000, NODES = OBJ + 0x15000, JOINS = OBJ + 0x15400, ROWS = OBJ + 0x16000, CLASS = OBJ + 0x1F000, OUT = OBJ + 0x1F100,
       SCRATCH = OBJ + 0x1F200, BUFFERS = OBJ + 0x20000, BUFFER = 0x3000, RINGS = BUFFERS + 14 * BUFFER, HEAP = RINGS + 0xD000, UNIT = 0x800, JOIN = 0x100, MOST = 9, CALLBACK = 0xF0000000 };
static void put(uint32_t at, float v) { memcpy(GPTR(at), &v, 4); }
static float get(uint32_t at) { float v; memcpy(&v, GPTR(at), 4); return v; }
static float number(float scale) { return (float)(int32_t)rnd() / 2147483648.0f * scale; }

/* Read callbacks (state, in, out, length, channels, out channels; the callee clears 24 bytes) that no list knows. They must
 * run with the machine and with the right registers, and use a few of them. */
static unsigned unlisted;
static void callback(int which)
{
    if (!owned) { fprintf(stderr, "callback beside the machine\n"); exit(1); }
    const uint32_t state = MEM32(g_esp + 4u), in = MEM32(g_esp + 8u), out = MEM32(g_esp + 12u), n = MEM32(g_esp + 16u), ch = MEM32(g_esp + 20u), to = MEM32(g_esp + 24u);
    if (MEM32(state) != state - 28u) { fprintf(stderr, "callback without its unit\n"); exit(1); }
    float last = get(state - 28u + 0x300u);
    for (uint32_t i = 0; i < n * to; ++i) {
        last = last * 0.5f + get(in + 4u * (i % (n * ch))) + (which ? 0.125f : (float)i * 0.001f);
        put(out + 4u * i, last);
    }
    put(state - 28u + 0x300u, last);
    ++unlisted;
    MEM32(g_esp - 8u) = 0x12345678u;                    /* its own stack */
    g_eax = 0; g_ecx = last > 0 ? 7u : 9u; g_edx = n; g_xmm[3].f32[1] = last; g_flag_k = FK_TEST; g_flag_a = g_flag_b = n; g_flag_cf = 0;
    g_esp += 28u;
}
static void callback0(void) { callback(0); }
static void callback1(void) { callback(1); }
/* FMOD's allocator, called straight from the reverb when its scratch has another size: always under the machine. One block is enough. */
static unsigned allocations;
void sub_10F57202(void) { if (!owned || MEM32(g_esp + 4u) != 4u * 256u + 16u) exit(1); ++allocations; g_eax = HEAP; g_ecx = 5; g_edx = 6; g_esp += 24u; }
void sub_10F5743A(void) { if (!owned || MEM32(g_esp + 4u) != HEAP) exit(1); ++allocations; g_eax = 0; g_ecx = 7; g_edx = 8; g_esp += 20u; }
static void memmove_host(void) { memmove(GPTR(MEM32(g_esp + 4)), GPTR(MEM32(g_esp + 8)), MEM32(g_esp + 12)); g_eax = MEM32(g_esp + 4); g_esp += 4; }
static void memset_host(void) { memset(GPTR(MEM32(g_esp + 4)), (int)MEM32(g_esp + 8), MEM32(g_esp + 12)); g_eax = MEM32(g_esp + 4); g_esp += 4; }
static uint32_t ticks;
static void counter_host(void) { if (!owned) exit(1); MEM32(MEM32(g_esp + 4)) = ticks += 1000; MEM32(MEM32(g_esp + 4) + 4) = 0; g_eax = 1; g_esp += 8; }
static void frequency_host(void) { if (!owned) exit(1); MEM32(MEM32(g_esp + 4)) = 10000000u; MEM32(MEM32(g_esp + 4) + 4) = 0; g_eax = 1; g_esp += 8; }
static unsigned maths;                          /* _CI functions: the argument and the result are in st(0) */
#define CI(name, value) static void name(void) { if (!owned) exit(1); const double x = g_st[0]; (void)x; g_st[0] = value; g_esp += 4u; ++maths; }
CI(ci_sqrt, sqrt(x)) CI(ci_cos, cos(x)) CI(ci_sin, sin(x)) CI(ci_tan, tan(x)) CI(ci_atan, atan(x))
static void ci_pow(void) { if (!owned) exit(1); const double y = g_st[0], x = g_st[1]; ++g_fp_sp; ++g_fp_top; g_st[0] = pow(x, y); g_esp += 4u; ++maths; }
void (*lifted_host_lookup(uint32_t va))(void)
{
    switch (va) {
    case CALLBACK: return callback0;
    case CALLBACK + 1: return callback1;
    case 0xF2000000u: return memmove_host;
    case 0xF2000001u: return memset_host;
    case 0xF2000002u: return counter_host;
    case 0xF2000003u: return frequency_host;
    case 0xF2000004u: return ci_sqrt; case 0xF2000005u: return ci_cos; case 0xF2000006u: return ci_sin;
    case 0xF2000007u: return ci_tan; case 0xF2000008u: return ci_atan; case 0xF2000009u: return ci_pow;
    }
    return NULL;
}

/* The state of FMOD's reverb: everything moves or nothing does (tests/test_bs2_reverb.c takes the reverb alone apart). */
static uint32_t reverbs;
static void reverb(uint32_t u)
{
    static const uint32_t targets[][2] = { { 0x294, 0x2a4 }, { 0x290, 0x2b4 }, { 0x10, 0x20 }, { 0x27c, 0x28c }, { 0x2b8, 0x2c8 } };
    const uint32_t s = u + 0x12Cu, ring[][4] = { { 0x43c, 0x4c0, 1, 0x4bc }, { 0x510, 0x550, 1, 0x54c }, { 0x574, 0x594, 1, 0x58c }, { 0x578, 0x598, 1, 0x590 }, { 0x2d4, 0x39c, 8, 0x374 } };
    const int moving = !below(3);
    for (uint32_t i = 0; i < 0x5ac; i += 4) put(s + i, number(0.2f));
    MEM32(s) = HEAP; MEM32(s + 4) = BUFFERS + BUFFER * 12u; MEM32(s + 8) = below(2) ? 256 : 128; MEM32(s + 0x1f4) = SCRATCH; MEM32(s + 0x1f8) = SCRATCH + 0x40u;
    uint32_t next = RINGS;
    for (unsigned k = 0; k < 5; ++k) for (uint32_t j = 0; j < ring[k][2]; ++j) {
        const uint32_t size = 1u << (4 + below(6));
        MEM32(s + ring[k][0] + 4u * j) = next; MEM32(s + ring[k][1] + 4u * j) = size - 1u; MEM32(s + ring[k][3] + 4u * j) = size; next += 4u * size;
    }
    for (uint32_t a = 0x314; a < 0x354; a += 4) MEM32(s + a) = below(2000);
    for (uint32_t a = 0x3bc; a < 0x43c; a += 4) MEM32(s + a) = below(16);
    for (uint32_t a = 0x468; a < 0x4b0; a += 4) MEM32(s + a) = below(2000);
    for (uint32_t a = 0x554; a < 0x574; a += 4) MEM32(s + a) = below(64);
    for (uint32_t a = 0x59c; a < 0x5ac; a += 4) MEM32(s + a) = below(64);
    MEM32(s + 0x4c4) = below(64); MEM32(s + 0x2d0) = 8;
    if (!moving) {
        for (uint32_t j = 0; j < 9; ++j) MEM32(s + 0x48c + 4u * j) = MEM32(s + 0x468 + 4u * j);
        for (uint32_t j = 0; j < 8; ++j) {
            MEM32(s + 0x334 + 4u * j) = MEM32(s + 0x314 + 4u * j); MEM32(s + 0x23c + 4u * j) = MEM32(s + 0x1fc + 4u * j); MEM32(s + 0xd4 + 4u * j) = MEM32(s + 0x4c + 4u * j);
        }
        for (int k = 0; k < 5; ++k) MEM32(s + targets[k][1]) = MEM32(s + targets[k][0]);
    }
    put(u + 0x760, 0.0f); MEM32(u + 0x764) = below(1000); MEM32(u + 0x768) = 0xFFFFu;
    if (!below(3)) MEM32(u + 0x24) = 0;                                                     /* no channel wants it: it is reset */
    MEM32(u + 144) = 0x10F9C397u; ++reverbs;
}
static uint32_t unit_at(uint32_t i) { return UNITS + UNIT * i; }
static uint32_t units, low_passes, profiled;
static void graph(void)
{
    memset(GPTR(OBJ), 0, BUFFERS - OBJ);
    for (uint32_t i = 0; i < (OBJ_SIZE - (BUFFERS - OBJ)) / 4u; ++i) put(BUFFERS + 4u * i, number(1.0f));
    const uint32_t ch = (const uint32_t[]){ 1, 2, 2, 6 }[below(4)], n = 1 + below(below(2) ? 256 : 9);
    const int profile = !below(4);
    profiled += profile;
    MEM32(CLASS + 4) = 0x10FCD576u;
    MEM32(SYSTEM + 28) = profile ? 0x20u : 0; MEM32(SYSTEM + 1320) = 256;
    MEM32(SYSTEM + 1328) = BUFFERS; MEM32(SYSTEM + 1332) = BUFFERS + BUFFER;
    const uint32_t tick = 100 + below(5);
    units = 1 + below(MOST);
    int one_reverb = below(2);
    for (uint32_t i = 0; i < units; ++i) {
        const uint32_t u = unit_at(i), head = u + 44;
        MEM32(u) = CLASS; MEM32(u + 20) = SYSTEM; MEM32(u + 28) = u; MEM32(head) = MEM32(head + 4) = head;
        for (uint32_t a = 0x120; a < 0x250; a += 4) put(u + a, number(0.4f));
        MEM32(u + 0x24) = below(8) ? 0xFFFFu : rnd() & 0xFFFFu;
        MEM32(u + 268) = below(12) ? tick - 1 : tick;                                       /* done already in this tick */
        MEM32(u + 272) = (below(10) ? 2u : 0) | (below(12) ? 0 : 0x100u) | (below(12) ? 0 : 8u);
        MEM32(u + 284) = MEM32(u + 288) = MEM32(u + 292) = MEM32(u + 296) = 0;
        MEM32(u + 260) = below(3) ? 0 : BUFFERS + BUFFER * (2 + i);
        if (MEM32(u + 260)) MEM32(u + 296) = ch;
        MEM32(u + 208) = below(4) ? below(8) : 5; MEM32(u + 128) = below(10) ? 0 : ch;
        MEM32(u + 0x300) = 0;
        switch (below(5)) {
        case 0: MEM32(u + 144) = CALLBACK; break;
        case 1: MEM32(u + 144) = CALLBACK + 1; break;
        case 2: case 3:                                                                     /* low pass with settled coefficients */
            if (MEM32(u + 260) || below(2)) {
                MEM32(u + 144) = 0x10FA7CC5u; ++low_passes;
                put(u + 0x12c, 5000.0f); put(u + 0x130, 5000.0f); put(u + 0x134, 1.0f); put(u + 0x138, 1.0f); put(u + 0x23c, 1.0f + (float)below(3));
            }
            break;
        case 4: if (one_reverb) { one_reverb = 0; reverb(u); }
        }
    }
    for (uint32_t i = 1; i < units; ++i) {                                                  /* every unit feeds one with a smaller number */
        const uint32_t to = unit_at(below(i)), node = NODES + 32 * i, join = JOINS + JOIN * i, head = to + 44, last = MEM32(head + 4);
        MEM32(node) = head; MEM32(node + 4) = last; MEM32(node + 8) = join; MEM32(last) = node; MEM32(head + 4) = node;
        ++MEM32(to + 68); MEM32(unit_at(i) + 72) = 1 + !below(5);
        MEM16(join + 36) = (uint16_t)ch; MEM16(join + 38) = (uint16_t)ch;
        for (uint32_t r = 0; r < 16; ++r) for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t row = ROWS + 0xC00u * i + 64u * (r + 16u * k);
            MEM32(join + 40 + 64 * k + 4 * r) = row;
            for (uint32_t c = 0; c < 16; ++c) put(row + 4 * c, below(3) ? number(1.0f) : r == c ? 1.0f : 0.0f);
        }
        MEM32(join + 232) = unit_at(i);
        MEM16(join + 240) = (uint16_t)(below(2) ? 0 : 1 + below(64)); MEM16(join + 242) = (uint16_t)below(2); put(join + 244, below(2) ? 1.0f : number(1.0f));
    }
    if (!below(3)) { const uint32_t u = unit_at(below(units)); MEM32(u + 284) = BUFFERS + BUFFER * 11; MEM32(u + 292) = 64 + below(300); MEM32(u + 288) = below(64); }
    MEM32(OUT) = 0; MEM32(OUT + 4) = n; MEM32(OUT + 8) = 0;
    g_eax = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = below(2);
    for (int i = 0; i < 8; ++i) { g_xmm[i].u64[0] = rnd(); g_xmm[i].u64[1] = rnd(); }
    g_esp = STACK + STACK_SIZE - 0x200;
    MEM32(g_fs_base) = STACK + STACK_SIZE - 0x40;
    const uint32_t arg[8] = { 0x10FCB000u, BUFFERS + BUFFER * 13, OUT, OUT + 4, ch, OUT + 8, 2, tick };
    memcpy(GPTR(g_esp), arg, sizeof arg);
    g_ecx = unit_at(0);
}
static const struct { uint32_t va, bits[2], bytes; } mix_constants[] = {
    { 0x1145B368u, { 0x3F000000u }, 4 }, { 0x11462420u, { 0, 0x3FE00000u }, 8 }, { 0x114666B0u, { 0xE0000000u, 0x3F1A36E2u }, 8 },
    { 0x11476000u, { 0, 0x408F4000u }, 8 }, { 0x11481F80u, { 0x40000000u }, 4 }, { 0x115488F8u, { 0x80000000u, 0x3FEBE76Cu }, 8 },
    { 0x11548900u, { 0, 0x3FDF5C29u }, 8 }, { 0x11548908u, { 0, 0xBFDF5C29u }, 8 }, { 0x11548910u, { 0x80000000u, 0xBFEBE76Cu }, 8 },
    { 0x11548918u, { 0x80000000u, 0x3FE69FBEu }, 8 }, { 0x1154A630u, { 0x46ABE000u }, 4 }, { 0x1154C740u, { 0x80000000u, 0xBFE69FBEu }, 8 },
    { 0x1154D130u, { 0xA0000000u, 0x3CD203AFu }, 8 }, { 0x116E0B88u, { 0x1E3CE508u }, 4 },
};
static int beside(void) { mix_mode = 1; return void_bs2_offlock(MIX); }

/* a sound released during the mix that played it waits for the end of that mix, and for nothing else (void_bs2_mix_wait) */
static int part_stop, part_let;
static void *mix_beside(void *arg)
{
    void_bs2_mix_begin();
    __atomic_store_n(&part_stop, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&part_let, __ATOMIC_ACQUIRE)) sched_yield();
    for (int i = 0; i < 50; ++i) sched_yield();
    if (arg) void_bs2_mix_end();
    return NULL;
}
static int wait_case(int ends, int stopped, int own)
{
    pthread_t t = { 0 };
    const int was = away;
    part_stop = part_let = 0;
    if (own) void_bs2_mix_begin();
    else {
        if (pthread_create(&t, NULL, mix_beside, ends ? &part_let : NULL)) return 1;
        while (!__atomic_load_n(&part_stop, __ATOMIC_ACQUIRE)) sched_yield();
    }
    if (stopped) void_bs2_channel_stopped();
    __atomic_store_n(&part_let, 1, __ATOMIC_RELEASE);
    const uint32_t late = waits_late, count = waits;
    void_bs2_mix_wait();
    const int waited = waits != count, bad = !owned || waited != (stopped && !own) || (waited && ends && mixing) || waits_late - late != (uint32_t)(waited && !ends) || away - was != waited;
    if (!own) pthread_join(t, NULL);
    if (own || !ends) void_bs2_mix_end();
    void_bs2_mix_wait();                                                                    /* no mix: at once */
    if (bad || mixing || waits != count + (uint32_t)waited) { fprintf(stderr, "wait for the mix: ends %d stopped %d own %d: waited %d late %u, gave away %d\n", ends, stopped, own, waited, waits_late - late, away - was); return 1; }
    return 0;
}

int main(int argc, char **argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 1000;
    const unsigned seed = argc > 2 ? (unsigned)atoi(argv[2]) : 1u;
    rng_state ^= seed * 0x9E3779B9u;
    setenv("BIOSHOCK_FMOD_NATIVE", seed & 1u ? "1" : "0", 1);                               /* with and without the ports inside the copy */
    free_edx = 1;
    lifted_reserve();
    g_fs_base = TIB; MEM32(TIB) = 0xFFFFFFFFu;
    for (unsigned i = 0; i < sizeof mix_constants / sizeof *mix_constants; ++i) memcpy(GPTR(mix_constants[i].va), mix_constants[i].bits, mix_constants[i].bytes);
    MEM32(0x114463A4) = 0xF2000000u; MEM32(0x114465CC) = 0xF2000000u; MEM32(0x11446644) = 0xF2000001u;
    MEM32(0x114462C8) = 0xF2000002u; MEM32(0x11446164) = 0xF2000003u;                       /* QueryPerformanceCounter, Frequency */
    MEM32(0x114463D0) = 0xF2000004u; MEM32(0x114463C4) = 0xF2000005u; MEM32(0x114463C8) = 0xF2000006u;
    MEM32(0x114463FC) = 0xF2000007u; MEM32(0x114463DC) = 0xF2000008u; MEM32(0x114463F0) = 0xF2000009u;
    MEM32(0x116DD9BC) = SYSTEM;
    area_add(GPTR(0x116E0B88u), 4, 0);                                                      /* the bias against denormals changes its sign */
    area_add(GPTR(OBJ), OBJ_SIZE, 0); area_add(GPTR(STACK), STACK_SIZE, STACK); area_add(&ticks, sizeof ticks, 0);
    unsigned total = 0;
    void_bs2_channel_stopped(); void_bs2_mix_wait();
    if (waits) { fprintf(stderr, "waited without a mix\n"); return 1; }
    for (int i = 0; i < 12; ++i) if (wait_case(i % 5 != 4, i % 3 != 2, i % 4 == 3)) return 1;
    MEM32(OBJ) = 0x15u; void_bs2_unit_or(OBJ, 0x102u); void_bs2_unit_and(OBJ, 0xFFFFFFFBu);
    if (MEM32(OBJ) != 0x113u) { fprintf(stderr, "flag word %08X\n", MEM32(OBJ)); return 1; }
    for (int i = 0; i < rounds; ++i) {
        graph(); total += units;
        if (!same_result("mix beside the machine", beside, sub_10F98760)) { fprintf(stderr, "refused\n"); return 1; }
        if (!owned || copies[MIX][0].busy) { fprintf(stderr, "not given back\n"); return 1; }
    }
    const uint64_t out = ways_out;
    const unsigned walked = unlisted;
    /* compare mode: equal blocks are counted, a block with a way out keeps the copy's result */
    mix_mode = 2;
    for (int i = 0; i < rounds / 2; ++i) {
        graph();
        const int alone = below(3);
        if (alone) { MEM32(SYSTEM + 28) = 0; for (uint32_t u = 0; u < units; ++u) if (MEM32(unit_at(u) + 144) >= CALLBACK) MEM32(unit_at(u) + 144) = 0; }
        const int was = away;
        if (!void_bs2_offlock(MIX) || !owned || was != away) { fprintf(stderr, "compare mode gave the machine away\n"); return 1; }
        if (bad_logged) return 1;
    }
    ways_log();
    printf("mix: %d blocks, %u units, %u low passes, %u reverbs, %u with the profile clock, %llu ways back (%u callbacks, %u roots and the like, %u allocations); compare mode %d blocks, none different; ports %s\n", rounds, total, low_passes, reverbs, profiled,
           (unsigned long long)out, walked, maths, allocations, rounds / 2, seed & 1u ? "on" : "off");
    return 0;
}
