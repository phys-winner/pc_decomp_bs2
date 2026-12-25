/* Packed SSE operations as NEON (tools/packed_sse.py writes the calls). Per lane the same operation as the lifter's text.
 * Macros for the reason given at rc_xmm_ld. */
#ifndef GUEST_PACKED_H
#define GUEST_PACKED_H
#include <arm_neon.h>
#define RC_AS(type, x) ({ __typeof__(x) _as = (x); type _to; memcpy(&_to, &_as, 16); _to; })
#define rc_f4(x) RC_AS(float32x4_t, x)
#define rc_u4(x) RC_AS(uint32x4_t, x)
#define rc_x4(v) RC_AS(xmm_t, v)
#define RC_PS(op, d, s) ({ float32x4_t _d4 = rc_f4(d), _s4 = rc_f4(s); rc_x4(op); })
#define RC_BITS(op, d, s) ({ uint32x4_t _d4 = rc_u4(d), _s4 = rc_u4(s); rc_x4(op); })
#define rc_addps(d, s) RC_PS(vaddq_f32(_d4, _s4), d, s)
#define rc_subps(d, s) RC_PS(vsubq_f32(_d4, _s4), d, s)
#define rc_mulps(d, s) RC_PS(vmulq_f32(_d4, _s4), d, s)
/* The second operand whenever the compare is false (equal zeros, NaN): sse_minf, sse_maxf. */
#define rc_minps(d, s) RC_PS(vbslq_f32(vcltq_f32(_d4, _s4), _d4, _s4), d, s)
#define rc_maxps(d, s) RC_PS(vbslq_f32(vcgtq_f32(_d4, _s4), _d4, _s4), d, s)
#define rc_andps(d, s) RC_BITS(vandq_u32(_d4, _s4), d, s)
#define rc_orps(d, s) RC_BITS(vorrq_u32(_d4, _s4), d, s)
#define rc_xorps(d, s) RC_BITS(veorq_u32(_d4, _s4), d, s)
#define rc_andnps(d, s) RC_BITS(vbicq_u32(_s4, _d4), d, s)      /* ~d & s */
#define rc_cmpeqps(d, s) RC_PS(vceqq_f32(_d4, _s4), d, s)
#define rc_cmpltps(d, s) RC_PS(vcltq_f32(_d4, _s4), d, s)
#define rc_cmpleps(d, s) RC_PS(vcleq_f32(_d4, _s4), d, s)
#define rc_cmpneqps(d, s) RC_PS(vmvnq_u32(vceqq_f32(_d4, _s4)), d, s)
#define rc_cmpnltps(d, s) RC_PS(vmvnq_u32(vcltq_f32(_d4, _s4)), d, s)
#define rc_cmpnleps(d, s) RC_PS(vmvnq_u32(vcleq_f32(_d4, _s4)), d, s)
#define rc_shuffle(d, s, i, j, k, l) RC_PS(__builtin_shufflevector(_d4, _s4, i, j, k, l), d, s)
#define rc_movmskps(x) vaddvq_u32(vshlq_u32(vshrq_n_u32(rc_u4(x), 31), (int32x4_t){0, 1, 2, 3}))
#endif
