/* No include guard. Names of the bodies tools/state_locals.py rewrote: l_* locals, l_sp and l_bp host pointers.
 * Every macro keeps the control-flow shape (do, if, ?:, &&, comparisons, in this order) of the macro of
 * recomp_types.h it replaces: clang's profile hash covers it, and a different hash would drop the PGO counts. */
#undef eax
#undef ecx
#undef edx
#undef ebx
#undef esp
#undef ebp
#undef esi
#undef edi
#define eax l_eax
#define ecx l_ecx
#define edx l_edx
#define ebx l_ebx
#define esp ((uint32_t)(uintptr_t)l_sp)
#define ebp l_ebp
#define esi l_esi
#define edi l_edi
#undef _fpu_cmp
#define _fpu_cmp void_fpu_cmp      /* a body with a local copy names it l_fpu */
#undef FS_BASE
#define FS_BASE g_fs_base          /* fs:[constant] goes through l_fsp */
#undef MEM8
#undef MEM16
#undef MEM32
#undef MEM64
#undef MEMF
#undef MEMD
#define MEM8(addr)   (*(rc_u8  *)RC_PTR0(addr))
#define MEM16(addr)  (*(rc_u16 *)RC_PTR0(addr))
#define MEM32(addr)  (*(rc_u32 *)RC_PTR0(addr))
#define MEM64(addr)  (*(rc_u64 *)RC_PTR0(addr))
#define MEMF(addr)   (*(rc_f32 *)RC_PTR0(addr))
#define MEMD(addr)   (*(rc_f64 *)RC_PTR0(addr))
/* RC_M32(pointer, displacement): the pointer is l_sp, l_bp or RC_PTR(register expression). */
#define RC_M8(p, d)  (*(rc_u8  *)((p) + (d)))
#define RC_M16(p, d) (*(rc_u16 *)((p) + (d)))
#define RC_M32(p, d) (*(rc_u32 *)((p) + (d)))
#define RC_M64(p, d) (*(rc_u64 *)((p) + (d)))
#define RC_MF(p, d)  (*(rc_f32 *)((p) + (d)))
#define RC_MD(p, d)  (*(rc_f64 *)((p) + (d)))

#define RC_PUSH32(val) do { uint32_t _pv = (uint32_t)(val); l_sp -= 4; *(rc_u32 *)l_sp = _pv; } while (0)
#define RC_DROP32() do { l_sp -= 4; } while (0)     /* a push nobody reads */
#define RC_POP32() ({ uint32_t _v = *(rc_u32 *)l_sp; l_sp += 4; _v; })
#define RC_SP_SET(va) (l_sp = RC_PTR(va))
#define RC_BP_SET(va) (l_bp = RC_PTR(va))

/* The compare result has a local copy in the bodies that never touch the x87 window. */
#undef X87_SET
#undef X87_SET_I64
#undef X87_XCH
#define X87_SET(s, i, v) ((s) = (double)(v), (i) = 0, rc_clear_c1(&l_fpu))
#define X87_SET_I64(s, i, v) do { int64_t _pv = (int64_t)(v); (s) = (double)_pv; (i) = _pv; rc_clear_c1(&l_fpu); } while (0)
#define X87_XCH(a, ai, b, bi) do { double _t = (a); (a) = (b); (b) = _t; int64_t _ti = (ai); (ai) = (bi); (bi) = _ti; rc_clear_c1(&l_fpu); } while (0)

#undef X87_GPUSH
#undef X87_GPOP
#define X87_GPUSH(s, i) do { fp_push(s); g_st_i64[0] = (i); rc_clear_c1(&l_fpu); } while (0)
#define X87_GPOP(s, i) do { (i) = g_st_i64[0]; (s) = fp_pop(); rc_clear_c1(&l_fpu); } while (0)
/* The same in a body that reads the status word through the runtime's helpers: global compare result. */
#undef X87G_SET
#undef X87G_SET_I64
#undef X87G_XCH
#undef X87G_GPUSH
#undef X87G_GPOP
#define X87G_SET(s, i, v) ((s) = (double)(v), (i) = 0, lift32_clear_c1())
#define X87G_SET_I64(s, i, v) do { int64_t _pv = (int64_t)(v); (s) = (double)_pv; (i) = _pv; lift32_clear_c1(); } while (0)
#define X87G_XCH(a, ai, b, bi) do { double _t = (a); (a) = (b); (b) = _t; int64_t _ti = (ai); (ai) = (bi); (bi) = _ti; lift32_clear_c1(); } while (0)
#define X87G_GPUSH(s, i) do { fp_push(s); g_st_i64[0] = (i); } while (0)
#define X87G_GPOP(s, i) do { (i) = g_st_i64[0]; (s) = fp_pop(); } while (0)
#undef RC_EBP
#define RC_EBP ((uint32_t)(uintptr_t)l_bp)

/* A yield: other guest threads run and every global comes back as it was. The locals need no publication; the stack
 * pointer does, because the hook may run a guest call-back of this thread below it. */
#undef RECOMP_BACKEDGE
#define RECOMP_BACKEDGE() do { \
    if (++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; g_esp = esp; recomp_yield_hook(); \
    } } while (0)
/* A body without calls counts in a local (loaded at entry, stored at exit). */
#define RC_BACKEDGE_LOCAL() do { \
    if (++l_edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        g_backedges = 0; g_esp = esp; recomp_yield_hook(); l_edges = g_backedges; \
    } } while (0)

/* Direct call: PRE publishes what the callee may read, POST reloads what it may have changed and is read here. */
#undef RC_CALL
#undef RC_ICALL
#undef RC_TAIL
#undef RC_ITAIL
#define RC_CALL(func, PRE, POST) do { \
    RC_PUSH32(RECOMP_RETADDR); g_esp = esp; PRE \
    func(); \
    l_sp = RC_PTR(g_esp); POST \
    (void)((0 && 0) ? (void)0 : (void)0); \
} while (0)
/* Unknown target. The stack pointer is published before the resolver: it may load a delay DLL, whose DllMain runs below it.
 * The key is ~VA and an empty cache has key 0, so only the VA FFFFFFFF would match an empty one. */
#define RC_SITE(va) ({ static recomp_icache_t _ic; const uint32_t _site_va = (va); \
    __builtin_expect(1 && _ic.key == ~_site_va, 1) ? _ic.fn : void_resolve_site(&_ic, _site_va); })
#define RC_ICALL(target_va, self, PRE, POST) do { \
    uint32_t _va = (uint32_t)(target_va); \
    l_sp -= 4; *(rc_u32 *)l_sp = RECOMP_RETADDR; g_esp = esp; g_cur_func = (self); PRE \
    recomp_func_t _fn = RC_SITE(_va); \
    do { } while (0); \
    _fn(); \
    l_sp = RC_PTR(g_esp); POST \
    (void)((0 && 0) ? (void)0 : (void)0); \
} while (0)
/* Tail jumps: everything the target and this body's callers need is published, the target's own exit does the rest. */
#define RC_TAIL(func, PRE) do { \
    if (1 != 0) { (void)((1 && 1 == 1) ? (void)0 : (void)0); g_esp = esp; PRE func(); } \
} while (0)
#define RC_ITAIL(target_va, self, PRE) do { \
    uint32_t _va = (uint32_t)(target_va); \
    g_cur_func = (self); g_esp = esp; PRE \
    if (_va != RECOMP_RETADDR) { \
        recomp_func_t _fn = RC_SITE(_va); \
        _fn(); \
    } \
} while (0)
