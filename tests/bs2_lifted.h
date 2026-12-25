/* Differential tests of native leaves against the lifted code: the machine state around one call. */
#ifndef BS2_LIFTED_H
#define BS2_LIFTED_H
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void lifted_reserve(void);
void (*lifted_find(uint32_t va))(void);
extern void (*lifted_stub_hook)(uint32_t va);

typedef struct machine {
    uint32_t r[8], flags[4], fs0, mxcsr;
    xmm_t xmm[8];
    int fp_sp, fp_top, fpu_cmp;
    uint16_t tw, cw;
} machine;
static inline machine machine_now(void)
{
    machine m;
    memset(&m, 0, sizeof m);
    const uint32_t r[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    memcpy(m.r, r, sizeof r);
    m.flags[0] = g_flag_k; m.flags[1] = g_flag_a; m.flags[2] = g_flag_b; m.flags[3] = g_flag_cf;
    m.fs0 = MEM32(g_fs_base); m.mxcsr = g_mxcsr;
    memcpy(m.xmm, g_xmm, sizeof m.xmm);
    m.fp_sp = g_fp_sp; m.fp_top = g_fp_top; m.fpu_cmp = void_fpu_cmp; m.tw = g_fpu_tw; m.cw = g_fpu_cw;
    return m;
}
static inline void machine_set(const machine *m)
{
    g_eax = m->r[0]; g_ecx = m->r[1]; g_edx = m->r[2]; g_ebx = m->r[3]; g_esp = m->r[4]; g_ebp = m->r[5]; g_esi = m->r[6]; g_edi = m->r[7];
    g_flag_k = m->flags[0]; g_flag_a = m->flags[1]; g_flag_b = m->flags[2]; g_flag_cf = m->flags[3];
    MEM32(g_fs_base) = m->fs0; g_mxcsr = m->mxcsr;
    memcpy(g_xmm, m->xmm, sizeof m->xmm);
    g_fp_sp = m->fp_sp; g_fp_top = m->fp_top; void_fpu_cmp = m->fpu_cmp; g_fpu_tw = m->tw; g_fpu_cw = m->cw;
}
static inline void machine_print(const char *who, const machine *m)
{
    fprintf(stderr, "%s eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X flags %X %08X %08X %X xmm0 %08X %08X fp %d %d %d %X\n", who,
            m->r[0], m->r[1], m->r[2], m->r[3], m->r[4], m->r[5], m->r[6], m->r[7], m->flags[0], m->flags[1], m->flags[2], m->flags[3],
            m->xmm[0].u32[0], m->xmm[0].u32[1], m->fp_sp, m->fp_top, m->fpu_cmp, m->tw);
}

/* Guest areas (and host memory) that a call may change. A stack area is compared from the final esp upwards. */
typedef struct area { void *at; size_t size; uint32_t stack; uint8_t *before, *first; } area;
static area areas[16];
static int area_count;
static inline void area_add(void *at, size_t size, uint32_t stack_va)
{
    areas[area_count++] = (area){ at, size, stack_va, malloc(size), malloc(size) };
}
static inline void areas_keep(void) { for (int i = 0; i < area_count; ++i) memcpy(areas[i].before, areas[i].at, areas[i].size); }
static inline void areas_first(void) { for (int i = 0; i < area_count; ++i) memcpy(areas[i].first, areas[i].at, areas[i].size); }
static inline void areas_restore(void) { for (int i = 0; i < area_count; ++i) memcpy(areas[i].at, areas[i].before, areas[i].size); }
static inline int areas_differ(int against_before, uint32_t esp)
{
    for (int i = 0; i < area_count; ++i) {
        const uint8_t *want = against_before ? areas[i].before : areas[i].first;
        size_t from = areas[i].stack ? esp - areas[i].stack : 0;
        if (from >= areas[i].size || !memcmp((uint8_t *)areas[i].at + from, want + from, areas[i].size - from)) continue;
        for (size_t k = from; k < areas[i].size; ++k)
            if (((uint8_t *)areas[i].at)[k] != want[k]) {
                fprintf(stderr, "area %d byte +%zX: %02X, expected %02X\n", i, k, ((uint8_t *)areas[i].at)[k], want[k]);
                return 1;
            }
    }
    return 0;
}

/* One case: the native entry on the state at hand, then the lifted function on the same state.
 * Returns 1 taken, 0 refused (then nothing may have changed). */
static int free_edx;     /* edx is what some branch left over and nobody reads it */
static inline int same_result(const char *what, int (*native)(void), void (*lifted)(void))
{
    const machine start = machine_now();
    areas_keep();
    const int taken = native();
    machine got = machine_now();
    if (!taken) {
        if (memcmp(&got, &start, sizeof got) || areas_differ(1, 0)) { fprintf(stderr, "%s: refused with a change\n", what); exit(1); }
        return 0;
    }
    areas_first();
    areas_restore();
    machine_set(&start);
    lifted();
    const machine want = machine_now();
    if (free_edx) got.r[2] = want.r[2];
    if (memcmp(&got, &want, sizeof got) || areas_differ(0, want.r[4])) {
        fprintf(stderr, "%s: different\n", what);
        machine_print("start ", &start); machine_print("native", &got); machine_print("lifted", &want);
        exit(1);
    }
    return 1;
}

/* After a refusal: would the lifted code have managed without one of the stubs (creating an object, asserting)? The state
 * is as before afterwards. */
#include <setjmp.h>
static jmp_buf stub_jump;
static inline void stub_reached(uint32_t va) { (void)va; longjmp(stub_jump, 1); }
static inline int lifted_alone(void (*lifted)(void))
{
    const machine start = machine_now();
    volatile int alone = 0;
    areas_keep();
    lifted_stub_hook = stub_reached;
    if (!setjmp(stub_jump)) { lifted(); alone = 1; }
    lifted_stub_hook = NULL;
    areas_restore();
    machine_set(&start);
    return alone;
}

static uint32_t rng_state = 0x1234567u;
static inline uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5; return rng_state; }
static inline uint32_t below(uint32_t n) { return rnd() % n; }
#endif
