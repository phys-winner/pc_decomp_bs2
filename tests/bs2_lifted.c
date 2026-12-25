/* The lifted side of a differential test (ARM64, also under qemu-aarch64): lifted.inc of tests/bs2_lifted.py with the
 * guest globals. The other side and the test live in their own source (bs2_lifted.h). */
#define _GNU_SOURCE
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr = 0x1F80;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_cur_func, g_backedges, g_fs_base;
uint64_t g_mm[8], g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp = 128, g_fp_top, void_fpu_cmp = 1;
uint16_t g_fpu_cw = 0x27f, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
xmm_t g_xmm[8];
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
void (*recomp_yield_hook)(void), (*recomp_spin_hook)(void);

__thread int void_no_loop_yield;
void (*lifted_stub_hook)(uint32_t va);      /* a test that only asks whether the lifted code gets here */
void lifted_stub(uint32_t va) { if (lifted_stub_hook) lifted_stub_hook(va); fprintf(stderr, "stub %08X reached\n", va); abort(); }
void (*lifted_host_lookup(uint32_t va))(void);
#include "lifted.inc"

void (*lifted_find(uint32_t va))(void)
{
    unsigned lo = 0, hi = sizeof lifted_table / sizeof *lifted_table;
    while (lo < hi) {
        const unsigned at = (lo + hi) / 2;
        if (lifted_table[at].va == va) return lifted_table[at].fn;
        if (lifted_table[at].va < va) lo = at + 1; else hi = at;
    }
    return NULL;
}
recomp_func_t recomp_lookup(uint32_t va)
{
    recomp_func_t fn = lifted_host_lookup(va);
    if (!fn) fn = lifted_find(va);
    if (!fn && lifted_stub_hook) lifted_stub_hook(va);
    if (!fn) { fprintf(stderr, "call of %08X from %08X\n", va, g_cur_func); abort(); }
    return fn;
}
recomp_func_t void_resolve_site(recomp_icache_t *site, uint32_t va) { site->fn = recomp_lookup(va); site->key = ~va; return site->fn; }
void recomp_dispatch(uint32_t va) { recomp_lookup(va)(); }
void void_lift_trap(uint32_t va, const char *why) { fprintf(stderr, "trap %08X %s\n", va, why); abort(); }

void lifted_reserve(void)
{
    void *at = mmap((void *)VOID_GUEST_BASE, VOID_GUEST_SPAN, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    if (at != (void *)VOID_GUEST_BASE) { perror("guest window"); exit(2); }
}
