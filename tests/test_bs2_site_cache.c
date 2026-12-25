/* The indirect calls of the register build: void_site_miss (android/host/guest_registers.inc) and void_resolve_site with the lines and the shared
 * table of android/host/callsite_cache.inc. Every call has to reach the function that is registered for its address at that moment, with the
 * caller's registers, whatever mix of targets a site has, across flushes, new registrations and calls in the old form. */
#define RC_REGISTERS 1
#define VOID_GUEST_STRUCT 1
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

_Alignas(64) void_guest_state void_guest;
static int count_thunks = 0;
static struct { uint32_t va; } resolve_cache[16];
static inline uint32_t resolve_slot(uint32_t va) { return va & 15u; }
#define DIAGNOSTIC 0x10CDFA40u
static inline int resolve_diagnostic_va(uint32_t va) { return va == DIAGNOSTIC; }
static unsigned resolved;
#include "../android/host/callsite_cache.inc"
#include "guest_registers.h"
#include "../android/host/guest_registers.inc"

static struct { uint32_t esp, a, d, c, who, self; const void *site; int globals; } seen;
/* 256 bodies with the register interface, 64 that know only the globals. */
#define BODY(n) \
    __attribute__((visibility("hidden"))) rc_ret RC_CC tb_##n(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site) \
    { seen.esp = (uint32_t)(uintptr_t)sp; seen.a = a; seen.d = d; seen.c = c; seen.who = 0x##n; seen.site = site; seen.globals = 0; \
      return (rc_ret){ sp + 4, a + 0x##n, d ^ 0x##n, c - 0x##n }; } \
    RC_WRAPPER(tb_##n, void_registers_enter_7);
#define ROW(h) BODY(h##0) BODY(h##1) BODY(h##2) BODY(h##3) BODY(h##4) BODY(h##5) BODY(h##6) BODY(h##7) BODY(h##8) BODY(h##9) BODY(h##A) BODY(h##B) BODY(h##C) BODY(h##D) BODY(h##E) BODY(h##F)
#define PLAIN(n) \
    static void tg_##n(void) { seen.esp = g_esp; seen.a = g_eax; seen.d = g_edx; seen.c = g_ecx; seen.who = 0x1##n; seen.self = g_cur_func; seen.globals = 1; \
      g_esp += 4; g_eax += 0x1##n; g_edx ^= 0x1##n; g_ecx -= 0x1##n; }
#define ROWP(h) PLAIN(h##0) PLAIN(h##1) PLAIN(h##2) PLAIN(h##3) PLAIN(h##4) PLAIN(h##5) PLAIN(h##6) PLAIN(h##7) PLAIN(h##8) PLAIN(h##9) PLAIN(h##A) PLAIN(h##B) PLAIN(h##C) PLAIN(h##D) PLAIN(h##E) PLAIN(h##F)
ROW(0) ROW(1) ROW(2) ROW(3) ROW(4) ROW(5) ROW(6) ROW(7) ROW(8) ROW(9) ROW(A) ROW(B) ROW(C) ROW(D) ROW(E) ROW(F)
ROWP(0) ROWP(1) ROWP(2) ROWP(3)
extern const uint8_t first_body[] __asm__("tb_00_v") __attribute__((visibility("hidden")));       /* the wrappers lie in the order above */
#define P(n) tg_##n,
#define ROWL(h) P(h##0) P(h##1) P(h##2) P(h##3) P(h##4) P(h##5) P(h##6) P(h##7) P(h##8) P(h##9) P(h##A) P(h##B) P(h##C) P(h##D) P(h##E) P(h##F)
static const recomp_func_t plain[64] = { ROWL(0) ROWL(1) ROWL(2) ROWL(3) };

static uint32_t rng_state = 1;
static uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5; return rng_state; }
static uint32_t below(uint32_t n) { return rnd() % n; }

#define TARGETS 6000u
static struct { uint32_t va, who; } targets[TARGETS];
static recomp_func_t function_of(uint32_t who) { return who < 256u ? (recomp_func_t)(uintptr_t)(first_body + 16u * who) : plain[who - 256u]; }
static void (*far_function)(void);      /* out of reach for the tables' 32-bit distances */
static int find(uint32_t va) { for (uint32_t i = 0; i < TARGETS; ++i) if (targets[i].va == va) return (int)i; return -1; }
static uint32_t wanted_target;
recomp_func_t void_resolve(uint32_t va)
{
    ++resolved;
    const uint32_t i = targets[wanted_target].va == va ? wanted_target : (uint32_t)find(va);
    return targets[i].who == 999u ? far_function : function_of(targets[i].who);
}
void void_log(const char *format, ...) { (void)format; }

#define SITES 400u
static struct { rc_site rc; recomp_icache_t old; uint32_t count, target[300]; } sites[SITES];
static int fail(const char *what, uint32_t s, uint32_t t)
{
    fprintf(stderr, "%s: site %u (%u targets), target %u %08X is %X, reached %X; esp %08X eax %08X edx %08X ecx %08X\n", what, s, sites[s].count, t,
            targets[t].va, targets[t].who, seen.who, seen.esp, seen.a, seen.d, seen.c);
    return 1;
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 200000, seed = argc > 2 ? (unsigned)atoi(argv[2]) : 1;
    rng_state = seed * 2654435761u | 1u;
    if (seed % 5 == 0) setenv("BIOSHOCK_SITE_CACHE", "0", 1);
    /* a function 64 GiB away: mov w0, #999; the caller's words are written by the code below */
    uint32_t *code = mmap((void *)0x3000000000ull, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) return 2;
    const uint64_t to = (uint64_t)(uintptr_t)plain[0];
    code[0] = 0xD2800010u | (uint32_t)(to & 0xFFFFu) << 5; code[1] = 0xF2A00010u | (uint32_t)(to >> 16 & 0xFFFFu) << 5;
    code[2] = 0xF2C00010u | (uint32_t)(to >> 32 & 0xFFFFu) << 5; code[3] = 0xD61F0200u;                          /* br x16 */
    far_function = (void (*)(void))(uintptr_t)code;
    for (uint32_t i = 0; i < TARGETS; ++i) {
        targets[i].va = i == 7 ? DIAGNOSTIC : 0x10900000u + 16u * (i * 97u + below(90));
        targets[i].who = i % 50u == 3u ? 999u : below(320);
    }
    static const uint32_t counts[] = { 1, 1, 2, 3, 4, 5, 6, 9, 30, 100, 300 };
    for (uint32_t s = 0; s < SITES; ++s) {
        sites[s].count = counts[below(sizeof counts / sizeof *counts)];
        sites[s].rc.self = 0x10800000u + s;
        const uint32_t shared = below(2) ? below(TARGETS - 400u) : 100u;                                         /* many sites call the same ones */
        for (uint32_t i = 0; i < sites[s].count; ++i) sites[s].target[i] = below(400) == 0 ? 7u : below(20) ? shared + below(sites[s].count + 20u) : below(TARGETS);
    }
    unsigned calls = 0, flushes = 0, slow = 0, far = 0, diagnostics = 0;
    uint32_t hot = 0;
    for (unsigned r = 0; r < rounds; ++r) {
        if (r % 97u == 0) hot = below(SITES);
        const uint32_t s = below(3) ? hot : below(SITES), t = sites[s].target[below(sites[s].count)], va = targets[t].va;
        if (below(seed % 2 ? 4000 : 80000) == 0) { targets[below(TARGETS)].who = below(320); targets[sites[s].target[0]].who = below(320); icache_flush(); ++flushes; }
        if (below(5000) == 0) count_thunks = 1;
        wanted_target = t;
        const uint32_t esp = 0x30000000u + 4u * below(4096), a = rnd(), d = rnd(), c = rnd(), before = resolved;
        const uint32_t who = targets[t].who == 999u ? 256u : targets[t].who;
        memset(&seen, 0xEE, sizeof seen);
        rc_ret got;
        int inline_hit;
        if (below(8)) {                 /* RC_RICALL */
            rc_site *site = &sites[s].rc;
            inline_hit = site->ic.key == ~va;
            rc_fn fn = inline_hit ? site->fast : (site->wanted = va, void_site_miss);
            g_cur_func = 0; g_esp = 0x11111111u;
            got = fn(GPTR(esp), a, d, c, site);
            if (seen.globals == 1 && seen.self != site->self) return fail("the caller's name", s, t);
        } else {                        /* a body in the old form */
            recomp_icache_t *site = &sites[s].old;
            inline_hit = site->key == ~va;
            recomp_func_t fn = inline_hit ? site->fn : void_resolve_site(site, va);
            g_esp = esp; g_eax = a; g_edx = d; g_ecx = c; g_cur_func = 0;
            fn();
            got = (rc_ret){ GPTR(g_esp), g_eax, g_edx, g_ecx };
        }
        ++calls; slow += resolved != before; far += targets[t].who == 999u; diagnostics += va == DIAGNOSTIC;
        if (seen.who != who) return fail("another function", s, t);
        if (seen.esp != esp || seen.a != a || seen.d != d || seen.c != c) return fail("other registers", s, t);
        if (got.sp != (uint8_t *)GPTR(esp + 4u) || (uint32_t)got.r_eax != a + who || (uint32_t)got.r_edx != (d ^ who) || (uint32_t)got.r_ecx != c - who) return fail("other results", s, t);
        if ((va == DIAGNOSTIC || (count_thunks && !inline_hit)) && resolved == before) return fail("a call that has to pass through void_resolve did not", s, t);
        count_thunks = 0;
    }
    uint32_t lines = 0, entries = 0;
    for (uint32_t i = 0; i < (1u << SITE_TARGET_BITS); ++i) { uint32_t n = 0; for (int k = 0; k < 4; ++k) n += site_targets[i].key[k] != 0; lines += n != 0; entries += n; }
    printf("site cache %d: %u calls right, %u flushes, %u out of reach, %u diagnostic, %u through void_resolve (%.1f %%); %u own lines, %u sites on the shared table (%u targets in %u lines)\n",
           site_cache_mode, calls, flushes, far, diagnostics, slow, 100.0 * slow / calls, site_ext_used, site_shared_used, entries, lines);
    return 0;
}
