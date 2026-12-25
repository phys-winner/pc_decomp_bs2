/* The bridges between the register interface of the rewritten bodies (runtime/guest_registers.h) and the globals.
 * Part of core.c: void_site_miss reads the tables of callsite_cache.inc. */

static inline __attribute__((always_inline)) void site_publish(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, const rc_site *site)
{
    g_esp = (uint32_t)(uintptr_t)sp;
    g_eax = a;
    g_edx = d;
    g_ecx = c;
    g_cur_func = site->self;
}

static inline __attribute__((always_inline)) rc_ret site_results(void)
{
    return (rc_ret){(uint8_t *)(uintptr_t)(VOID_GUEST_BASE | g_esp), g_eax, g_edx, g_ecx};
}

/* A target that knows only the globals: host functions and the few bodies that kept them. */
static __attribute__((noinline)) rc_ret RC_CC site_call_global(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site,
                                                               recomp_func_t fn)
{
    site_publish(sp, a, d, c, site);
    fn();
    return site_results();
}

/* rc_site.fast of such a target. */
static rc_ret RC_CC site_global(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site)
{
    site_publish(sp, a, d, c, site);
    site->ic.fn();
    return site_results();
}

static inline __attribute__((always_inline)) rc_fn site_body(recomp_func_t fn)
{
    const intptr_t body = site_body_offset(fn);
    return body ? (rc_fn)(uintptr_t)(__start_rcwrap + body) : NULL;
}

/* A target this site has not seen, or after a flush. The globals are published first: the resolver may load a delay DLL,
 * whose DllMain runs below esp, and its traps print them. */
static __attribute__((noinline)) rc_ret RC_CC site_resolve(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site)
{
    const uint32_t va = site->wanted;
    site_publish(sp, a, d, c, site);
    recomp_func_t fn = void_resolve_site(&site->ic, va);
    rc_fn body = site_body(fn);
    if (site->ic.key == ~va) site->fast = body ? body : site_global;
    return body ? body(sp, a, d, c, site) : site_call_global(sp, a, d, c, site, fn);
}

/* The inline key did not match: the hits of void_resolve_site for a site with several targets, then the target. */
rc_ret RC_CC void_site_miss(uint8_t *sp, uint32_t a, uint32_t d, uint32_t c, rc_site *site)
{
    const uint32_t va = site->wanted, fills = site->ic.fills, key = ~va;
    if (__builtin_expect(count_thunks == 0 && va && key && !resolve_diagnostic_va(va), 1)) {
        site_ext *x = NULL;
        if (fills & SITE_EXT) x = &site_exts[fills & SITE_INDEX];
        else if (fills & SITE_SHARED) x = site_shared_line(va);
        if (__builtin_expect(x != NULL, 1)) {
            SITE_NOTE(x);
            const int i = site_find(x, key);
            if (__builtin_expect(i >= 0, 1)) {
                if (fills & SITE_EXT) ++x->hits;
                const int32_t body = x->body[i];
                if (__builtin_expect(body != 0, 1)) return ((rc_fn)(uintptr_t)(__start_rcwrap + body))(sp, a, d, c, site);
                return site_call_global(sp, a, d, c, site, site_function(x->fn[i]));
            }
        }
    }
    return site_resolve(sp, a, d, c, site);
}

/* sub_X_v jumps here with the body in x16: globals -> registers -> body -> globals. Only registers that the body can
 * write and hands back are stored (state_rewrite.py picks the form: eax 1, ecx 2, edx 4); a caller in the old form
 * keeps its value of the others, as with the original. */
#define SITE_FIELD(name) [name] "i"(__builtin_offsetof(struct void_guest_state, name))
#define SITE_ENTER(symbol, ...) \
    __attribute__((naked, visibility("hidden"))) void symbol(void) \
    { \
        __asm__("stp x29, x30, [sp, #-16]!\n mov x29, sp\n adrp x8, void_guest\n add x8, x8, :lo12:void_guest\n" \
                "ldr w0, [x8, %[r_esp]]\n orr x0, x0, #0x2000000000\n ldr w1, [x8, %[r_eax]]\n" \
                "ldr w2, [x8, %[r_edx]]\n ldr w3, [x8, %[r_ecx]]\n blr x16\n" \
                "adrp x8, void_guest\n add x8, x8, :lo12:void_guest\n" \
                "str w0, [x8, %[r_esp]]\n" __VA_ARGS__ \
                "ldp x29, x30, [sp], #16\n ret\n" \
                :: SITE_FIELD(r_esp), SITE_FIELD(r_eax), SITE_FIELD(r_edx), SITE_FIELD(r_ecx)); \
    }
#define SITE_EAX "str w1, [x8, %[r_eax]]\n"
#define SITE_ECX "str w3, [x8, %[r_ecx]]\n"
#define SITE_EDX "str w2, [x8, %[r_edx]]\n"
SITE_ENTER(void_registers_enter_0, "")
SITE_ENTER(void_registers_enter_1, SITE_EAX)
SITE_ENTER(void_registers_enter_2, SITE_ECX)
SITE_ENTER(void_registers_enter_3, SITE_EAX SITE_ECX)
SITE_ENTER(void_registers_enter_4, SITE_EDX)
SITE_ENTER(void_registers_enter_5, SITE_EAX SITE_EDX)
SITE_ENTER(void_registers_enter_6, SITE_ECX SITE_EDX)
SITE_ENTER(void_registers_enter_7, SITE_EAX SITE_ECX SITE_EDX)
