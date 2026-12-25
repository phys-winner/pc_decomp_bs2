/* Forced include of the sources tools/state_locals.py rewrote. A file starts in locals mode; a body that keeps the
 * globals is enclosed in guest_mode_globals.h / guest_mode_locals.h. */
#ifndef GUEST_LOCALS_PREFIX_H
#define GUEST_LOCALS_PREFIX_H
#ifndef RC_SEPARATE_STATE           /* a source with a huge body (tools/state_rewrite.py) */
#define VOID_GUEST_STRUCT
#endif
#include "guest_state_prefix.h"
#if defined(RECOMP_LOCAL_REGS) || defined(RECOMP_PLAIN_MEMORY) || defined(RECOMP_TRACE) || !defined(RECOMP_X87_WINDOW)
#error "tools/state_locals.py replaces these profiles"
#endif
_Static_assert(VOID_GUEST_BASE == 0x2000000000ull, "a host pointer's low half must be the guest address");

/* Guest memory as ordinary, possibly unaligned objects. */
typedef uint8_t  __attribute__((may_alias)) rc_u8;
typedef uint16_t __attribute__((may_alias, aligned(1))) rc_u16;
typedef uint32_t __attribute__((may_alias, aligned(1))) rc_u32;
typedef uint64_t __attribute__((may_alias, aligned(1))) rc_u64;
typedef float    __attribute__((may_alias, aligned(1))) rc_f32;
typedef double   __attribute__((may_alias, aligned(1))) rc_f64;

/* The same address in the form the compiler folds best: for an access with a displacement an ORR it cannot merge with the
 * displacement (it would build base + displacement as a fresh 64-bit constant each time); for one without, base + index. */
#define RC_PTR(va) ({ uint8_t *_h; __asm__("orr %0, %1, #0x2000000000" : "=r"(_h) : "r"((uint64_t)(uint32_t)(va))); _h; })
#define RC_PTR0(va) ((uint8_t *)(uintptr_t)VOID_GUEST_BASE + (uint32_t)(va))
/* base: any 32-bit guest expression. disp: a small signed constant. The 32-bit sum of the original wraps at 4 GB; this
 * one does not. They differ only when the sum leaves the window by less than 64 KiB: the original address is then in
 * the first or the last 64 KiB of the window and this one in the guard beside it (void_guest_reserve): both fault. */
#define RC_AT(base, disp) (RC_PTR(base) + (disp))

/* Macros: a union that crosses a function, even an inlined one, is split into two 64-bit halves. */
#define rc_xmm_ld(p) ({ xmm_t _in; memcpy(&_in, (p), 16); _in; })
#define rc_xmm_st(p, v) ({ xmm_t _out = (v); memcpy((p), &_out, 16); (void)0; })

/* lift32_clear_c1 on a local copy of the compare result. */
static inline __attribute__((always_inline)) void rc_clear_c1(int *cmp) { if (*cmp >= 0x10000) *cmp &= ~0x200; }
static inline __attribute__((always_inline)) void rc_shadow_sign(int *cmp, int64_t *slot, unsigned absolute)
{
    rc_clear_c1(cmp);
    int64_t s = *slot;
    if (s != INT64_MIN && (!absolute || s < 0)) *slot = -s;
}
#ifdef RC_REGISTERS
#include "guest_registers.h"
#endif
#include "guest_mode_locals.h"
#endif
