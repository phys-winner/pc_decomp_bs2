/* Register interface of the bodies tools/state_rewrite.py rewrote with --state-registers (included by
 * guest_locals_prefix.h and by android/host/guest_registers.inc).
 *
 *     rc_ret sub_X(sp, eax, edx, ecx[, site])       x0..x3 (x4)  ->  x0..x3
 *
 * esp crosses as a host pointer. An argument the callee does not read and a result nobody reads are left undefined
 * (RC_ANY), so they cost nothing. Every other unit of the guest state still crosses in the globals.
 * `sub_X_v` is the entry for everybody who only knows the globals (dispatcher, host, bodies that kept them). */
#ifndef GUEST_REGISTERS_H
#define GUEST_REGISTERS_H
#include "recomp_types.h"

/* Four integer results in x0..x3; otherwise the ordinary AArch64 convention. */
#define RC_CC __attribute__((swiftcall))
typedef struct { uint8_t *sp; uint64_t r_eax, r_edx, r_ecx; } rc_ret;     /* eax ... are macros */
typedef struct rc_site rc_site;
typedef rc_ret (RC_CC *rc_fn)(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site);
/* One indirect call site: the cache of recomp_types.h plus the same target behind the register interface. */
struct rc_site {
    recomp_icache_t ic;
    rc_fn fast;                 /* valid while ic.key is set */
    uint32_t wanted;            /* the target void_site_miss resolves */
    uint32_t self;              /* the calling body, for logs and traps */
};
_Static_assert(sizeof(rc_site) == 32, "two sites per cache line");
rc_ret RC_CC void_site_miss(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site);

#define RC_ANY ({ uint32_t _any; _any; })       /* needs -no-enable-noundef-analysis */
#define RC_RESULT(a, d, c) ((rc_ret){l_sp, (a), (d), (c)})

/* The control-flow shapes are those of guest_mode_locals.h (profile hash). */
#define RC_RCALL(func, EAX, EDX, ECX, PRE, POST) do { \
    RC_PUSH32(RECOMP_RETADDR); PRE \
    rc_ret _r = func(l_sp, EAX, EDX, ECX); \
    l_sp = _r.sp; POST \
    (void)((0 && 0) ? (void)0 : (void)0); \
} while (0)
#define RC_RSITE(va, caller) ({ const uint32_t _site_va = (va); \
    __builtin_expect(1 && _ic.ic.key == ~_site_va, 1) ? _ic.fast : (_ic.wanted = _site_va, void_site_miss); })
#define RC_RICALL(target_va, caller, EAX, EDX, ECX, PRE, POST) do { \
    static rc_site _ic = { .self = (caller) }; \
    uint32_t _va = (uint32_t)(target_va); \
    l_sp -= 4; *(rc_u32 *)l_sp = RECOMP_RETADDR; PRE \
    rc_fn _fn = RC_RSITE(_va, caller); \
    do { } while (0); \
    rc_ret _r = _fn(l_sp, EAX, EDX, ECX, &_ic); \
    l_sp = _r.sp; POST \
    (void)((0 && 0) ? (void)0 : (void)0); \
} while (0)
/* Tail jumps. A known body: a real jump, `__attribute__((musttail)) return func(...)` follows (a plain call and return
 * would stay one when the compiler merges the returns). The others: `return _t;` follows. */
#define RC_RTAIL(PRE) \
    do { \
        if (1 != 0) { (void)((1 && 1 == 1) ? (void)0 : (void)0); PRE } \
    } while (0)
#define RC_GTAIL(func, PRE) \
    rc_ret _t; \
    do { \
        if (1 != 0) { (void)((1 && 1 == 1) ? (void)0 : (void)0); g_esp = esp; PRE func(); \
            _t = (rc_ret){RC_PTR(g_esp), g_eax, g_edx, g_ecx}; } \
    } while (0)
#define RC_RITAIL(target_va, caller, EAX, EDX, ECX, PRE) \
    static rc_site _ic = { .self = (caller) }; \
    rc_ret _t; \
    uint32_t _va = (uint32_t)(target_va); \
    do { \
        PRE \
        _t = RC_RESULT(EAX, EDX, ECX); \
        if (_va != RECOMP_RETADDR) { \
            rc_fn _fn = RC_RSITE(_va, caller); \
            _t = _fn(l_sp, EAX, EDX, ECX, &_ic); \
        } \
    } while (0)

/* sub_X_v: 16 bytes in a section of its own. `enter` moves the globals into the registers, calls x16 and moves the
 * results back; the last word lets void_site_miss go straight to the body. */
#define RC_WRAPPER(name, enter) __asm__( \
    ".pushsection rcwrap,\"ax\",@progbits\n.p2align 2\n.globl " #name "_v\n.hidden " #name "_v\n.type " #name "_v,@function\n" \
    #name "_v:\nadrp x16, " #name "\nadd x16, x16, :lo12:" #name "\nb " #enter "\n.word " #name " - " #name "_v\n" \
    ".size " #name "_v, 16\n.popsection\n")
#endif
