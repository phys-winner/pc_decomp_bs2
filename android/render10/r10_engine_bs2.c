/*
 * BioShock 2: leaves of the engine's own renderer (render thread) as native code.
 *
 *   BIOSHOCK_RHI_BINDINGS   10C85D90 / 10C839E0 / 10C84C40: the 20-slot texture binding record that every
 *                           material set-up builds on the stack (constructor, reset, destructor)
 *   BIOSHOCK_RHI_SAMPLERS   10CCE0B0: "set texture + sampler state" (state word, std::map look-up, the D3D10
 *                           sampler cache of FD3D10DynamicRHI, PSSetShaderResources, PSSetSamplers)
 *   BIOSHOCK_RHI_MEMCMP     10D11AA0: the CRT memcmp of the state caches
 *   BIOSHOCK_RHI_DRAW       112A6970 (112A48A0, 112A7DF0): constant buffers, index buffer, topology and DrawIndexed
 *   BIOSHOCK_RHI_STATE      10CCE4B0 (10CCAD80): depth, raster, stencil, blend state, input layout, shader constants
 *   BIOSHOCK_RHI_LEAVES     10C91DF0 (find with a 16 byte key), 10C855C0 / 10C85580 (copy of a shader reference)
 *   BIOSHOCK_RHI_GUID       10A3D550, 10C90000, 10C970D0, 10C90A90, 10C90B80: bits of a shader's GUID
 *   BIOSHOCK_RHI_CONSTANTS  10C98510 / 10C91300 / 10C90C90 (matrices into the constant banks), 10C95590 (texture of a shader)
 *
 * 0 = the lifted code, 1 = native, 2 = both, compared (the lifted result stays).
 * Every native first works out its result without writing anything ("plan"); whatever it does not know
 * (a first use, another vtable, a last reference) returns 0 and the lifted code runs as before.
 */
#include "r10.h"
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#define RHI_POINTER 0x11821160u     /* GDynamicRHI */
#define RHI_VTABLE  0x1160B4DCu     /* FD3D10DynamicRHI: +DC 112A45E0, +248 1129E760, +268 1129EDB0, +298 1129E780 */

void sub_10C85D90(void); void sub_10C839E0(void); void sub_10C84C40(void);
void sub_10CCE0B0(void); void sub_10D11AA0(void);

typedef struct leave_state { uint32_t eax, ecx, edx, esp, fk, fa, fb, fcf; } leave_state;

static int inside;                  /* the lifted twin of a comparison is running */
extern __thread int void_no_loop_yield;
/* The lifted function in place of the native one; no other guest thread may change the state in between. */
static void lifted_twin(void (*lifted)(void))
{
    inside = 1; ++void_no_loop_yield;
    lifted();
    --void_no_loop_yield; inside = 0;
}

static int switch_of(const char *name)
{
    const char *env = getenv(name);
    int mode = env && *env ? atoi(env) : 1;
    if (mode < 0 || mode > 2) mode = 1;
    void_log("[native-ports] %s=%d", name, mode);
    return mode;
}
#define MODE(cell, name) ((cell) >= 0 ? (cell) : ((cell) = switch_of(name)))

static inline void leave(const leave_state *l)
{
    g_eax = l->eax; g_ecx = l->ecx; g_edx = l->edx; g_esp = l->esp;
    g_flag_k = l->fk; g_flag_a = l->fa; g_flag_b = l->fb; g_flag_cf = l->fcf;
}

typedef struct kept_regs { uint32_t ebx, esi, edi, ebp, fs0; } kept_regs;
static inline kept_regs kept_now(void) { return (kept_regs){ g_ebx, g_esi, g_edi, g_ebp, MEM32(g_fs_base) }; }

static int leave_differs(const char *what, const leave_state *l, const kept_regs *k)
{
    const kept_regs n = kept_now();
    if (g_eax == l->eax && g_ecx == l->ecx && g_edx == l->edx && g_esp == l->esp && g_flag_k == l->fk && g_flag_a == l->fa &&
        g_flag_b == l->fb && g_flag_cf == l->fcf && !memcmp(&n, k, sizeof n)) return 0;
    static unsigned logged;
    if (logged++ < 8)
        void_log("[native-ports] %s: registers differ: lifted %08X %08X %08X %08X flags %X %08X %08X %X, native %08X %08X %08X %08X flags %X %08X %08X %X",
                 what, g_eax, g_ecx, g_edx, g_esp, g_flag_k, g_flag_a, g_flag_b, g_flag_cf,
                 l->eax, l->ecx, l->edx, l->esp, l->fk, l->fa, l->fb, l->fcf);
    return 1;
}

typedef struct tally { const char *name; uint64_t calls, different, refused; } tally;
static void tally_log(const tally *t, const char *what)
{
    void_log("[native-ports] %s compare: %llu calls, %llu different, %llu refused%s%s", t->name,
             (unsigned long long)t->calls, (unsigned long long)t->different, (unsigned long long)t->refused, what ? "; not equal: " : "", what ? what : "");
}
/* what: the first check that failed, NULL when all are equal */
static void tally_add(tally *t, const char *what)
{
    t->different += what != NULL;
    if ((++t->calls & 0x3FFFF) == 0x400 || (what && t->different <= 8)) tally_log(t, what);
}
static int refused(tally *t, int mode)      /* the lifted code runs */
{
    if ((++t->refused & 0x3FFFF) == 0x400 && mode == 2) tally_log(t, NULL);
    return 0;
}
#define CHECK(ok, text) do { if (!what && !(ok)) what = (text); } while (0)

static r10_device *device_of(uint32_t rhi)
{
    if (!rhi || MEM32(rhi) != RHI_VTABLE) return NULL;
    r10_object *o = (r10_object *)void_com_host(MEM32(rhi + 8u));
    return o->kind == R10_KIND_DEVICE ? (r10_device *)o : NULL;
}

/* ------------------------------------------------------------------ texture binding record
 * +0 owner, +4 twenty elements of 16 bytes (sixteen of the pixel shader, four of the vertex shader): +0 texture,
 * +4 counted reference, ...; +144/+148 used counts, +14C..+158 constant ranges, +15C/+160 the command context. */
enum { ELEMENTS = 20, RECORD_BYTES = 0x164 };

/* The counted references of the record. Returns how many, or -1 when one of them would go away. */
static inline int record_refs(uint32_t self, uint32_t refs[ELEMENTS])
{
    const uint32_t *p = (const uint32_t *)GPTR(self + 4u);
    uint32x4_t any = vdupq_n_u32(0);
    for (int i = 0; i < ELEMENTS; i += 4) any = vorrq_u32(any, vld4q_u32(p + 4 * i).val[1]);
    if (__builtin_expect(vmaxvq_u32(any) == 0, 1)) return 0;
    const uint32_t rhi = MEM32(RHI_POINTER);
    if (!rhi || MEM32(rhi) != RHI_VTABLE) return -1;
    int n = 0;
    for (int i = 0; i < ELEMENTS; ++i) if (p[4 * i + 1]) refs[n++] = p[4 * i + 1];
    for (int i = 0; i < n; ++i) {
        uint32_t same = 0;
        for (int k = 0; k < n; ++k) same += refs[k] == refs[i];
        if ((int32_t)MEM32(refs[i] - 4u) <= (int32_t)same) return -1;
    }
    return n;
}
static inline void clear_elements(uint32_t self, int textures)
{
    uint32_t *p = (uint32_t *)GPTR(self + 4u);
    if (textures) for (int i = 0; i < ELEMENTS; ++i) { p[4 * i] = 0; p[4 * i + 1] = 0; }
    else for (int i = 0; i < ELEMENTS; ++i) p[4 * i + 1] = 0;
}
static inline void clear_ranges(uint32_t self, int counts)
{
    if (counts) { MEM32(self + 0x144u) = 0; MEM32(self + 0x148u) = 0; }
    MEM32(self + 0x14Cu) = 0xFFFFu; MEM32(self + 0x150u) = 0;
    MEM32(self + 0x154u) = 0xFFFFu; MEM32(self + 0x158u) = 0;
}

static int bindings_mode = -1;
static tally bindings_tally = { "texture binding record", 0, 0, 0 };

/* what: 0 constructor, 1 reset, 2 destructor */
static int bindings(int what, void (*lifted)(void))
{
    const int mode = MODE(bindings_mode, "BIOSHOCK_RHI_BINDINGS");
    if (!mode || inside) return 0;
    const uint32_t self = g_ecx, esp = g_esp;
    uint32_t refs[ELEMENTS], owner = 0, context = 0;
    int n = 0;
    leave_state l = { .edx = g_edx, .fk = FK_CMP };
    if (what == 0) {
        context = MEM32(esp + 4u); owner = MEM32(esp + 8u);
        l.eax = self; l.ecx = MEM32(g_fs_base); l.edx = owner; l.esp = esp + 12u;
        l.fa = l.fb = owner ? 1u : 0u;
    } else {
        owner = what == 1 ? MEM32(self) : 1u;
        if (owner && (n = record_refs(self, refs)) < 0) return refused(&bindings_tally, mode);
        if (n) l.edx = RHI_VTABLE;
        l.esp = esp + 4u;
        if (what == 1) {
            l.eax = owner ? MEM32(self + 4u + 16u * (ELEMENTS - 1) + 4u) : 0xFFFFu;
            l.fa = l.fb = owner ? 1u : 0u;
        } else {
            l.eax = MEM32(self + 8u); l.ecx = MEM32(g_fs_base);
            l.fa = 1u;
        }
    }

    if (__builtin_expect(mode == 2, 0)) {
        uint8_t want[RECORD_BYTES];
        uint32_t left[ELEMENTS];
        memcpy(want, GPTR(self), sizeof want);
#define WANT(o) (*(uint32_t *)(want + (o)))
        if (what == 0) {
            for (int i = 0; i < ELEMENTS; ++i) { WANT(8 + 16 * i) = 0; if (owner) WANT(4 + 16 * i) = 0; }
            WANT(0) = owner; WANT(0x15C) = context; WANT(0x160) = context + 0x2060u;
        }
        if (what == 1 && owner) for (int i = 0; i < ELEMENTS; ++i) WANT(4 + 16 * i) = WANT(8 + 16 * i) = 0;
        if (what != 2) {
            if (owner) WANT(0x144) = WANT(0x148) = 0;
            WANT(0x14C) = WANT(0x154) = 0xFFFFu; WANT(0x150) = WANT(0x158) = 0;
        }
#undef WANT
        for (int i = 0; i < n; ++i) {
            left[i] = MEM32(refs[i] - 4u);
            for (int k = 0; k < n; ++k) left[i] -= refs[k] == refs[i];
        }
        const kept_regs kept = kept_now();
        lifted_twin(lifted);
        const char *what_differs = leave_differs(bindings_tally.name, &l, &kept) ? "registers" : NULL;
        if (memcmp(want, GPTR(self), sizeof want)) what_differs = "record";
        for (int i = 0; i < n; ++i) if (MEM32(refs[i] - 4u) != left[i]) what_differs = "reference count";
        tally_add(&bindings_tally, what_differs);
        return 1;
    }

    for (int i = 0; i < n; ++i) MEM32(refs[i] - 4u) -= 1u;
    if (what == 0) {
        clear_elements(self, owner != 0);
        MEM32(self) = owner; MEM32(self + 0x15Cu) = context; MEM32(self + 0x160u) = context + 0x2060u;
        clear_ranges(self, owner != 0);
    } else if (what == 1) {
        if (owner) clear_elements(self, 1);
        clear_ranges(self, owner != 0);
    }
    leave(&l);
    return 1;
}
int void_bs2_bindings_new(void) { return bindings(0, sub_10C85D90); }
int void_bs2_bindings_reset(void) { return bindings(1, sub_10C839E0); }
int void_bs2_bindings_free(void) { return bindings(2, sub_10C84C40); }

/* ------------------------------------------------------------------ texture + sampler state */
enum { SAMPLER_DESC = 52, SAMPLER_ENTRY = 60 };

static inline int same52(const uint8_t *a, const uint8_t *b)
{
    uint8x16_t d = veorq_u8(vld1q_u8(a), vld1q_u8(b));
    d = vorrq_u8(d, veorq_u8(vld1q_u8(a + 16), vld1q_u8(b + 16)));
    d = vorrq_u8(d, veorq_u8(vld1q_u8(a + 32), vld1q_u8(b + 32)));
    d = vorrq_u8(d, veorq_u8(vld1q_u8(a + 36), vld1q_u8(b + 36)));
    return vmaxvq_u32(vreinterpretq_u32_u8(d)) == 0;
}

/* 1129FE10 up to its hit: the TMap at +194 of the RHI from D3D10_SAMPLER_DESC to the sampler object. One description is
 * in the map once, so the entry found last time for the same state object is the answer whenever it still matches. */
static inline int sampler_of(uint32_t rhi, uint32_t state, uint32_t *sampler)
{
    static struct { uint32_t state, index; } last[64];
    const uint32_t map = rhi + 0x194u, entries = MEM32(map), count = MEM32(map + 4u), slot = (state >> 4) & 63u;
    const uint8_t *desc = (const uint8_t *)GPTR(state);
    if (!entries) return 0;
    if (last[slot].state == state && last[slot].index < count) {
        const uint32_t e = entries + SAMPLER_ENTRY * last[slot].index;
        if (same52((const uint8_t *)GPTR(e + 4u), desc)) { *sampler = MEM32(e + 56u); return 1; }
    }
    const uint32_t hash = MEM32(map + 0xCu), size = MEM32(map + 0x10u);
    if (!hash || !size) return 0;
    uint32_t i = MEM32(hash + 4u * (MEM32(state) & (size - 1u)));
    for (uint32_t steps = 0; i != 0xFFFFFFFFu && steps <= count; ++steps) {
        const uint32_t e = entries + SAMPLER_ENTRY * i;
        if (same52((const uint8_t *)GPTR(e + 4u), desc)) {
            last[slot].state = state; last[slot].index = i;
            *sampler = MEM32(e + 56u);
            return 1;
        }
        i = MEM32(e);
    }
    return 0;
}

static int samplers_mode = -1;
static tally samplers_tally = { "texture and sampler", 0, 0, 0 };

typedef struct texture_plan { uint32_t word, lo, hi, bias_at, bias, texture_slot, slot, view, sampler, state; } texture_plan;
/* address: the three address modes; filter: two bits; flag: sRGB bit */
static int texture_planned(texture_plan *p, uint32_t rhi, uint32_t self, uint32_t slots, const uint32_t address[3], uint32_t filter, uint32_t bias, uint32_t flag, uint32_t texture)
{
    const uint32_t texture_slot = slots & 0xFFFFu, slot = slots >> 16;
    if (texture_slot >= 16u || slot >= 16u || (bias & 0x7FFFFFFFu) > 0x7F800000u) return 0;

    /* 10CCA390: the packed state (address modes, filter, sRGB bit) of the slot */
    const uint32_t word = self + 0x1C8u + 8u * slot;
    const uint32_t lo = (MEM32(word) & ~0x7FFu) | (address[0] & 7u) | (address[1] & 7u) << 3 | (address[2] & 7u) << 6 | (filter & 3u) << 9;
    const uint32_t hi = (MEM32(word + 4u) & ~0x800u) | (flag & 1u) << 11;

    /* 10CCDEB0: std::map from that word to the engine's state object. The nodes found last are kept: nothing but the insertion in 10CCDEB0 and
     * the device's destructor changes the map, so with the same head and size a node is where it was. */
    static struct { uint64_t key; uint32_t node; } known[256];
    static uint32_t known_head, known_size;
    const uint64_t key = (uint64_t)hi << 32 | lo;
    const uint32_t head = MEM32(self + 0x1C0u), size = MEM32(self + 0x1C4u), at = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 56);
    if (__builtin_expect(head != known_head || size != known_size, 0)) { memset(known, 0, sizeof known); known_head = head; known_size = size; }
    uint32_t found = known[at].key == key ? known[at].node : 0;
    if (!found) {
        uint32_t node = MEM32(head + 4u);
        found = head;
        while (!MEM8(node + 0x19u)) {
            const uint64_t k = (uint64_t)MEM32(node + 0x10u) << 32 | MEM32(node + 0xCu);
            if (k >= key) { found = node; node = MEM32(node); }
            else node = MEM32(node + 8u);
        }
        if (found == head) return 0;
    }
    if (((uint64_t)MEM32(found + 0x10u) << 32 | MEM32(found + 0xCu)) != key) return 0;
    known[at].key = key; known[at].node = found;
    const uint32_t state = MEM32(found + 0x14u);
    r10_note(GPTR(found + 0x14u)); r10_note(GPTR(state - 4u));
    uint32_t sampler;
    if (!state || (int32_t)MEM32(state - 4u) < 1 || !sampler_of(rhi, state, &sampler)) return 0;
    if (texture > 8u) r10_note(GPTR(texture));
    *p = (texture_plan){ word, lo, hi, self + 0x248u + 4u * slot, bias, texture_slot, slot, texture == 0 || texture == 8u ? 0 : MEM32(texture + 4u), sampler, state };
    return 1;
}
static inline void texture_commit(r10_device *d, const texture_plan *p)
{
    MEM32(p->word) = p->lo; MEM32(p->word + 4u) = p->hi;
    MEM32(p->bias_at) = p->bias;
    g_xmm[0].u64[0] = p->bias; g_xmm[0].u64[1] = 0;
    r10_ps_bind_texture(d, p->texture_slot, p->view);
    r10_ps_bind_sampler(d, p->slot, p->sampler);
}
/* After the lifted code: the words are there, and binding the same pair again has to be without effect. */
static const char *texture_check(r10_device *d, const texture_plan *p, const char *what)
{
    CHECK(MEM32(p->word) == p->lo && MEM32(p->word + 4u) == p->hi && MEM32(p->bias_at) == p->bias, "state word");
    const void *srv = d->st.ps.srv[p->texture_slot], *smp = d->st.ps.sampler[p->slot];
    const uint32_t top = d->st.ps.srv_max, dirty = d->st.dirty;
    d->st.dirty = 0;
    r10_ps_bind_texture(d, p->texture_slot, p->view);
    r10_ps_bind_sampler(d, p->slot, p->sampler);
    CHECK(srv == d->st.ps.srv[p->texture_slot] && top == d->st.ps.srv_max, "texture");
    CHECK(smp == d->st.ps.sampler[p->slot], "sampler");
    CHECK(!d->st.dirty, "dirty bits");
    d->st.dirty |= dirty;
    return what;
}

int void_bs2_set_texture(void)
{
    const int mode = MODE(samplers_mode, "BIOSHOCK_RHI_SAMPLERS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, rhi = MEM32(RHI_POINTER);
    const uint32_t *arg = (const uint32_t *)GPTR(esp + 4u);
    texture_plan p;
    r10_device *d = device_of(rhi);
    if (!d || !texture_planned(&p, rhi, g_ecx, arg[0], arg + 1, arg[4], arg[5], arg[6], arg[7])) return refused(&samplers_tally, mode);
    /* the reference 10CCDEB0 takes and this function gives back ends in "add [count], -1" */
    const leave_state l = { p.state, MEM32(g_fs_base), RHI_VTABLE, esp + 0x24u, FK_ADD, MEM32(p.state - 4u) + 1u, 0xFFFFFFFFu, 1u };

    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        const uint32_t count = MEM32(p.state - 4u);
        lifted_twin(sub_10CCE0B0);
        const char *what = leave_differs(samplers_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(MEM32(p.state - 4u) == count, "reference count");
        CHECK(g_xmm[0].u32[0] == p.bias && !g_xmm[0].u32[1] && !g_xmm[0].u64[1], "xmm0");
        tally_add(&samplers_tally, texture_check(d, &p, what));
        return 1;
    }
    texture_commit(d, &p);
    leave(&l);
    return 1;
}

/* ------------------------------------------------------------------ memcmp */
static int memcmp_mode = -1;
static tally memcmp_tally = { "memcmp", 0, 0, 0 };

int void_bs2_memcmp(void)
{
    const int mode = MODE(memcmp_mode, "BIOSHOCK_RHI_MEMCMP");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp;
    uint32_t a = MEM32(esp + 4u), b = MEM32(esp + 8u), n = MEM32(esp + 12u);
    leave_state l = { .esp = esp + 4u, .fk = FK_TEST };
    if ((uint64_t)a + n > 0xFFFFFFFFull || (uint64_t)b + n > 0xFFFFFFFFull) return 0;
    while (n >= 16u) {
        const uint32x4_t d = veorq_u32(vld1q_u32((const uint32_t *)GPTR(a)), vld1q_u32((const uint32_t *)GPTR(b)));
        if (vmaxvq_u32(d)) break;
        a += 16u; b += 16u; n -= 16u;
    }
    while (n >= 4u && MEM32(a) == MEM32(b)) { a += 4u; b += 4u; n -= 4u; }
    for (int i = 0; n; ++i) {       /* at most four bytes: the last one leaves the pointers alone */
        const uint32_t x = MEM8(a), y = MEM8(b);
        if (x != y) {
            const int above = x > y;
            l.eax = above ? 1u : 0xFFFFFFFFu;
            l.fa = l.fb = above ? x - y : 0xFFFFFFFFu;
            break;
        }
        if (i == 3) break;
        --n; ++a; ++b;
    }
    l.ecx = b; l.edx = a;
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        lifted_twin(sub_10D11AA0);
        tally_add(&memcmp_tally, leave_differs(memcmp_tally.name, &l, &kept) ? "registers" : NULL);
        return 1;
    }
    leave(&l);
    return 1;
}

/* ------------------------------------------------------------------ small leaves of the material set-up */
void sub_10C91DF0(void); void sub_10C855C0(void); void sub_10C85580(void);
static int leaves_mode = -1;
static tally find_tally = { "shader map find", 0, 0, 0 }, copy_tally = { "shader reference copy", 0, 0, 0 };

static inline int leaves_done(tally *t, const leave_state *l, void (*lifted)(void))
{
    const kept_regs kept = kept_now();
    lifted_twin(lifted);
    tally_add(t, leave_differs(t->name, l, &kept) ? "registers" : NULL);
    return 1;
}

/* 10C91DF0 with 10C91A70: TMap find with a 16 byte key (entries +0: next +0, key +4, value +14; hash table +C, size +10). */
int void_bs2_find_16(void)
{
    static const uint32_t factors[8] = { 0x2823B, 0x1003, 0x407, 0x101, 0x43, 17, 5, 1 };
    const int mode = MODE(leaves_mode, "BIOSHOCK_RHI_LEAVES");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, table = MEM32(self + 0xCu), entries = MEM32(self);
    const uint32_t *k = (const uint32_t *)GPTR(MEM32(esp + 4u));
    const uint16x8_t w = vld1q_u16((const uint16_t *)k);
    const uint32_t hash = vaddvq_u32(vmlaq_u32(vmulq_u32(vmovl_u16(vget_low_u16(w)), vld1q_u32(factors)), vmovl_high_u16(w), vld1q_u32(factors + 4)));
    uint32_t i = MEM32(table + 4u * (hash & (MEM32(self + 0x10u) - 1u)));
    leave_state l = { .ecx = 0xFFFFFFFFu, .edx = table, .esp = esp + 8u, .fk = FK_TEST };
    while (i != 0xFFFFFFFFu) {
        const uint32_t *e = (const uint32_t *)GPTR(entries + 24u * i);
        int n = 0;
        while (n < 4 && e[1 + n] == k[n]) ++n;
        if (n == 4) {
            r10_note(GPTR(table + 4u * (hash & (MEM32(self + 0x10u) - 1u)))); r10_note(e);
            l.eax = entries + 24u * i + 0x14u; l.ecx = i; l.edx = l.fa = l.fb = k[3]; l.fk = FK_CMP;
            break;
        }
        l.edx = e[1 + n];
        i = e[0];
    }
    if (__builtin_expect(mode == 2, 0)) return leaves_done(&find_tally, &l, sub_10C91DF0);
    leave(&l);
    return 1;
}

/* 10C93BE0 behind its lookup (10C93CBA): what it reads next of the shader it found: the shader, its four maps of parameters, their
 * numbers. Only hints for the next frame (r10_ahead.c); every pointer is one that 10C93BE0 follows itself. */
void void_bs2_note_shader(uint32_t shader)
{
    if (!r10_noting() || !shader || MEM32(shader + 8u) != 4u) return;
    const uint32_t maps = MEM32(shader + 4u);
    r10_note(GPTR(shader)); r10_note(GPTR(maps));
    for (uint32_t i = 0; i < 4u; ++i) {
        const uint32_t map = MEM32(maps + 4u * i);
        if (!map) continue;
        r10_note(GPTR(map));
        if ((int32_t)MEM32(map + 4u) > 0) r10_note(GPTR(MEM32(map)));
    }
}

/* 10C855C0 (pixel shader: a D3D10 object behind the reference) and 10C85580 (bound shader's vertex half: counted in guest
 * memory): copy of a counted reference into the caller's variable, which the function returns. */
static int copy_reference(int com, void (*lifted)(void))
{
    const int mode = MODE(leaves_mode, "BIOSHOCK_RHI_LEAVES");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, out = MEM32(esp + 4u), value = MEM32(g_ecx);
    leave_state l = { .eax = out, .ecx = g_ecx, .edx = g_edx, .esp = esp + 8u, .fk = FK_TEST };
    r10_object *o = NULL;
    if (value) {
        const uint32_t rhi = MEM32(RHI_POINTER);
        if (!rhi || MEM32(rhi) != RHI_VTABLE || value < 8u) return 0;
        l.fk = FK_ADD;
        if (com) {
            const uint32_t g = value - 4u;
            if (!MEM32(g + 4u) || MEM32(g + 16u) != VOID_COM_SEAL(g, MEM32(g + 4u))) return 0;
            o = (r10_object *)void_com_host(g);
            if (o->kind != R10_KIND_PS) return 0;
            l.ecx = MEM32(g); l.edx = MEM32(l.ecx + 4u);
            l.fa = value; l.fb = 0xFFFFFFFCu; l.fcf = 1u;
        } else {
            l.ecx = rhi; l.edx = RHI_VTABLE;
            l.fa = MEM32(value - 4u); l.fb = 1u; l.fcf = l.fa == 0xFFFFFFFFu;
        }
    }
    if (__builtin_expect(mode == 2, 0)) {
        const int refs = o ? o->com.refs : 0;
        const uint32_t count = value && !com ? MEM32(value - 4u) : 0;
        const kept_regs kept = kept_now();
        lifted_twin(lifted);
        const char *what = leave_differs(copy_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(MEM32(out) == value, "copy");
        CHECK((!o || o->com.refs == refs + 1) && (!value || com || MEM32(value - 4u) == count + 1u), "reference count");
        tally_add(&copy_tally, what);
        return 1;
    }
    MEM32(out) = value;
    r10_note(GPTR(g_ecx));
    if (value) r10_note(GPTR(value - 4u));
    if (o) void_com_addref(&o->com);
    else if (value) MEM32(value - 4u) += 1u;
    leave(&l);
    return 1;
}
/* Two addresses that lifted code of the draw path is about to read (0: none). Seams in tools/build_android.py: the calls only leave hints. */
void void_bs2_note(uint32_t a, uint32_t b)
{
    if (!r10_noting()) return;
    if (a) r10_note(GPTR(a));
    if (b) r10_note(GPTR(b));
}
/* 10BBCDA0, at its entry: a primitive's lights {count, items of 1C bytes: actor, render object, .., number of items} */
void void_bs2_note_lights(uint32_t list)
{
    if (!r10_noting()) return;
    const uint32_t n = MEM32(list + 8u), items = MEM32(list + 4u);
    r10_note(GPTR(list));
    if ((int32_t)n <= 0) return;
    for (uint32_t i = 0; i < n && i < 6u; ++i) {
        const uint32_t item = items + 0x1Cu * i, actor = MEM32(item), object = MEM32(item + 4u);
        r10_note(GPTR(item));
        if (!actor || !object) continue;
        r10_note(GPTR(actor + 0xC8u)); r10_note(GPTR(object + 0xA0u)); r10_note(GPTR(object + 0x100u));
    }
}

int void_bs2_copy_pixel_shader(void) { return copy_reference(1, sub_10C855C0); }
int void_bs2_copy_vertex_shader(void) { return copy_reference(0, sub_10C85580); }

/* ------------------------------------------------------------------ indexed draw
 * 112A6970: commit of the two constant buffers (112A48A0, 112A7DF0), index buffer, topology, DrawIndexed, and the index
 * buffer kept in the RHI's list of objects in use. */
enum { INDEX_FORMAT_GUID = 0x1160C928, CB_VS = 0x1E4, CB_PS = 0x1F0 };
void sub_112A6970(void);
static int draw_mode = -1;
static tally draw_tally = { "indexed draw", 0, 0, 0 };

/* A constant buffer of the RHI: +1C the RHI, +20 size, +24 dirty, +28 the bytes, +2C buffers per size class, +30 class,
 * +34 buffer in use per class, +38 classes, +3C bytes used. */
typedef struct constants_plan { uint32_t self, size_class, guest; int dirty; r10_resource *r; } constants_plan;
static int constants_planned(constants_plan *p, uint32_t rhi, uint32_t self, r10_resource *bound)
{
    p->self = self;
    p->dirty = MEM32(self + 0x24u) != 0;
    p->size_class = MEM32(self + 0x30u);
    uint32_t in_use;
    if (p->dirty) {
        uint32_t size = MEM32(self + 0x20u), n = 0;
        const uint32_t used = MEM32(self + 0x3Cu), classes = MEM32(self + 0x38u);
        while (size >= used && n < classes) { size >>= 1; ++n; }
        if (!n || MEM32(self + 0x1Cu) != rhi) return 0;
        p->size_class = n - 1u;
        in_use = 0;                         /* one buffer per class: the index always wraps */
    } else in_use = MEM32(MEM32(self + 0x34u) + 4u * p->size_class);
    p->guest = MEM32(MEM32(MEM32(self + 0x2Cu) + 4u * p->size_class) + 4u * in_use);
    if (!p->guest) return 0;
    p->r = NULL;
    if (p->dirty) {
        p->r = bound && bound->obj.com.guest == p->guest ? bound : r10_resource_from(p->guest);
        if (!p->r || p->r->desc.dim != R10_DIM_BUFFER || !MEM32(self + 0x28u)) return 0;
    }
    return 1;
}
static inline void constants_commit(r10_device *d, const constants_plan *p, int pixel)
{
    if (p->dirty) {
        MEM32(p->self + 0x30u) = p->size_class;
        MEM32(MEM32(p->self + 0x34u) + 4u * p->size_class) = 0;
        r10_buffer_write(d, p->r, 0, p->r->desc.width, GPTR(MEM32(p->self + 0x28u)));
        MEM32(p->self + 0x24u) = 0;
        MEM32(p->self + 0x3Cu) = 0;
    }
    r10_bind_constants(d, pixel, p->guest);
}

static int index_format(const r10_object *ib, uint32_t *format)
{
    const uint8_t *guid = (const uint8_t *)GPTR(INDEX_FORMAT_GUID);
    for (const r10_private *p = ib->priv; p; p = p->next)
        if (!memcmp(p->guid, guid, 16)) {
            r10_note(p); r10_note(GPTR(p->data));
            if (p->size != 4u) return 0;
            *format = MEM32(p->data);
            return 1;
        }
    *format = 0x2Au;
    return 1;
}

int void_bs2_draw_indexed(void)
{
    const int mode = MODE(draw_mode, "BIOSHOCK_RHI_DRAW");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, rhi = g_ecx;
    const uint32_t *arg = (const uint32_t *)GPTR(esp + 4u);    /* index buffer, primitive, base vertex, 2 unused, first index, primitives */
    r10_device *d = device_of(rhi);
    const uint32_t guest = arg[0] - 4u, prim = arg[1], n = arg[6];
    uint32_t count, topology, format;
    switch (prim) {
    case 0: count = 3u * n; topology = 4; break;
    case 1: count = n + 2u; topology = 5; break;
    case 2: count = 2u * n; topology = 2; break;
    case 6: count = n + 1u; topology = 3; break;
    default: goto refuse;
    }
    if (!d || !arg[0]) goto refuse;
    r10_state *st = &d->st;
    r10_resource *ib = st->ib && st->ib->obj.com.guest == guest ? st->ib : r10_resource_from(guest);
    if (!ib || !index_format(&ib->obj, &format)) goto refuse;
    const uint32_t list = MEM32(rhi + 0x54u), used = MEM32(rhi + 0x58u), instances = MEM32(rhi + 0x60u);
    if (!list || (int32_t)used < 0 || (int32_t)(used + 1u) > (int32_t)MEM32(rhi + 0x5Cu)) goto refuse;
    constants_plan vs, ps;
    if (!constants_planned(&vs, rhi, MEM32(MEM32(rhi + CB_VS)), st->vs.cb[0]) ||
        !constants_planned(&ps, rhi, MEM32(MEM32(rhi + CB_PS)), st->ps.cb[0])) goto refuse;
    leave_state l = { .ecx = MEM32(g_fs_base), .edx = MEM32(guest), .esp = esp + 0x20u, .fk = FK_TEST };
    l.fa = l.fb = list + 4u * used;

    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        r10_draw_seen seen = { 0 };
        l.eax = (uint32_t)ib->obj.com.refs + 1u + (st->ib != ib);      /* the device holds the bound one */
        r10_draw_seen *const outer = r10_draw_watch;
        r10_draw_watch = &seen;
        lifted_twin(sub_112A6970);
        r10_draw_watch = outer;
        if (outer) *outer = seen;
        const r10_draw_seen want = { 1, count, instances <= 1u ? 1u : instances, arg[5], (int32_t)arg[2], topology, format, 0, guest, vs.guest, ps.guest };
        const char *what = leave_differs(draw_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(!memcmp(&seen, &want, sizeof seen), "draw parameters or bindings");
        CHECK(MEM32(rhi + 0x58u) == used + 1u && MEM32(list + 4u * used) == guest, "list of index buffers");
        for (int i = 0; i < 2; ++i) {
            const constants_plan *p = i ? &ps : &vs;
            CHECK(!MEM32(p->self + 0x24u) && MEM32(p->self + 0x30u) == p->size_class && (!p->dirty || !MEM32(p->self + 0x3Cu)), "constant buffer");
        }
        tally_add(&draw_tally, what);
        return 1;
    }

    constants_commit(d, &vs, 0);
    constants_commit(d, &ps, 1);
    r10_bind_index(d, guest, format, 0);
    r10_bind_topology(d, topology);
    r10_draw_indexed(d, count, instances <= 1u ? 1u : instances, arg[5], (int32_t)arg[2]);
    MEM32(rhi + 0x58u) = used + 1u;
    MEM32(list + 4u * used) = guest;
    l.eax = void_com_addref(&ib->obj.com);
    leave(&l);
    return 1;
refuse:
    return refused(&draw_tally, mode);
}

/* ------------------------------------------------------------------ state commit
 * 10CCE4B0 with 10CCAD80: before a draw the command context compares its packed depth, raster, stencil and blend words
 * with the committed ones. A changed word goes through a std::map to the engine's state object, whose description is
 * copied into the RHI (112A4700, 112A44B0, 112A4750, 112A47B0) and searched in the RHI's hash of D3D10 objects
 * (1129FF10, 112A0030, 112A0190); then the input layout and the changed shader constants. */
enum { RHI_DEPTH = 0x64, RHI_STENCIL = 0x98, RHI_RASTER = 0xCC, RHI_BLEND = 0xF4, RHI_STENCIL_REF = 0x138, RHI_FACTORS = 0x144,
       RHI_BYTES = 0x154, CTX_AT = 0x68, CTX_BYTES = 0x2FC - CTX_AT };
void sub_10CCE4B0(void);
static int state_mode = -1;
static tally state_tally = { "state commit", 0, 0, 0 };

static inline int same_bytes(const uint8_t *a, const uint8_t *b, uint32_t n)      /* n >= 16 */
{
    uint8x16_t d = veorq_u8(vld1q_u8(a + n - 16u), vld1q_u8(b + n - 16u));
    for (uint32_t i = 0; i + 16u < n; i += 16u) d = vorrq_u8(d, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
    return vmaxvq_u32(vreinterpretq_u32_u8(d)) == 0;
}

/* The D3D10 object of a description in one of the RHI's hashes: +0 entries (next, key, object), +4 count, +C table, +10 size. */
static int object_of(uint32_t map, const uint32_t *key, uint32_t key_bytes, uint32_t hash, uint32_t *object)
{
    const uint32_t entries = MEM32(map), count = MEM32(map + 4u), table = MEM32(map + 0xCu), size = MEM32(map + 0x10u);
    const uint32_t value = 4u + ((key_bytes + 3u) & ~3u), step = value + 4u;
    if (!table || !size) return 0;
    uint32_t i = MEM32(table + 4u * (hash & (size - 1u)));
    for (uint32_t steps = 0; i != 0xFFFFFFFFu && steps <= count; ++steps) {
        const uint32_t e = entries + step * i;
        if (same_bytes((const uint8_t *)GPTR(e + 4u), (const uint8_t *)key, key_bytes)) { *object = MEM32(e + value); return 1; }
        i = MEM32(e);
    }
    return 0;
}

/* std::map node: left +0, parent +4, right +8, key +C, value behind the key, nil byte behind the value and its colour.
 * words: the key's dwords, the most significant first. Returns the engine's state object or 0. */
static uint32_t state_of(uint32_t map, const uint32_t *words, const uint8_t *at, uint32_t n)
{
    const uint32_t head = MEM32(map + 4u), nil = 0xCu + 4u * n + 5u;
    uint32_t node = MEM32(head + 4u), found = 0;
    while (!MEM8(node + nil)) {
        int order = 0;                      /* the node's key against ours */
        for (uint32_t i = 0; i < n && !order; ++i) {
            const uint32_t have = MEM32(node + 0xCu + 4u * at[i]);
            order = have < words[i] ? -1 : have > words[i];
        }
        if (order < 0) node = MEM32(node + 8u);
        else { if (!order) found = node; node = MEM32(node); }
    }
    if (!found) return 0;
    const uint32_t state = MEM32(found + 0xCu + 4u * n);
    return state && (int32_t)MEM32(state - 4u) >= 1 ? state : 0;
}

typedef struct state_plan {
    uint32_t self, rhi, reference, layout, vs_bytes, ps_bytes, vs, ps;
    uint32_t state[4], object[4];           /* depth, raster, stencil, blend; 0 = unchanged */
    int set_layout, constants, clear, once;
} state_plan;

/* 112A7AA0 */
static inline void constants_store(uint32_t cb, uint32_t from, uint32_t bytes)
{
    MEM32(cb + 0x24u) = 1;
    memcpy(GPTR(MEM32(cb + 0x28u)), GPTR(from), bytes);
    if (bytes >= MEM32(cb + 0x3Cu)) MEM32(cb + 0x3Cu) = bytes;
}

static void state_commit(r10_device *d, const state_plan *p)
{
    const uint32_t self = p->self, rhi = p->rhi;
    if (p->state[0]) {
        memcpy(GPTR(rhi + RHI_DEPTH), GPTR(p->state[0]), 52);
        r10_bind_depth(d, p->object[0], MEM32(rhi + RHI_STENCIL_REF));
        MEM32(self + 0x180u) = MEM32(self + 0x17Cu);
    }
    if (p->state[1]) {
        memcpy(GPTR(rhi + RHI_RASTER), GPTR(p->state[1]), 40);
        g_mxcsr = 0x1F80u;
        r10_bind_raster(d, p->object[1]);
        memcpy(GPTR(self + 0x1A0u), GPTR(self + 0x194u), 12);
    }
    if (p->state[2]) {
        memcpy(GPTR(rhi + RHI_STENCIL), GPTR(p->state[2]), 52);
        MEM32(rhi + RHI_STENCIL_REF) = MEM32(p->state[2] + 52u);
        r10_bind_depth(d, p->object[2], MEM32(rhi + RHI_STENCIL_REF));
        memcpy(GPTR(self + 0x18Cu), GPTR(self + 0x184u), 8);
    }
    if (p->state[3]) {
        memcpy(GPTR(rhi + RHI_BLEND), GPTR(p->state[3]), 68);
        memcpy(GPTR(rhi + RHI_FACTORS), GPTR(p->state[3] + 68u), 16);
        r10_bind_blend(d, p->object[3], GPTR(rhi + RHI_FACTORS), 0xFFFFFFFFu);
        memcpy(GPTR(self + 0x174u), GPTR(self + 0x16Cu), 8);
    }
    if (p->set_layout) {
        r10_bind_layout(d, p->layout);
        MEM32(self + 0x1ACu) = MEM32(self + 0x68u);
    }
    if (!p->constants) return;
    if (p->vs_bytes) { constants_store(p->vs, MEM32(self + 0x2C0u), p->vs_bytes); if (p->clear) MEM32(self + 0x2ECu) = 0; }
    if (p->ps_bytes) { constants_store(p->ps, MEM32(self + 0x2D8u), p->ps_bytes); if (p->clear) MEM32(self + 0x2E8u) = 0; }
    if (p->once) MEM32(self + 0x2F8u) = 1;
}

int void_bs2_commit_state(void)
{
    static const uint8_t straight[3] = { 0, 1, 2 }, swapped[2] = { 1, 0 };
    const int mode = MODE(state_mode, "BIOSHOCK_RHI_STATE");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, rhi = MEM32(RHI_POINTER);
    r10_device *d = device_of(rhi);
    if (!d) goto refuse;
    state_plan p = { .self = self, .rhi = rhi };
    const uint32_t *c = (const uint32_t *)GPTR(self);
#define C(o) c[(o) / 4]

    uint32_t key[26];                       /* the depth and the stencil half of one description, as they lie in the RHI */
    const int depth = C(0x17C) != C(0x180), stencil = C(0x184) != C(0x18C) || C(0x188) != C(0x190);
    if (depth || stencil) memcpy(key, GPTR(rhi + RHI_DEPTH), sizeof key);
    if (depth) {
        if (!(p.state[0] = state_of(self + 0x2A0u, &C(0x17C), straight, 1))) goto refuse;
        memcpy(key, GPTR(p.state[0]), 52);
        if (!object_of(rhi + 0x1A8u, key, 104, key[19], &p.object[0])) goto refuse;
    }
    if (C(0x194) != C(0x1A0) || C(0x198) != C(0x1A4) || C(0x19C) != C(0x1A8)) {
        if (!(p.state[1] = state_of(self + 0x294u, &C(0x194), straight, 3))) goto refuse;
        uint32_t r[13];
        memcpy(r, GPTR(p.state[1]), 40);
        if (!r[1]) r[1] = 1;
        if (!r[0]) r[0] = 3;
        /* cvtss2si under mxcsr 3F80: rounds down */
        const double scaled = (double)(float)((double)*(const float *)GPTR(0x11839FACu) * *(const double *)GPTR(0x115A41E0u));
        if (!(scaled > -2147483648.0 && scaled < 2147483647.0)) goto refuse;
        r[10] = r[3] + (uint32_t)(int32_t)__builtin_floor(scaled);
        r[11] = MEM32(rhi + 0x13Cu);
        r[12] = MEM32(rhi + 0x34u);
        if (!object_of(rhi + 0x1BCu, r, 52, r[1], &p.object[1])) goto refuse;
    }
    if (stencil) {
        const uint32_t words[2] = { C(0x188), C(0x184) };
        if (!(p.state[2] = state_of(self + 0x2ACu, words, swapped, 2))) goto refuse;
        memcpy(key + 13, GPTR(p.state[2]), 52);
        if (!object_of(rhi + 0x1A8u, key, 104, key[19], &p.object[2])) goto refuse;
    }
    if (C(0x16C) != C(0x174) || C(0x170) != C(0x178)) {
        const uint32_t words[2] = { C(0x170), C(0x16C) };
        if (!(p.state[3] = state_of(self + 0x288u, words, swapped, 2))) goto refuse;
        uint32_t b[18];
        memcpy(b, GPTR(p.state[3]), 68);
        b[17] = MEM8(rhi + 0x140u);
        if (!object_of(rhi + 0x1D0u, b, 69, b[9], &p.object[3])) goto refuse;
    }

    /* The declaration's bound shader state is made at its first use (112A75D0): not here. */
    if (!C(0x68) || !(p.reference = MEM32(C(0x68) + 0x844u)) || !(p.layout = MEM32(p.reference)) || (int32_t)MEM32(p.reference - 4u) < 1) goto refuse;
    p.set_layout = C(0x1AC) != C(0x68);

    leave_state l = { .eax = p.reference, .ecx = MEM32(g_fs_base), .edx = RHI_VTABLE, .esp = esp + 4u, .fk = FK_CMP, .fa = C(0x2F4) };
    p.constants = !C(0x2F4) || !C(0x2F8);
    p.once = C(0x2F4) != 0;
    if (p.constants) {
        p.clear = C(0x2F0) == 0;
        p.vs = MEM32(MEM32(rhi + CB_VS)); p.ps = MEM32(MEM32(rhi + CB_PS));
        if (C(0x2EC)) { p.vs_bytes = (4u * C(0x2EC) + 4u) & 0xFFFFu; l.edx = 0; }
        l.eax = C(0x2E8);
        if (C(0x2E8)) {
            p.ps_bytes = (4u * C(0x2E8) + 4u) & 0xFFFFu; l.edx = 0;
            l.eax = MEM32(p.ps + 0x3Cu);
        }
        if ((C(0x2EC) && (!p.vs_bytes || p.vs_bytes > MEM32(p.vs + 0x20u))) || (C(0x2E8) && (!p.ps_bytes || p.ps_bytes > MEM32(p.ps + 0x20u))) || p.vs == p.ps) goto refuse;
    }
#undef C

    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        const uint32_t vs_used = MEM32(MEM32(MEM32(rhi + CB_VS)) + 0x3Cu), ps_used = MEM32(MEM32(MEM32(rhi + CB_PS)) + 0x3Cu);
        uint32_t counts[4];
        for (int i = 0; i < 4; ++i) counts[i] = p.state[i] ? MEM32(p.state[i] - 4u) : 0;
        lifted_twin(sub_10CCE4B0);
        const char *what = leave_differs(state_tally.name, &l, &kept) ? "registers" : NULL;
        /* The native commit on top of the lifted one must not change anything. */
        static uint8_t rhi_was[RHI_BYTES], ctx_was[CTX_BYTES], *vs_was, *ps_was;
        if (!vs_was) { vs_was = (uint8_t *)malloc(0x20000); ps_was = vs_was + 0x10000; }
        const uint32_t dirty = d->st.dirty, mxcsr = g_mxcsr;
        const void *bound[4] = { d->st.depth, d->st.raster, d->st.blend, d->st.layout };
        memcpy(rhi_was, GPTR(rhi), RHI_BYTES);
        memcpy(ctx_was, GPTR(self + CTX_AT), CTX_BYTES);
        if (p.vs_bytes) memcpy(vs_was, GPTR(MEM32(p.vs + 0x28u)), p.vs_bytes);
        if (p.ps_bytes) memcpy(ps_was, GPTR(MEM32(p.ps + 0x28u)), p.ps_bytes);
        const uint32_t cb_now[4] = { p.vs_bytes ? MEM32(p.vs + 0x24u) : 1, p.vs_bytes ? MEM32(p.vs + 0x3Cu) : 0, p.ps_bytes ? MEM32(p.ps + 0x24u) : 1, p.ps_bytes ? MEM32(p.ps + 0x3Cu) : 0 };
        const uint32_t ref_now = d->st.stencil_ref, mask_now = d->st.sample_mask;
        float factor_now[4];
        memcpy(factor_now, d->st.blend_factor, 16);
        d->st.dirty = 0;
        /* The intermediate depth object of a changed depth and stencil half is not the final one. */
        state_plan last = p;
        if (p.state[0] && p.state[2]) { memcpy(GPTR(rhi + RHI_DEPTH), GPTR(p.state[0]), 52); last.state[0] = 0; }
        state_commit(d, &last);
        if (p.state[0]) MEM32(self + 0x180u) = MEM32(self + 0x17Cu);
        CHECK(!memcmp(rhi_was, GPTR(rhi), RHI_BYTES), "descriptions in the RHI");
        CHECK(!memcmp(ctx_was, GPTR(self + CTX_AT), CTX_BYTES), "command context");
        CHECK(mxcsr == g_mxcsr, "mxcsr");
        CHECK(bound[0] == d->st.depth && ref_now == d->st.stencil_ref, "depth and stencil state");
        CHECK(bound[1] == d->st.raster, "raster state");
        CHECK(bound[2] == d->st.blend && mask_now == d->st.sample_mask && !memcmp(factor_now, d->st.blend_factor, 16), "blend state");
        CHECK(bound[3] == d->st.layout, "input layout");
        CHECK(!d->st.dirty, "dirty bits");
        CHECK(!p.vs_bytes || (!memcmp(vs_was, GPTR(MEM32(p.vs + 0x28u)), p.vs_bytes) && cb_now[0] == 1 && cb_now[1] == MEM32(p.vs + 0x3Cu) &&
                              cb_now[1] == (p.vs_bytes > vs_used ? p.vs_bytes : vs_used)), "vertex shader constants");
        CHECK(!p.ps_bytes || (!memcmp(ps_was, GPTR(MEM32(p.ps + 0x28u)), p.ps_bytes) && cb_now[2] == 1 && cb_now[3] == MEM32(p.ps + 0x3Cu) &&
                              cb_now[3] == (p.ps_bytes > ps_used ? p.ps_bytes : ps_used)), "pixel shader constants");
        for (int i = 0; i < 4; ++i) CHECK(!p.state[i] || MEM32(p.state[i] - 4u) == counts[i], "reference count");
        d->st.dirty |= dirty;
        tally_add(&state_tally, what);
        return 1;
    }

    state_commit(d, &p);
    leave(&l);
    return 1;
refuse:
    return refused(&state_tally, mode);
}

/* ------------------------------------------------------------------ vertex streams
 * 10CD1D80: the vertex declaration that belongs to the streams of a draw (every stream lists its components, the lists are
 * the key of a hash: 10C8BD40, 10C84FD0) and the stream buffers themselves. The streams answer through small virtual
 * functions that return a constant or a field; they are known here by their address. Only the vertex light of static meshes (FLuminanceLightStream,
 * FUVLightStream) looks at the third argument, one word per stream: the set of coordinates it stands for. */
enum { CTX = 0x2060, STREAM_LISTS = 0x1183DB20, LIST_STEP = 132, LISTS_COUNT = STREAM_LISTS + 2112, LISTS_READY = 0x1183E364, STREAMS_MAX = 8 };
void sub_10CD1D80(void);
static int streams_mode = -1;
static tally streams_tally = { "vertex streams", 0, 0, 0 };

typedef struct stream_class {
    uint32_t vtable;
    uint8_t revision, size, list, components;   /* how to get them, see below */
    uint32_t stride, flags;
    uint32_t list_words[16];
} stream_class;
enum { REVISION_ONE = 1, REVISION_14, REVISION_28 };
enum { SIZE_NONE, SIZE_MESH, SIZE_COUNT_32, SIZE_COUNT_4 };
enum { LIST_CONST = 1, LIST_COORDS, LIST_LIGHT, LIST_LUMINANCE, LIST_UV_LIGHT };

static int stream_class_fill(stream_class *c, uint32_t vtable)
{
    static const struct { uint32_t f, value; } strides[] = {
        { 0x10959D40, 0x14 }, { 0x1095A170, 0x18 }, { 0x1095AAF0, 4 }, { 0x10B2E730, 4 }, { 0x1095B310, 4 }, { 0x1095B730, 4 }, { 0x109E6DF0, 0x18 }, { 0x109F7BF0, 0x20 },
        { 0x10A72970, 0x20 }, { 0x10A7A840, 0x3C }, { 0x10A83870, 0x18 }, { 0x10A88BB0, 0x18 }, { 0x10A8E680, 0x20 }, { 0x10A8E740, 0x2C }, { 0x10A8E820, 0x50 },
        { 0x10C06480, 0x18 }, { 0x10C09500, 0x14 }, { 0x10C095B0, 0x20 }, { 0x10C09AF0, 4 }, { 0x10C47370, 0xC }, { 0x10C47640, 0x38 } };
    static const struct { uint32_t f, value; } flags[] = {
        { 0x109538C0, 0 }, { 0x10959D90, 1 }, { 0x1095A1C0, 3 }, { 0x1095AB30, 1 }, { 0x10B2E740, 1 }, { 0x1095B340, 3 }, { 0x1095B760, 3 }, { 0x109F7BD0, 4 },
        { 0x10C09850, 4 }, { 0x10C09B20, 4 }, { 0x10C15240, 1 }, { 0x10C15340, 1 } };
    static const struct { uint32_t f; uint8_t n, words[16]; } lists[] = {      /* type, usage */
        { 0x10959D50, 4, { 9, 0, 5, 0x14, 5, 0x15, 5, 1 } }, { 0x1095A180, 4, { 1, 0, 5, 0x14, 5, 0x15, 5, 1 } }, { 0x1095B740, 1, { 4, 3 } },
        { 0x109E6E00, 3, { 1, 0, 4, 2, 2, 4 } }, { 0x109F7C00, 6, { 1, 0, 5, 0x14, 5, 0x15, 5, 1, 8, 4, 4, 3 } }, { 0x10A72980, 4, { 1, 0, 4, 2, 2, 4, 2, 5 } },
        { 0x10A7A850, 6, { 1, 0, 4, 2, 2, 4, 1, 1, 1, 0x15, 1, 0x14 } }, { 0x10A83880, 3, { 1, 0, 4, 2, 2, 4 } }, { 0x10A88BC0, 3, { 1, 0, 4, 2, 2, 4 } },
        { 0x10A8E690, 4, { 1, 0, 4, 2, 2, 4, 7, 5 } }, { 0x10A8E750, 5, { 1, 0, 4, 2, 2, 4, 2, 5, 1, 6 } },
        { 0x10A8E830, 8, { 1, 0, 4, 2, 2, 4, 2, 5, 1, 6, 1, 1, 1, 0x15, 1, 0x14 } }, { 0x10C06490, 3, { 1, 0, 4, 2, 2, 4 } },
        { 0x10C09510, 3, { 1, 0, 4, 0x17, 8, 4 } }, { 0x10C095C0, 6, { 1, 0, 4, 0x17, 8, 4, 5, 1, 5, 0x15, 5, 0x14 } }, { 0x10C473A0, 1, { 1, 0 } },
        { 0x10C47680, 4, { 0, 0, 0, 4, 0, 5, 2, 6 } } };
    const uint32_t revision = MEM32(vtable + 4u), stride = MEM32(vtable + 0x14u), size = MEM32(vtable + 0x18u), list = MEM32(vtable + 0x20u), flag = MEM32(vtable + 0x28u);
    stream_class n = { .vtable = vtable };
    const uint32_t light = MEM32(vtable + 0x1Cu);
    if (light == 0x1095E820u) { n.list = LIST_LUMINANCE; n.components = 1; }
    else if (light == 0x10B2E9B0u) { n.list = LIST_UV_LIGHT; n.components = 1; }
    else if (light != 0x109538B0u) return 0;                /* 109538B0 calls +20 */
    switch (revision) {
    case 0x109E8C40: case 0x10C06460: case 0x10C097B0: case 0x10C09840: case 0x10C09B10: case 0x10C47390: case 0x10C47670: n.revision = REVISION_ONE; break;
    case 0x10955CB0: case 0x10C15230: case 0x10C15330: n.revision = REVISION_14; break;
    case 0x109F7BE0: n.revision = REVISION_28; break;
    default: return 0;
    }
    for (unsigned i = 0; i < sizeof strides / sizeof *strides; ++i) if (strides[i].f == stride) n.stride = strides[i].value;
    if (!n.stride) return 0;
    n.flags = ~0u;
    for (unsigned i = 0; i < sizeof flags / sizeof *flags; ++i) if (flags[i].f == flag) n.flags = flags[i].value;
    if (n.flags == ~0u) return 0;
    if (n.flags & 4u) switch (size) {
    case 0x109EC620: n.size = SIZE_MESH; break;
    case 0x10C09830: n.size = SIZE_COUNT_32; break;
    case 0x10C09B00: n.size = SIZE_COUNT_4; break;
    default: return 0;
    }
    if (n.list) { *c = n; return 1; }                       /* their +20 is +1C with 0 */
    if (list == 0x1095B320u || list == 0x10C09B30u) { n.list = list == 0x1095B320u ? LIST_COORDS : LIST_LIGHT; n.components = 1; }
    for (unsigned i = 0; i < sizeof lists / sizeof *lists; ++i)
        if (lists[i].f == list) { n.list = LIST_CONST; n.components = lists[i].n; for (int k = 0; k < 16; ++k) n.list_words[k] = lists[i].words[k]; }
    if (!n.list) return 0;
    *c = n;
    return 1;
}
/* A class stays where it is (the plan points into it); the image has 34 of them. */
static inline const stream_class *stream_class_of(uint32_t vtable)
{
    static stream_class known[128];
    if (vtable - 0x11446000u >= 0x237000u) return NULL;     /* .rdata of the image: these never change */
    for (uint32_t i = vtable >> 2 ^ vtable >> 8, n = 0; n < 16u; ++i, ++n) {
        stream_class *c = &known[i & 127u];
        if (c->vtable == vtable || (!c->vtable && stream_class_fill(c, vtable))) return c;
        if (!c->vtable) return NULL;
    }
    return NULL;
}
static uint32_t stream_size(const stream_class *c, uint32_t stream)
{
    const uint32_t owner = MEM32(stream + 0x14u);
    if (c->size == SIZE_COUNT_32) return MEM32(owner + 0x50u) << 5;
    if (c->size == SIZE_COUNT_4) return MEM32(owner + 0x50u) * 4u;
    const uint32_t mesh = owner ? MEM32(owner + 0x3Cu) : 0;
    if (!mesh || !MEM32(mesh + 0xC4u)) return 0;
    return MEM32(MEM32(mesh + 0xC0u) + MEM32(owner + 0xA8u) * 0x124u + 0x48u) << 5;
}

/* 10C84FD0 with 10C822A0, 10C81F90, 10C81F00: the declaration with these component lists, 0 = none yet. */
static uint32_t declaration_of(uint32_t map, const uint32_t *const words[], const uint32_t *counts, uint32_t streams)
{
    uint32_t types = 0, usages = 0;
    for (uint32_t s = 0; s < streams; ++s)
        for (uint32_t i = 0; i < counts[s]; ++i) { types ^= words[s][2 * i]; usages ^= words[s][2 * i + 1]; }
    const uint32_t entries = MEM32(map), count = MEM32(map + 4u), table = MEM32(map + 0xCu), size = MEM32(map + 0x10u);
    if (!table || !size) return 0;
    uint32_t i = MEM32(table + 4u * ((usages * 23u + types) & (size - 1u)));
    for (uint32_t steps = 0; i != 0xFFFFFFFFu && steps <= count; ++steps) {
        const uint32_t e = entries + 12u * i, have = MEM32(e + 4u);
        if (MEM32(have + 2112u) == streams) {
            uint32_t s = 0;
            while (s < streams && MEM32(have + LIST_STEP * s + 128u) == counts[s] && !memcmp(GPTR(have + LIST_STEP * s), words[s], 8u * counts[s])) ++s;
            if (s == streams) return MEM32(e + 8u);
        }
        i = MEM32(e);
    }
    return 0;
}

/* "SetStreamSource" of the RHI (112A4460) and the counted buffer in the context's slot */
typedef struct stream_plan { uint32_t buffer, offset, stride; int change; } stream_plan;
static inline void com_slot(uint32_t slot, uint32_t value)     /* D3D10 objects by their interior pointer (+4) */
{
    const uint32_t old = MEM32(slot);
    if (value) void_com_addref((void_com_object *)void_com_host(value - 4u));
    MEM32(slot) = value;
    if (old) void_com_release((void_com_object *)void_com_host(old - 4u));
}
static inline int stream_changes(uint32_t ctx, uint32_t slot, const stream_plan *s)
{
    const uint32_t *have = (const uint32_t *)GPTR(ctx + 0x78u + 12u * slot);
    return have[0] != s->buffer || have[1] != s->offset || have[2] != s->stride;
}
static inline void stream_commit(r10_device *d, uint32_t rhi, uint32_t ctx, uint32_t slot, const stream_plan *s)
{
    const uint32_t at = ctx + 0x78u + 12u * slot;
    r10_bind_stream(d, slot, s->buffer ? s->buffer - 4u : 0, s->stride, s->offset);
    MEM32(rhi + 0x60u) = 1;
    com_slot(at, s->buffer);
    MEM32(at + 4u) = s->offset; MEM32(at + 8u) = s->stride;
}
static inline int stream_bound(const r10_device *d, uint32_t slot, const stream_plan *s)
{
    return (d->st.vb[slot].buf ? d->st.vb[slot].buf->obj.com.guest : 0) == (s->buffer ? s->buffer - 4u : 0) &&
           d->st.vb[slot].stride == s->stride && d->st.vb[slot].offset == s->offset;
}
/* Compare mode: the reference counts that a plan will change, by object. D3D10 objects (interior pointer; the engine's slot and the
 * device's own binding hold one each) and counted RHI objects. */
typedef struct count_book { uint32_t n; struct { const int *at; int want; } e[2 * (2 * 16 + 10 + 2 * 3)]; } count_book;
static void book_move(count_book *b, int d3d, uint32_t from, uint32_t to)       /* a slot changes: `to` is taken, `from` is given back */
{
    if (from == to) return;
    for (int k = 0; k < 2; ++k) {
        const uint32_t value = k ? from : to;
        if (!value) continue;
        const int *at = d3d ? &((const void_com_object *)void_com_host(value - 4u))->refs : (const int *)GPTR(value - 4u);
        uint32_t i = 0;
        while (i < b->n && b->e[i].at != at) ++i;
        if (i == b->n) { b->e[i].at = at; b->e[i].want = *at; ++b->n; }
        b->e[i].want += k ? -1 : 1;
    }
}
static void book_bind(count_book *b, const void_com_object *bound, uint32_t to)  /* the device's binding; guest addresses */
{
    book_move(b, 1, bound ? bound->guest + 4u : 0, to ? to + 4u : 0);
}
#define BOUND(object) ((object) ? &(object)->obj.com : NULL)
static int book_right(const count_book *b)
{
    for (uint32_t i = 0; i < b->n; ++i) if (*b->e[i].at != b->e[i].want) return 0;
    return 1;
}
/* The input layout behind a declaration; the reference taken around the call cancels out. */
static inline int layout_of(uint32_t declaration, uint32_t *layout)
{
    const uint32_t reference = MEM32(declaration + 0x844u);
    *layout = reference ? MEM32(reference) : 0;
    return !reference || (reference != 8u && (int32_t)MEM32(reference - 4u) >= 1);
}

/* 10CC3A60, the destructor of a vertex declaration: a repair, not a port. The render device deletes all declarations in its Flush
 * (10C89960), which then clears the command context (10CCAB80), and at the end of every level load (10C89DB0, only with
 * D3D10), which does not: [ctx+68] stays at the deleted object, and the first state commit of the next Flash frame (10CCE8F0)
 * reads its reference out of memory that may belong to someone else by then (crash of 2026-12-23: 29080000). The same holds for the
 * declaration of a film (10C87EC0). So the pointers go with the object, as in the Flush: 0 in the context, and 0 in the
 * scene renderer's own cache (10CDBD30). [ctx+1AC], the one that was set last, is only compared: 1, which no new declaration can
 * be equal to (the Flush leaves the old address there), and not 0, so that the next commit without a declaration still takes
 * the layout away. [renderer+5F4] is [device+1F54], which both functions clear; the recorded commands die in 10C89DB0 too. */
int void_bs2_forget_declaration(void)
{
    static int guard = -1;
    static uint32_t found;
    const uint32_t declaration = g_ecx, device = MEM32(declaration + 0x88Cu);
    if (!device || !MODE(guard, "BIOSHOCK_DECLARATION_GUARD")) return 0;
    const uint32_t scene = MEM32(device + 0x204Cu);
    if (scene && MEM32(scene + 0x38u) == declaration) MEM32(scene + 0x38u) = 0;
    if (MEM32(device + CTX + 0x1ACu) == declaration) MEM32(device + CTX + 0x1ACu) = 1;
    if (MEM32(device + CTX + 0x68u) != declaration) return 0;
    MEM32(device + CTX + 0x68u) = 0;
    if (++found <= 8u || !(found & (found - 1u))) void_log("[void] vertex declaration %08X was deleted while it was the current one (%u)", declaration, found);
    return 0;
}

typedef struct streams_plan {
    uint32_t self, rhi, ctx, n, declaration, layout, stamp;
    const uint32_t *words[STREAMS_MAX];
    uint32_t counts[STREAMS_MAX], made[STREAMS_MAX][2], resource[STREAMS_MAX];
    stream_plan s[STREAMS_MAX];
} streams_plan;
static void streams_commit(r10_device *d, const streams_plan *p)
{
    for (uint32_t i = 0; i < p->n; ++i) {
        memcpy(GPTR(STREAM_LISTS + LIST_STEP * i), p->words[i], 8u * p->counts[i]);
        MEM32(STREAM_LISTS + LIST_STEP * i + 128u) = p->counts[i];
    }
    MEM32(LISTS_COUNT) = p->n;
    MEM32(p->self + 0x5F4u) = p->declaration;
    MEM32(p->ctx + 0x68u) = p->declaration;
    r10_bind_layout(d, p->layout);
    for (uint32_t i = 0; i < p->n; ++i) {
        MEM32(p->resource[i] + 0x24u) = p->stamp;
        if (stream_changes(p->ctx, i, &p->s[i])) stream_commit(d, p->rhi, p->ctx, i, &p->s[i]);
    }
    MEM32(p->ctx + 0x74u) = p->n;
}

int void_bs2_set_streams(void)
{
    const int mode = MODE(streams_mode, "BIOSHOCK_RHI_STREAMS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, rhi = MEM32(RHI_POINTER);
    const uint32_t streams = MEM32(esp + 4u), offsets = MEM32(esp + 8u), sets = MEM32(esp + 12u), n = MEM32(esp + 16u);
    streams_plan p;
    r10_device *d = device_of(rhi);
    const char *why = "first call";
    uint32_t which = 0;
    if (!d || !n || n > STREAMS_MAX || !(MEM32(LISTS_READY) & 1u)) goto refuse;
    const uint32_t owner = MEM32(self + 0x26Cu);
    p.self = self; p.rhi = rhi; p.ctx = owner + CTX; p.n = n; p.stamp = MEM32(owner + 0x190u);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t s = MEM32(streams + 4u * i), resource = MEM32(s + 0x10u);
        const stream_class *c = stream_class_of(MEM32(s));
        if (!c || !resource) { why = c ? "new buffer" : "unknown class"; which = MEM32(s); goto refuse; }       /* a first use makes the buffer */
        const uint32_t revision = c->revision == REVISION_ONE ? 1u : MEM32(s + (c->revision == REVISION_14 ? 0x14u : 0x28u));
        if (MEM32(resource + 0x14u) != revision) { why = "changed"; which = MEM32(s); goto refuse; }            /* is uploaded */
        if ((c->flags & 4u) && MEM32(resource + 0x3Cu) != stream_size(c, s)) { why = "size"; which = MEM32(s); goto refuse; }
        r10_note(GPTR(s + 0x10u)); r10_note(GPTR(resource + 0x14u)); r10_note(GPTR(resource + 0x44u));
        p.words[i] = c->list_words;
        if (c->list != LIST_CONST) {
            const int light = c->list == LIST_LIGHT, full = light && MEM32(s + 0x20u);
            const uint32_t set = sets ? MEM32(sets + 4u * i) : 0;
            p.made[i][0] = full || c->list == LIST_LUMINANCE ? 4u : 8u;
            p.made[i][1] = light ? MEM32(s + 0x1Cu) + (full ? 2u : 5u) : c->list == LIST_LUMINANCE ? 2u + (set != 0) : c->list == LIST_UV_LIGHT ? MEM32(s + 0x28u) + set
                         : MEM32(s + 0x28u) + 4u;
            p.words[i] = p.made[i];
        }
        p.counts[i] = c->components;
        p.resource[i] = resource;
        p.s[i].buffer = MEM32(resource + 0x38u);
        p.s[i].offset = MEM32(resource + 0x44u) + (offsets ? MEM32(offsets + 4u * i) : 0);
        p.s[i].stride = c->stride;
    }
    if (!(p.declaration = declaration_of(owner + 0xA4u, p.words, p.counts, n)) || !layout_of(p.declaration, &p.layout)) { why = "new declaration"; goto refuse; }
    const leave_state l = { owner, MEM32(g_fs_base), self, esp + 20u, FK_CMP, n, n, 0 };

    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        count_book book = { 0 };
        uint32_t instances = MEM32(rhi + 0x60u);
        for (uint32_t i = 0; i < n; ++i) if ((p.s[i].change = stream_changes(p.ctx, i, &p.s[i])) != 0) {
            book_move(&book, 1, MEM32(p.ctx + 0x78u + 12u * i), p.s[i].buffer); instances = 1;
            book_bind(&book, BOUND(d->st.vb[i].buf), p.s[i].buffer ? p.s[i].buffer - 4u : 0);
        }
        lifted_twin(sub_10CD1D80);
        const char *what = leave_differs(streams_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(MEM32(self + 0x5F4u) == p.declaration && MEM32(p.ctx + 0x68u) == p.declaration, "declaration");
        CHECK((d->st.layout ? d->st.layout->obj.com.guest : 0) == p.layout, "input layout");
        CHECK(MEM32(p.ctx + 0x74u) == n && MEM32(LISTS_COUNT) == n, "number of streams");
        CHECK(book_right(&book), "reference count");
        CHECK(MEM32(rhi + 0x60u) == instances, "instances");
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t list = STREAM_LISTS + LIST_STEP * i;
            CHECK(MEM32(list + 128u) == p.counts[i] && !memcmp(GPTR(list), p.words[i], 8u * p.counts[i]), "components");
            CHECK(!stream_changes(p.ctx, i, &p.s[i]), "stream");
            CHECK(MEM32(p.resource[i] + 0x24u) == p.stamp, "time stamp");
            CHECK(!p.s[i].change || stream_bound(d, i, &p.s[i]), "bound buffer");
        }
        tally_add(&streams_tally, what);
        return 1;
    }

    streams_commit(d, &p);
    leave(&l);
    return 1;
refuse:;
    static uint64_t refusals;
    if (++refusals >= 64u && !(refusals & (refusals - 1u))) void_log("[void] vertex streams: refusal %llu, %s, class %08X", (unsigned long long)refusals, why, which);
    return refused(&streams_tally, mode);
}

/* ------------------------------------------------------------------ replay of a recorded command state
 * 10CE70B0 sets what a batch needs from a record that was filled once: shaders, streams, declaration, blend and depth
 * words of the material (10C90300), textures with their sampler words, shader constants. 10C90300 is also called alone;
 * 10CD4560 copies a texture binding record. */
void sub_10CE70B0(void); void sub_10C90300(void); void sub_10CD4560(void);
static int replay_mode = -1;
static tally replay_tally = { "command state replay", 0, 0, 0 }, words_tally = { "material state words", 0, 0, 0 }, record_tally = { "record copy", 0, 0, 0 };

/* 10C90300 with 10C8ECC0 (ecx = the renderer): the blend, depth write and raster bits in the context's packed words */
typedef struct words_plan { uint32_t ctx, blend, depth, raster; } words_plan;
static int words_planned(words_plan *p, uint32_t renderer, uint32_t material, uint32_t opaque)
{
    static const uint8_t factors[5][2] = { { 1, 0 }, { 4, 5 }, { 4, 1 }, { 8, 2 }, { 1, 4 } };
    const uint32_t *m = (const uint32_t *)GPTR(material);
    uint32_t from = 0, to = 1;
    if (m[7]) {
        const uint32_t kind = m[5] ? 0 : m[0];
        if (kind > 4u) return 0;
        from = kind == 1u && m[6] ? 1u : factors[kind][0]; to = factors[kind][1];
    } else if (opaque == 1u) return 0;      /* the original reads a word that it never wrote */
    if (opaque == 1u) to = 1;
    p->ctx = MEM32(MEM32(renderer + 4u) + 0x26Cu) + CTX;
    p->blend = (MEM32(p->ctx + 0x16Cu) & 0xFC002001u) | from << 1 | to << 7 | from << 14 | to << 20;
    p->depth = (MEM32(p->ctx + 0x17Cu) & ~0x3Eu) | (m[3] ? 1u : 7u) << 2 | (m[2] && !opaque ? 2u : 0u);
    p->raster = (MEM32(p->ctx + 0x19Cu) & ~0xCu) | ((m[4] ? 0u : MEM32(renderer + 0x30u)) << 2 & 0xCu);
    return 1;
}
static inline void words_commit(const words_plan *p)
{
    MEM32(p->ctx + 0x16Cu) = p->blend; MEM32(p->ctx + 0x17Cu) = p->depth; MEM32(p->ctx + 0x19Cu) = p->raster;
}
static const char *words_check(const words_plan *p, const char *what)
{
    CHECK(MEM32(p->ctx + 0x16Cu) == p->blend && MEM32(p->ctx + 0x17Cu) == p->depth && MEM32(p->ctx + 0x19Cu) == p->raster, "blend, depth or raster word");
    return what;
}
int void_bs2_material_words(void)
{
    const int mode = MODE(replay_mode, "BIOSHOCK_RHI_REPLAY");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, material = MEM32(esp + 4u), opaque = MEM32(esp + 8u);
    words_plan p;
    if (!words_planned(&p, self, material, opaque)) return refused(&words_tally, mode);
    const leave_state l = { 0, MEM32(g_fs_base), MEM32(material + 16u) ? (MEM32(material + 8u) && !opaque) : self, esp + 12u, FK_CMP, 1, 0, 0 };
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        lifted_twin(sub_10C90300);
        tally_add(&words_tally, words_check(&p, leave_differs(words_tally.name, &l, &kept) ? "registers" : NULL));
        return 1;
    }
    words_commit(&p);
    leave(&l);
    return 1;
}

/* 10CD4560: copy of a binding record; the counted references of the elements are taken and given back one after the other. */
int void_bs2_copy_record(void)
{
    const int mode = MODE(replay_mode, "BIOSHOCK_RHI_REPLAY");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, to = g_ecx, from = MEM32(esp + 4u);
    const uint32_t *a = (const uint32_t *)GPTR(from + 4u), *b = (const uint32_t *)GPTR(to + 4u);
    uint32x4_t any = vdupq_n_u32(0);
    for (int i = 0; i < ELEMENTS; i += 4) any = vorrq_u32(any, vorrq_u32(vld4q_u32(a + 4 * i).val[1], vld4q_u32(b + 4 * i).val[1]));
    if (vmaxvq_u32(any) || from == to) return refused(&record_tally, mode);
    const leave_state l = { to, MEM32(from + 0x15Cu), MEM32(from + 0x160u), esp + 8u, FK_CMP, 1, 1, 0 };
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        lifted_twin(sub_10CD4560);
        const char *what = leave_differs(record_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(!memcmp(GPTR(from), GPTR(to), RECORD_BYTES), "record");
        tally_add(&record_tally, what);
        return 1;
    }
    memcpy(GPTR(to), GPTR(from), RECORD_BYTES);
    leave(&l);
    return 1;
}

enum { REPLAY_STREAMS = 16, REPLAY_TEXTURES = 16, REPLAY_VERTEX_TEXTURES = 10 };
typedef struct replay_plan {
    uint32_t self, record, renderer, rhi, ctx, vs, ps, vs_guest, streams, textures, vertex_textures, declaration, layout, index;
    words_plan words;
    texture_plan t[REPLAY_TEXTURES];
} replay_plan;

static void constants_copy(uint32_t ctx, uint32_t to, uint32_t used, uint32_t from, uint32_t first, uint32_t count)
{
    if (!count) return;
    memcpy(GPTR(MEM32(ctx + to) + 4u * first), GPTR(from), 4u * count);
    if (MEM32(ctx + used) < first + count) MEM32(ctx + used) = first + count;
}
static void replay_commit(r10_device *d, const replay_plan *p)
{
    const uint32_t self = p->self, ctx = p->ctx;
    const uint32_t *r = (const uint32_t *)GPTR(p->record);
#define R(o) r[(o) / 4]
    if (r10_noting()) {
        for (uint32_t o = 0x38; o <= 0x144u; o += 0x40) r10_note(&R(o));
        r10_note(&R(0x144)); r10_note(GPTR(R(0xF4))); r10_note(GPTR(R(0xE4) + 0x38u)); r10_note(GPTR(p->declaration + 0x844u));
        for (uint32_t i = 0; i < p->textures; ++i) {
            const uint32_t *e = (const uint32_t *)GPTR(R(0x108) + 16u * i);
            r10_note(e);
            if (e[0]) { r10_note(GPTR(e[0])); r10_note(GPTR(e[0] + 56u)); r10_note(GPTR(e[0] + 124u)); }
        }
        for (uint32_t o = 0; o < R(0x138) * 4u && o < 512u; o += 64) r10_note(GPTR(R(0x134) + o));
        for (uint32_t o = 0; o < R(0x12C) * 4u && o < 512u; o += 64) r10_note(GPTR(R(0x128) + o));
    }
    MEM32(self + 0x608u) = R(0x38); MEM32(self + 0x60Cu) = R(0x3C); MEM32(self + 0x5F8u) = p->record + 0x40u;
    const uint32_t kept = MEM32(p->renderer + 0x30u);
    memcpy(GPTR(p->renderer + 8u), &R(0x68), 112);
    MEM32(p->renderer + 0x30u) = kept;
    MEM32(self + 0x600u) = R(0xD8); MEM32(self + 0x5FCu) = R(0xDC); MEM32(self + 0x604u) = 0;
    MEM32(ctx + 0x164u) = 0;
    const uint32_t old_vs = MEM32(ctx + 0x6Cu);
    if (old_vs != p->vs) {
        r10_bind_shader(d, 0, p->vs_guest);
        if (p->vs) MEM32(p->vs - 4u) += 1u;
        MEM32(ctx + 0x6Cu) = p->vs;
        if (old_vs) MEM32(old_vs - 4u) -= 1u;
    }
    if (MEM32(ctx + 0x70u) != p->ps) {
        r10_bind_shader(d, 1, p->ps ? p->ps - 4u : 0);
        com_slot(ctx + 0x70u, p->ps);
    }
    MEM32(ctx + 0x74u) = R(0xF0);
    for (uint32_t i = 0; i < p->streams; ++i) {
        const uint32_t *s = (const uint32_t *)GPTR(R(0xF4) + 12u * i);
        const stream_plan plan = { s[0], s[1], s[2], 0 };
        if (stream_changes(ctx, i, &plan)) stream_commit(d, p->rhi, ctx, i, &plan);
    }
    MEM32(self + 0x5F4u) = p->declaration; MEM32(ctx + 0x68u) = p->declaration;
    r10_bind_layout(d, p->layout);
    MEM32(self + 0x5ECu) = R(0xE4); MEM32(self + 0x5F0u) = R(0xE8);
    if (MEM32(ctx + 0x138u) != p->index) {
        com_slot(ctx + 0x138u, p->index);
        if (!p->index) r10_bind_index(d, 0, 0x39, 0);
    }
    words_commit(&p->words);
    for (uint32_t i = 0; i < p->textures; ++i) texture_commit(d, &p->t[i]);
    for (uint32_t i = 0; i < p->vertex_textures; ++i) {
        const uint32_t *t = (const uint32_t *)GPTR(R(0x114) + 16u * i), texture = t[1], slot = t[2], at = ctx + 0x13Cu + 4u * slot, old = MEM32(at);
        if (texture && texture == old) continue;
        if (texture && texture != 8u) r10_vs_bind_texture(d, slot, MEM32(texture + 4u));   /* 1129AD90: none leaves the old one bound */
        if (texture) MEM32(texture - 4u) += 1u;
        MEM32(at) = texture;
        if (old) MEM32(old - 4u) -= 1u;
    }
    constants_copy(ctx, 0x2D8u, 0x2E8u, R(0x134), R(0x124), R(0x138));
    constants_copy(ctx, 0x2C0u, 0x2ECu, R(0x128), R(0x120), R(0x12C));
#undef R
}

static int replay_planned(replay_plan *p, uint32_t self, uint32_t record)
{
    const uint32_t *r = (const uint32_t *)GPTR(record);
#define R(o) r[(o) / 4]
    p->self = self; p->record = record; p->rhi = MEM32(RHI_POINTER); p->renderer = MEM32(self + 0x6E8u); p->ctx = MEM32(self + 0x26Cu) + CTX;
    const uint32_t ctx = p->ctx;
    if (!device_of(p->rhi) || (int32_t)R(0x144) > 0 || !(p->declaration = R(0xEC)) || !layout_of(p->declaration, &p->layout)) return 0;     /* +144: textures that are chosen now */
    p->vs = R(0x100); p->ps = R(0x104);
    p->vs_guest = p->vs == 0 || p->vs == 8u ? 0 : MEM32(p->vs);
    if (p->vs != MEM32(ctx + 0x6Cu) && MEM32(ctx + 0x6Cu) && (int32_t)MEM32(MEM32(ctx + 0x6Cu) - 4u) <= 1) return 0;
    p->streams = (int32_t)R(0xF0) > 0 ? R(0xF0) : 0;
    p->textures = (int32_t)R(0x10C) > 0 ? R(0x10C) : 0;
    p->vertex_textures = (int32_t)R(0x118) > 0 ? R(0x118) : 0;
    if (p->streams > REPLAY_STREAMS || p->textures > REPLAY_TEXTURES || p->vertex_textures > REPLAY_VERTEX_TEXTURES || R(0x138) > 4096u || R(0x12C) > 4096u) return 0;
    p->index = MEM32(R(0xE4) + 0x38u);
    if (!words_planned(&p->words, p->renderer, record + 0x68u, R(0x8C))) return 0;
    for (uint32_t i = 0; i < p->textures; ++i) {
        const uint32_t *e = (const uint32_t *)GPTR(R(0x108) + 16u * i);
        const uint32_t *tex = e[0] ? (const uint32_t *)GPTR(e[0]) : NULL;
        const uint32_t all = (uint32_t)((int32_t)(e[3] << 1) >> 17);
        uint32_t address[3] = { all, all, all }, filter = (uint32_t)(int32_t)(int16_t)e[3], bias = 0, flag = 0, texture = e[1];
        if (tex) {
            if (tex[1]) bias = MEM32(tex[1] + 0x14u);
            if (!(e[3] & 0x80000000u)) memcpy(address, tex + 31, 12);
            flag = tex[25] == 0; texture = tex[14];
        } else if (!texture) { address[0] = address[1] = address[2] = 1; filter = 2; }
        if (!texture_planned(&p->t[i], p->rhi, ctx, (e[2] & 0xFFFFu) | i << 16, address, filter, bias, flag, texture)) return 0;
    }
    /* No texture may lose its last reference: walk through the slots as the commit will. */
    uint32_t now[REPLAY_VERTEX_TEXTURES], taken[REPLAY_VERTEX_TEXTURES], given[REPLAY_VERTEX_TEXTURES], changes = 0;
    if (p->vertex_textures) memcpy(now, GPTR(ctx + 0x13Cu), sizeof now);
    for (uint32_t i = 0; i < p->vertex_textures; ++i) {
        const uint32_t *t = (const uint32_t *)GPTR(R(0x114) + 16u * i), texture = t[1], slot = t[2];
        if (slot >= REPLAY_VERTEX_TEXTURES) return 0;
        const uint32_t old = now[slot];
        if (texture && texture == old) continue;
        taken[changes] = texture; given[changes++] = old; now[slot] = texture;
        if (old) {
            int32_t left = (int32_t)MEM32(old - 4u);
            for (uint32_t k = 0; k < changes; ++k) left += (taken[k] == old) - (given[k] == old);
            if (left < 1) return 0;
        }
    }
    return 1;
#undef R
}

int void_bs2_replay_state(void)
{
    const int mode = MODE(replay_mode, "BIOSHOCK_RHI_REPLAY");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = MEM32(esp + 4u), record = g_ecx;
    replay_plan p;
    if (!replay_planned(&p, self, record)) return refused(&replay_tally, mode);
    r10_device *d = device_of(p.rhi);
    /* edx: left over from whatever branch came last; the only caller (10CD8564) calls 10CCFD10 next, which loads it first */
    const leave_state l = { 0, MEM32(g_fs_base), g_edx, esp + 12u, FK_CMP, 1, 0, 0 };

    if (__builtin_expect(mode == 2, 0)) {
        const uint32_t *r = (const uint32_t *)GPTR(record);
        const uint32_t ctx = p.ctx, old[3] = { MEM32(ctx + 0x6Cu), MEM32(ctx + 0x70u), MEM32(ctx + 0x138u) };
        uint32_t changed = 0;
        count_book book = { 0 };
        for (uint32_t i = 0; i < p.streams; ++i) {
            const stream_plan s = { MEM32(r[0xF4 / 4] + 12u * i), MEM32(r[0xF4 / 4] + 12u * i + 4u), MEM32(r[0xF4 / 4] + 12u * i + 8u), 0 };
            if (stream_changes(ctx, i, &s)) {
                changed |= 1u << i;
                book_move(&book, 1, MEM32(ctx + 0x78u + 12u * i), s.buffer); book_bind(&book, BOUND(d->st.vb[i].buf), s.buffer ? s.buffer - 4u : 0);
            }
        }
        book_move(&book, 0, old[0], p.vs); book_move(&book, 1, old[1], p.ps); book_move(&book, 1, old[2], p.index);
        if (old[0] != p.vs) book_bind(&book, BOUND(d->st.vs.shader), p.vs_guest);
        if (old[1] != p.ps) book_bind(&book, BOUND(d->st.ps.shader), p.ps ? p.ps - 4u : 0);
        if (old[2] != p.index && !p.index) book_bind(&book, BOUND(d->st.ib), 0);
        uint32_t vertex_was[REPLAY_VERTEX_TEXTURES], vertex_now[REPLAY_VERTEX_TEXTURES];
        memcpy(vertex_was, GPTR(ctx + 0x13Cu), sizeof vertex_was); memcpy(vertex_now, vertex_was, sizeof vertex_now);
        for (uint32_t i = 0; i < p.vertex_textures; ++i) {
            const uint32_t *t = (const uint32_t *)GPTR(r[0x114 / 4] + 16u * i);
            book_move(&book, 0, vertex_now[t[2]], t[1]); vertex_now[t[2]] = t[1];
        }
        const uint32_t instances = changed ? 1u : MEM32(p.rhi + 0x60u);
        const uint32_t ps_used = MEM32(ctx + 0x2E8u), vs_used = MEM32(ctx + 0x2ECu), renderer_word = MEM32(p.renderer + 0x30u);
        const kept_regs kept = kept_now();
        lifted_twin(sub_10CE70B0);
        leave_state seen = l;
        seen.edx = g_edx;
        const char *what = leave_differs(replay_tally.name, &seen, &kept) ? "registers" : NULL;
#define R(o) r[(o) / 4]
        CHECK(MEM32(self + 0x608u) == R(0x38) && MEM32(self + 0x60Cu) == R(0x3C) && MEM32(self + 0x5F8u) == record + 0x40u && MEM32(self + 0x600u) == R(0xD8) &&
              MEM32(self + 0x5FCu) == R(0xDC) && !MEM32(self + 0x604u) && MEM32(self + 0x5F4u) == p.declaration && MEM32(self + 0x5ECu) == R(0xE4) && MEM32(self + 0x5F0u) == R(0xE8), "current state");
        CHECK(!memcmp(GPTR(p.renderer + 8u), &R(0x68), 0x28) && !memcmp(GPTR(p.renderer + 0x34u), &R(0x94), 112 - 0x2C) && MEM32(p.renderer + 0x30u) == renderer_word, "material");
        CHECK(!MEM32(ctx + 0x164u) && MEM32(ctx + 0x6Cu) == p.vs && MEM32(ctx + 0x70u) == p.ps && MEM32(ctx + 0x74u) == R(0xF0) && MEM32(ctx + 0x68u) == p.declaration && MEM32(ctx + 0x138u) == p.index, "context");
        CHECK(old[0] == p.vs || (d->st.vs.shader ? d->st.vs.shader->obj.com.guest : 0) == p.vs_guest, "vertex shader");
        CHECK(old[1] == p.ps || (d->st.ps.shader ? d->st.ps.shader->obj.com.guest : 0) == (p.ps ? p.ps - 4u : 0), "pixel shader");
        CHECK((d->st.layout ? d->st.layout->obj.com.guest : 0) == p.layout, "input layout");
        CHECK(old[2] == p.index || p.index || (!d->st.ib && d->st.ib_format == 0x39u && !d->st.ib_offset), "index buffer");
        for (uint32_t i = 0; i < p.streams; ++i) {
            const stream_plan s = { MEM32(R(0xF4) + 12u * i), MEM32(R(0xF4) + 12u * i + 4u), MEM32(R(0xF4) + 12u * i + 8u), 0 };
            CHECK(!stream_changes(ctx, i, &s) && (!(changed >> i & 1u) || stream_bound(d, i, &s)), "stream");
        }
        what = words_check(&p.words, what);
        for (uint32_t i = 0; i < p.textures; ++i) {
            int again = 0;                          /* a later one of the same record took the texture slot */
            for (uint32_t k = i + 1; k < p.textures; ++k) again |= p.t[k].texture_slot == p.t[i].texture_slot;
            if (!again) what = texture_check(d, &p.t[i], what);
        }
        CHECK(!memcmp(vertex_now, GPTR(ctx + 0x13Cu), sizeof vertex_now), "vertex texture");
        for (uint32_t i = 0; i < REPLAY_VERTEX_TEXTURES; ++i) if (vertex_now[i] != vertex_was[i] && vertex_now[i] && vertex_now[i] != 8u) {
            const void *srv = d->st.vs.srv[i];              /* bound again: nothing may change */
            const uint32_t top = d->st.vs.srv_max, dirty = d->st.dirty;
            r10_vs_bind_texture(d, i, MEM32(vertex_now[i] + 4u));
            CHECK(srv == d->st.vs.srv[i] && top == d->st.vs.srv_max && dirty == d->st.dirty, "bound vertex texture");
        }
        CHECK(book_right(&book), "reference count");
        CHECK(MEM32(p.rhi + 0x60u) == instances, "instances");
        const uint32_t ps_end = R(0x138) ? R(0x124) + R(0x138) : 0, vs_end = R(0x12C) ? R(0x120) + R(0x12C) : 0;
        CHECK(!R(0x138) || !memcmp(GPTR(MEM32(ctx + 0x2D8u) + 4u * R(0x124)), GPTR(R(0x134)), 4u * R(0x138)), "pixel shader constants");
        CHECK(!R(0x12C) || !memcmp(GPTR(MEM32(ctx + 0x2C0u) + 4u * R(0x120)), GPTR(R(0x128)), 4u * R(0x12C)), "vertex shader constants");
        CHECK(MEM32(ctx + 0x2E8u) == (ps_used < ps_end ? ps_end : ps_used) && MEM32(ctx + 0x2ECu) == (vs_used < vs_end ? vs_end : vs_used), "constants in use");
#undef R
        tally_add(&replay_tally, what);
        return 1;
    }

    replay_commit(d, &p);
    leave(&l);
    return 1;
}

/* ------------------------------------------------------------------ shader GUID bits
 * 10A3D550 ors a value into a 128 bit set, 10C90000 / 10C970D0 add a number / a flag of the shader's GUID with it,
 * 10C90A90 / 10C90B80 the five states of the pixel shader's end. The builder: +0 name list (debug), +4 bits, +14 used bits. */
void sub_10A3D550(void); void sub_10C90000(void); void sub_10C970D0(void); void sub_10C90A90(void); void sub_10C90B80(void);
static int guid_mode = -1;
static tally guid_tally = { "shader GUID bits", 0, 0, 0 };

typedef struct guid_plan { uint32_t bits, used, count; uint64_t lo, hi, add_hi; uint32_t ecx; } guid_plan;
static inline int guid_planned(guid_plan *p, uint32_t bits, uint32_t value, uint32_t shift)
{
    if (shift >= 128u) return 0;
    const unsigned __int128 v = (unsigned __int128)value << shift;
    const uint64_t *b = (const uint64_t *)GPTR(bits);
    p->bits = bits; p->used = 0; p->add_hi = (uint64_t)(v >> 64); p->ecx = (uint32_t)((uint64_t)v >> 32);
    p->lo = b[0] | (uint64_t)v; p->hi = b[1] | p->add_hi;
    return 1;
}
static inline int guid_finish(const guid_plan *p, const leave_state *l, int mode, void (*lifted)(void))
{
    uint64_t *b = (uint64_t *)GPTR(p->bits);
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        lifted_twin(lifted);
        const char *what = leave_differs(guid_tally.name, l, &kept) ? "registers" : NULL;
        CHECK(b[0] == p->lo && b[1] == p->hi && (!p->used || MEM32(p->used) == p->count), "bits");
        tally_add(&guid_tally, what);
        return 1;
    }
    b[0] = p->lo; b[1] = p->hi;
    if (p->used) MEM32(p->used) = p->count;
    leave(l);
    return 1;
}
int void_bs2_guid_bits(void)
{
    const int mode = MODE(guid_mode, "BIOSHOCK_RHI_GUID");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp;
    guid_plan p;
    if (!guid_planned(&p, g_ecx, MEM32(esp + 4u), MEM32(esp + 8u))) return refused(&guid_tally, mode);
    const leave_state l = { (uint32_t)p.add_hi, p.ecx, (uint32_t)(p.add_hi >> 32), esp + 12u, FK_ADD, esp - 8u, 8u, 0 };
    return guid_finish(&p, &l, mode, sub_10A3D550);
}
int void_bs2_guid_number(void)
{
    const int mode = MODE(guid_mode, "BIOSHOCK_RHI_GUID");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, value = MEM32(esp + 8u), width = MEM32(esp + 12u), used = MEM32(self + 0x14u);
    guid_plan p;
    if (MEM32(self) || (int32_t)value >= (int32_t)(1u << (width & 31u)) || (int32_t)used >= (int32_t)(width + 127u) || !guid_planned(&p, self + 4u, value, used))
        return refused(&guid_tally, mode);
    p.used = self + 0x14u; p.count = used + width;
    const leave_state l = { self, MEM32(g_fs_base), (uint32_t)(p.add_hi >> 32), esp + 16u, FK_TEST, 0, 0, 0 };
    return guid_finish(&p, &l, mode, sub_10C90000);
}
int void_bs2_guid_flag(void)
{
    const int mode = MODE(guid_mode, "BIOSHOCK_RHI_GUID");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, value = MEM32(esp + 8u), used = MEM32(self + 0x14u);
    guid_plan p;
    if (MEM32(self) || (int32_t)value > 1 || !guid_planned(&p, self + 4u, value, used)) return refused(&guid_tally, mode);
    p.used = self + 0x14u; p.count = used + 1u;
    const leave_state l = { (uint32_t)p.add_hi, MEM32(g_fs_base), (uint32_t)(p.add_hi >> 32), esp + 12u, FK_TEST, 0, 0, 0 };
    return guid_finish(&p, &l, mode, sub_10C970D0);
}
/* Both without the name list write their numbers in one piece: four and five bits. */
static inline int guid_states(int five, void (*lifted)(void))
{
    const int mode = MODE(guid_mode, "BIOSHOCK_RHI_GUID");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, builder = MEM32(esp + 8u), used = MEM32(builder + 0x14u), distortion = MEM32(self + 0x1Cu) ? MEM32(self + 8u) : 0;
    const uint32_t value = five ? MEM32(self + 0xCu) | (distortion | (MEM32(self + 8u) == 3u ? 4u : 0)) << 1 : distortion | (MEM32(self + 0x70u) | MEM32(self + 0xCu) << 1) << 2;
    guid_plan p;
    if (MEM32(builder) || !guid_planned(&p, builder + 4u, value, used)) return refused(&guid_tally, mode);
    p.used = builder + 0x14u; p.count = used + (five ? 5u : 4u);
    const leave_state l = { (uint32_t)p.add_hi, p.ecx, (uint32_t)(p.add_hi >> 32), esp + 16u, FK_ADD, used, five ? 5u : 4u, 0 };
    return guid_finish(&p, &l, mode, lifted);
}
int void_bs2_guid_post4(void) { return guid_states(0, sub_10C90A90); }
int void_bs2_guid_post5(void) { return guid_states(1, sub_10C90B80); }

/* ------------------------------------------------------------------ transforms and matrix constants
 * The transform manager (10C8FC40): +1C matrices of 64 bytes, +20 number, +34 bits of those that have to be computed.
 * A constant bank of the command context: +0 lowest, +4 highest used float, +8 the floats. The writers put the columns of a matrix
 * at the registers a shader's parameter map names (-1: not used) and widen the bank's range. */
#define CONSTANT_WIDTH4 0x116CD7E0u     /* floats of one register: 4 (a variable of the image) */
#define CONSTANT_WIDTH3 0x116CD7DCu     /* 3 */
void sub_10C8FC40(void); void sub_10C951B0(void); void sub_10C98510(void); void sub_10C91300(void); void sub_10C90C90(void); void sub_10C95590(void);
static int constants_mode = -1;
static tally matrix_tally = { "matrix constants", 0, 0, 0 }, shader_texture_tally = { "shader texture", 0, 0, 0 };

/* A guest function in the middle of a plan: only for functions that the original calls at this point as well and that find their work done
 * when they are called again (they fill a cache). The registers are those of before, except for XMM and x87, which the original leaves like this too. */
static uint32_t guest_cached(void (*f)(void), uint32_t self, uint32_t argument)
{
    const uint32_t kept[] = { g_eax, g_ecx, g_edx, g_esp, g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    g_ecx = self;
    MEM32(g_esp - 4u) = argument; MEM32(g_esp - 8u) = 0; g_esp -= 8u;
    f();
    const uint32_t result = g_eax;
    g_eax = kept[0]; g_ecx = kept[1]; g_edx = kept[2]; g_esp = kept[3]; g_flag_k = kept[4]; g_flag_a = kept[5]; g_flag_b = kept[6]; g_flag_cf = kept[7];
    return result;
}
static inline uint32_t transform_at(uint32_t manager, uint32_t type)
{
    if (__builtin_expect((int32_t)type >= (int32_t)MEM32(manager + 0x20u) || (MEM32(manager + 0x34u) & 1u << (type & 31u)), 0))
        return guest_cached(sub_10C8FC40, manager, type);
    return MEM32(manager + 0x1Cu) + (type << 6);
}
typedef struct bank_plan { uint32_t bank, floats; int32_t lo, hi, before, end; uint32_t bad; int n; struct { uint32_t to; int lanes; uint32x4_t v; } row[12]; } bank_plan;
static inline void bank_open(bank_plan *p, uint32_t bank)
{
    p->bank = bank; p->lo = (int32_t)MEM32(bank); p->hi = (int32_t)MEM32(bank + 4u); p->floats = MEM32(bank + 8u); p->bad = 0; p->n = 0; p->before = p->end = 0;
}
static inline void bank_put(bank_plan *p, int32_t at, uint32_t width_cell, uint32x4_t v, int lanes)
{
    const int32_t end = at + (int32_t)MEM32(width_cell);
    if (p->lo > at) p->lo = at;
    if (p->hi < at) p->hi = at;
    p->before = p->hi; p->end = end;
    if (p->lo > end) p->lo = end;
    if (p->hi < end) p->hi = end;
    const uint32_t to = p->floats + 4u * (uint32_t)at;
    p->bad |= to + 16u > p->bank && to < p->bank + 12u;
    p->row[p->n].to = to; p->row[p->n].lanes = lanes; p->row[p->n++].v = v;
}
static inline uint32x4x4_t bank_matrix(bank_plan *p, int32_t at, uint32_t matrix, int columns)
{
    const uint32x4x4_t m = vld4q_u32((const uint32_t *)GPTR(matrix));      /* val[c] = column c */
    for (int c = 0; c < columns; ++c) bank_put(p, at + 4 * c, CONSTANT_WIDTH4, m.val[c], 4);
    return m;
}
/* x: the XMM registers that the original leaves behind, set: which */
static int bank_finish(const bank_plan *p, const leave_state *l, const uint32x4_t x[4], uint32_t set, int mode, void (*lifted)(void))
{
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        lifted_twin(lifted);
        const char *what = leave_differs(matrix_tally.name, l, &kept) ? "registers" : NULL;
        CHECK(MEM32(p->bank) == (uint32_t)p->lo && MEM32(p->bank + 4u) == (uint32_t)p->hi, "range");
        for (int i = 0; i < p->n; ++i) {
            int again = 0;
            for (int k = i + 1; k < p->n; ++k) again |= p->row[k].to - p->row[i].to + 12u < 28u;
            CHECK(again || !memcmp(GPTR(p->row[i].to), &p->row[i].v, 4u * (uint32_t)p->row[i].lanes), "constants");
        }
        for (int i = 0; i < 4; ++i) CHECK(!(set >> i & 1u) || !memcmp(&g_xmm[i], &x[i], 16), "xmm");
        tally_add(&matrix_tally, what);
        return 1;
    }
    for (int i = 0; i < p->n; ++i) {
        uint32_t *to = (uint32_t *)GPTR(p->row[i].to);
        if (p->row[i].lanes == 4) vst1q_u32(to, p->row[i].v);
        else { vst1_u32(to, vget_low_u32(p->row[i].v)); to[2] = vgetq_lane_u32(p->row[i].v, 2); }
    }
    if (p->n) { MEM32(p->bank) = (uint32_t)p->lo; MEM32(p->bank + 4u) = (uint32_t)p->hi; }
    for (int i = 0; i < 4; ++i) if (set >> i & 1u) vst1q_u32(g_xmm[i].u32, x[i]);
    leave(l);
    return 1;
}
static inline void leave_cmp(leave_state *l, uint32_t a, uint32_t b) { l->fk = FK_CMP; l->fa = a; l->fb = b; l->fcf = a < b; }
/* movss: one lane, the others zero */
static inline void lanes_out(uint32x4_t x[4], uint32x4_t v, int n) { for (int i = 0; i < n; ++i) { const uint32_t w[4] = { ((const uint32_t *)&v)[i], 0, 0, 0 }; x[i] = vld1q_u32(w); } }

/* 10C98510: view-projection matrix (four columns), camera position, one more vector; vertex shader bank */
int void_bs2_matrix_view(void)
{
    const int mode = MODE(constants_mode, "BIOSHOCK_RHI_CONSTANTS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, map = MEM32(esp + 8u), record = MEM32(esp + 12u), context = record ? MEM32(record + 0x15Cu) : 0;
    if (!context) return refused(&matrix_tally, mode); /* the original reads neither when the map has no used entry */
    const uint32_t registers = MEM32(map);
    const int32_t n = (int32_t)MEM32(map + 4u);
    leave_state l = { map, g_ecx, g_edx, esp + 16u, 0, 0, 0, 0 };
    uint32x4_t x[4];
    uint32_t set = 0;
    bank_plan p;
    bank_open(&p, context + 0x2318u);
    if (n > 0) {
        const int32_t at = (int32_t)MEM32(registers);
        l.ecx = registers;
        if (at != -1) {
            const uint32x4x4_t m = bank_matrix(&p, at, transform_at(MEM32(context + 0x2040u), 2), 4);
            l.ecx = (uint32_t)p.hi; l.edx = (uint32_t)p.end;
            lanes_out(x, m.val[3], 4); set = 15;
        }
    }
    leave_cmp(&l, (uint32_t)n, 1u);
    if (n > 1) {
        const int32_t at = (int32_t)MEM32(registers + 4u);
        l.ecx = registers;
        if (at != -1) {
            const uint32x4_t v = vld1q_u32((const uint32_t *)GPTR(guest_cached(sub_10C951B0, MEM32(context + 0x2040u), 0)));
            l.edx = (uint32_t)p.hi;
            bank_put(&p, at, CONSTANT_WIDTH3, v, 3);
            l.ecx = (uint32_t)p.hi;
            lanes_out(x, v, 3); set |= 7;
        }
    }
    leave_cmp(&l, (uint32_t)n, 2u);
    if (n > 2) {
        const int32_t at = (int32_t)MEM32(registers + 8u);
        l.edx = (uint32_t)at;
        leave_cmp(&l, (uint32_t)at, 0xFFFFFFFFu);
        if (at != -1) {
            const uint32x4_t v = MEM32(context + 0x2060u) ? vld1q_u32((const uint32_t *)GPTR(context + 0x2064u)) : vdupq_n_u32(0);
            bank_put(&p, at, CONSTANT_WIDTH4, v, 4);
            l.eax = context; l.ecx = (uint32_t)p.lo; l.edx = (uint32_t)p.hi;
            leave_cmp(&l, (uint32_t)p.before, (uint32_t)p.end);
            lanes_out(x, v, 4); set = 15;
        }
    }
    if (p.bad) return refused(&matrix_tally, mode);
    return bank_finish(&p, &l, x, set, mode, sub_10C98510);
}

/* 10C91300: screen matrices of the vertex shader (two columns of transform 6, three of 7) */
int void_bs2_matrix_screen(void)
{
    const int mode = MODE(constants_mode, "BIOSHOCK_RHI_CONSTANTS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, map = MEM32(esp + 4u), record = MEM32(esp + 8u), context = record ? MEM32(record + 0x15Cu) : 0;
    if (!context) return refused(&matrix_tally, mode);
    const uint32_t registers = MEM32(map);
    const int32_t n = (int32_t)MEM32(map + 4u);
    leave_state l = { g_eax, self, g_edx, esp + 12u, 0, 0, 0, 0 };
    uint32x4_t x[4];
    uint32_t set = 0;
    bank_plan p;
    bank_open(&p, context + 0x2318u);
    if (n > 0) {
        const int32_t at = (int32_t)MEM32(registers);
        l.eax = registers;
        if (at != -1) {
            const uint32x4x4_t m = bank_matrix(&p, at, transform_at(MEM32(MEM32(self + 4u) + 0x6E0u), 6), 2);
            l.eax = p.row[1].to; l.edx = (uint32_t)p.lo;
            lanes_out(x, vdupq_laneq_u32(m.val[1], 3), 1); set = 1;
        }
    }
    leave_cmp(&l, (uint32_t)n, 4u);
    if (n > 4) {
        const int32_t at = (int32_t)MEM32(registers + 0x10u);
        l.eax = registers;
        leave_cmp(&l, (uint32_t)at, 0xFFFFFFFFu);
        if (at != -1) {
            const uint32x4x4_t m = bank_matrix(&p, at, transform_at(MEM32(MEM32(self + 4u) + 0x6E0u), 7), 3);
            l.eax = p.bank; l.ecx = (uint32_t)p.hi; l.edx = (uint32_t)p.lo;
            leave_cmp(&l, (uint32_t)p.before, (uint32_t)p.end);
            lanes_out(x, m.val[2], 4); set = 15;
        }
    }
    if (p.bad) return refused(&matrix_tally, mode);
    return bank_finish(&p, &l, x, set, mode, sub_10C91300);
}

/* 10C90C90: the same for the pixel shader (three columns of transform 7, depth column of transform 3) */
int void_bs2_matrix_pixel(void)
{
    const int mode = MODE(constants_mode, "BIOSHOCK_RHI_CONSTANTS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, map = MEM32(esp + 4u), record = MEM32(esp + 8u), context = record ? MEM32(record + 0x15Cu) : 0;
    if (!context) return refused(&matrix_tally, mode);
    const uint32_t registers = MEM32(map), owner = MEM32(self + 4u);
    const int32_t n = (int32_t)MEM32(map + 4u);
    leave_state l = { owner, MEM32(owner + 0x26Cu), g_edx, esp + 12u, 0, 0, 0, 0 };
    uint32x4_t x[4];
    uint32_t set = 0;
    bank_plan p;
    bank_open(&p, context + 0x2330u);
    if (n > 4 && MEM32(registers + 0x10u) != 0xFFFFFFFFu) {
        const uint32x4x4_t m = bank_matrix(&p, (int32_t)MEM32(registers + 0x10u), transform_at(MEM32(owner + 0x6E0u), 7), 3);
        l.edx = (uint32_t)p.lo;
        lanes_out(x, m.val[2], 4); set = 15;
    }
    const uint32_t depth = MEM32(l.ecx + 0x160u);
    leave_cmp(&l, depth, 0);
    if (depth) {
        leave_cmp(&l, (uint32_t)n, 8u);
        if (n > 8) {
            const int32_t at = (int32_t)MEM32(registers + 0x20u);
            l.edx = registers;
            leave_cmp(&l, (uint32_t)at, 0xFFFFFFFFu);
            if (at != -1) {
                const uint32_t *m = (const uint32_t *)GPTR(transform_at(MEM32(context + 0x2040u), 3));
                const uint32_t w[4] = { m[10], m[14], MEM32(0x1148C374u), 0 };
                bank_put(&p, at, CONSTANT_WIDTH3, vld1q_u32(w), 3);
                l.eax = p.bank; l.ecx = (uint32_t)p.hi; l.edx = (uint32_t)p.lo;
                leave_cmp(&l, (uint32_t)p.before, (uint32_t)p.end);
                const uint32_t out[2][4] = { { w[2] }, { w[1] } };
                x[0] = vld1q_u32(out[0]); x[1] = vld1q_u32(out[1]); set |= 3;
            }
        }
    }
    if (p.bad) return refused(&matrix_tally, mode);
    return bank_finish(&p, &l, x, set, mode, sub_10C90C90);
}

/* 10C95590: texture of a shader at a slot, through 10CCE0B0, and its note in the binding record (when one is being recorded) */
int void_bs2_shader_texture(void)
{
    const int mode = MODE(constants_mode, "BIOSHOCK_RHI_CONSTANTS");
    if (!mode || inside) return 0;
    const uint32_t esp = g_esp, self = g_ecx, slots = MEM32(esp + 4u), texture = MEM32(esp + 8u), filter = MEM32(esp + 12u), rhi = MEM32(RHI_POINTER);
    const uint32_t *t = (const uint32_t *)GPTR(texture);
    const uint32_t owner = MEM32(self), e = self + 4u + 16u * (slots >> 16), bias = t[1] ? MEM32(t[1] + 0x14u) : 0;
    r10_device *d = device_of(rhi);
    texture_plan p;
    if (!d || MEM32(0x1184164Cu) || (slots >> 16) >= ELEMENTS || (owner && MEM32(e + 4u)) ||
        !texture_planned(&p, rhi, MEM32(self + 0x160u), slots, t + 31, filter, bias, t[25] == 0, t[14])) return refused(&shader_texture_tally, mode);
    leave_state l = { p.state, slots & 0xFFFFu, RHI_VTABLE, esp + 16u, FK_CMP, 0, 0, 0 };
    const uint32_t used = MEM32(self + 0x144u), last = (slots >> 16) + 1u, count = (int32_t)used >= (int32_t)last ? used : last, word = (MEM32(e + 12u) & 0xFFFF0000u) | (filter & 0xFFFFu);
    if (owner) { l.eax = 0; l.ecx = (used & 0xFFFF0000u) | (filter & 0xFFFFu); l.edx = slots & 0xFFFFu; l.fk = FK_TEST; l.fa = word; l.fb = 0xFFFFu; }
    if (__builtin_expect(mode == 2, 0)) {
        const kept_regs kept = kept_now();
        const uint32_t references = MEM32(p.state - 4u);
        lifted_twin(sub_10C95590);
        const char *what = leave_differs(shader_texture_tally.name, &l, &kept) ? "registers" : NULL;
        CHECK(MEM32(p.state - 4u) == references, "reference count");
        CHECK(g_xmm[0].u32[0] == p.bias && !g_xmm[0].u32[1] && !g_xmm[0].u64[1], "xmm0");
        if (owner) CHECK(MEM32(self + 0x144u) == count && MEM32(e) == texture && !MEM32(e + 4u) && MEM32(e + 8u) == (slots & 0xFFFFu) && MEM32(e + 12u) == (filter & 0xFFFFu), "record");
        tally_add(&shader_texture_tally, texture_check(d, &p, what));
        return 1;
    }
    r10_note(t); r10_note(t + 14); r10_note(t + 31);
    if (t[1]) r10_note(GPTR(t[1] + 0x14u));
    texture_commit(d, &p);
    if (owner) { MEM32(self + 0x144u) = count; MEM32(e) = texture; MEM32(e + 8u) = slots & 0xFFFFu; MEM32(e + 12u) = filter & 0xFFFFu; }
    leave(&l);
    return 1;
}
