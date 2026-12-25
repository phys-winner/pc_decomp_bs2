/* Actual lifted bodies and native sources are separate translation units. */
#include "host.h"
#include <time.h>
#include <stdarg.h>
#include <assert.h>

uint8_t guest[0x12000000u];
uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_backedges, g_cur_func;
static unsigned clock_reads, log_calls, vm_checks;
void (*recomp_yield_hook)(void);
int void_bs2_crt_leaf(uint32_t);
int void_bs2_checksum_leaf(uint32_t);
int bench_statistics_changed(void);
void sub_10014FB0(void), sub_10014A20(void), sub_100144D0(void), sub_10C71150(void);
void sub_10015320(void) { abort(); }
void sub_100158E6(void) { abort(); }
void sub_10C73730(void) { abort(); }
void sub_10CEA750(void) { abort(); }
void sub_10CEB140(void) { abort(); }
void sub_10CEB1C0(void) { abort(); }
void void_lift_trap(uint32_t a, const char *b) { (void)a; (void)b; abort(); }
recomp_func_t void_resolve_site(recomp_icache_t *site, uint32_t va)
{ (void)site; fprintf(stderr, "unexpected lifted target %08x\n", va); abort(); }
void void_dispatch_add(uint32_t a, void_fn b) { (void)a; (void)b; }
void void_log(const char *fmt, ...) { (void)fmt; ++log_calls; }
uint64_t void_perf_now_ns(void)
{
    struct timespec t;
    ++clock_reads;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}
/* Model memory.c range_access: one state/protection test per 4 KiB page.
 * Volatile metadata prevents the optimizer from proving all pages valid. */
static volatile uint8_t page_state[0x12000], page_protect[0x12000];
int void_vm_readable(uint32_t a, uint32_t n)
{
    ++vm_checks;
    if (!n) return 1;
    uint64_t end = (uint64_t)a + n;
    if (end > sizeof guest) return 0;
    for (uint32_t p = a >> 12; p <= (end - 1) >> 12; ++p)
        if (page_state[p] != 2 || !(page_protect[p] & 1)) return 0;
    return 1;
}
int void_vm_writable(uint32_t a, uint32_t n) { return void_vm_readable(a, n); }

static void measure(const char *name, uint32_t va, void_fn original,
                    uint32_t a, uint32_t b, uint32_t c, unsigned iterations)
{
    enum { STACK = 0x800000 };
    MEM32(STACK + 4) = a; MEM32(STACK + 8) = b; MEM32(STACK + 12) = c;
    g_esp = STACK;
    original();
    uint32_t expected = g_eax;
#ifdef BENCH_EXPECT_FAST
    unsigned clocks_before = clock_reads, logs_before = log_calls, checks_before = vm_checks;
#endif
    g_esp = STACK;
    assert(va == 0x10C71150u ? void_bs2_checksum_leaf(va) : void_bs2_crt_leaf(va));
    assert(g_eax == expected && g_esp == STACK + 4u);
#ifdef BENCH_EXPECT_FAST
    assert(clock_reads == clocks_before && log_calls == logs_before && vm_checks == checks_before);
#endif
    double best[2] = {1e30, 1e30};
    for (unsigned native = 0; native < 2; ++native) {
        for (unsigned repeat = 0; repeat < 5; ++repeat) {
            uint64_t start = void_perf_now_ns();
            for (unsigned i = 0; i < iterations; ++i) {
                g_esp = STACK;
                if (!native) original();
                else if (!(va == 0x10C71150u ? void_bs2_checksum_leaf(va) : void_bs2_crt_leaf(va))) abort();
            }
            double elapsed = (double)(void_perf_now_ns() - start) / iterations;
            if (elapsed < best[native]) best[native] = elapsed;
        }
    }
    printf("%-14s lifted=%9.2f native=%9.2f ns/call eax=%08x\n", name, best[0], best[1], g_eax);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 1;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    if (!fread(GPTR(0x10000000u), 1, 0x2000000u, f)) return 3;
    fclose(f);
    for (unsigned i = 1; i < sizeof page_state; ++i) { page_state[i] = 2; page_protect[i] = 1; }
    setenv("BIOSHOCK_NATIVE_PORTS", "1", 1);
    unsetenv("BIOSHOCK_NATIVE_CRT"); unsetenv("BIOSHOCK_EXECUTION_MODE");
    memset(GPTR(0x10000), 0x55, 4096);
    memcpy(GPTR(0x30000), "abcdefghijklmnopqrstuvwx", 25);
    measure("memcpy16", 0x10014FB0, sub_10014FB0, 0x20000, 0x10000, 16, 2000000);
    measure("memcpy256", 0x10014FB0, sub_10014FB0, 0x20000, 0x10000, 256, 2000000);
    measure("memset64", 0x10014A20, sub_10014A20, 0x20000, 0xAA, 64, 2000000);
    measure("strlen24", 0x100144D0, sub_100144D0, 0x30000, 0, 0, 2000000);
    measure("adler1024", 0x10C71150, sub_10C71150, 1, 0x10000, 1024, 200000);
#ifdef BENCH_EXPECT_FAST
    assert(!bench_statistics_changed());
    puts("PASS: native mode has no clock/log/VM calls or statistics updates; returns match lifted bodies");
#endif
    return 0;
}
