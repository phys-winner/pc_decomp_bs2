/* No include guard. Back to the globals of recomp_types.h / guest_state_prefix.h for one body. */
#undef eax
#undef ecx
#undef edx
#undef ebx
#undef esp
#undef ebp
#undef esi
#undef edi
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define ebx g_ebx
#define esp g_esp
#define ebp g_ebp
#define esi g_esi
#define edi g_edi
#undef _fpu_cmp
#define _fpu_cmp void_fpu_cmp
#undef FS_BASE
#define FS_BASE g_fs_base
#undef MEM8
#undef MEM16
#undef MEM32
#undef MEM64
#undef MEMF
#undef MEMD
#define MEM8(addr)   (*(RECOMP_MEM_QUAL uint8_t  *)RECOMP_MEM_ADDR(addr))
#define MEM16(addr)  (*(RECOMP_MEM_QUAL uint16_t *)RECOMP_MEM_ADDR(addr))
#define MEM32(addr)  (*(RECOMP_MEM_QUAL uint32_t *)RECOMP_MEM_ADDR(addr))
#define MEM64(addr)  (*(RECOMP_MEM_QUAL uint64_t *)RECOMP_MEM_ADDR(addr))
#define MEMF(addr)   (*(RECOMP_MEM_QUAL float    *)RECOMP_MEM_ADDR(addr))
#define MEMD(addr)   (*(RECOMP_MEM_QUAL double   *)RECOMP_MEM_ADDR(addr))
#undef X87_SET
#undef X87_SET_I64
#undef X87_XCH
#define X87_SET(s, i, v) ((s) = (double)(v), (i) = 0, lift32_clear_c1())
#define X87_SET_I64(s, i, v) do { int64_t _pv = (int64_t)(v); (s) = (double)_pv; (i) = _pv; lift32_clear_c1(); } while (0)
#define X87_XCH(a, ai, b, bi) do { double _t = (a); (a) = (b); (b) = _t; int64_t _ti = (ai); (ai) = (bi); (bi) = _ti; lift32_clear_c1(); } while (0)
#undef RECOMP_BACKEDGE
#define RECOMP_BACKEDGE() do { \
    if (++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)
#undef X87_GPUSH
#undef X87_GPOP
#define X87_GPUSH(s, i) do { fp_push(s); g_st_i64[0] = (i); } while (0)
#define X87_GPOP(s, i) do { (i) = g_st_i64[0]; (s) = fp_pop(); } while (0)
