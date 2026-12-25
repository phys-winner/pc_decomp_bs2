/* Native leaves of the engine's renderer (render10/r10_engine_bs2.c) against the lifted code: registers, flags, XMM,
 * x87 state, every guest byte and the device state with its reference counts. tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include "../android/render10/r10_device.c"
#undef MODE
#include "../android/render10/r10_engine_bs2.c"
#include "../android/render10/r10_ahead.c"
#include "r10_ahead_notes.h"

void sub_10CCE0B0(void);

enum { STACK = 0x100000, STACK_SIZE = 0x8000, OBJ = 0x200000, OBJ_SIZE = 0x20000, TIB = 0x180000,
       CMD = OBJ, HEAD = OBJ + 0x1000, NODES = OBJ + 0x1100, RHI = OBJ + 0x2000, STATES = OBJ + 0x3000, ENTRIES = OBJ + 0x4000,
       HASH = OBJ + 0x5000, TEXTURES = OBJ + 0x5400, COM = OBJ + 0x6000, RECORD = OBJ + 0x8000, COUNTED = OBJ + 0x9000, TEXT = OBJ + 0xA000,
       DEVICE_VTABLE = OBJ + 0xF000, METHODS = 0xF0000000 };

static struct host_side {
    r10_device device;
    r10_resource res[6];
    r10_view srv[12], rtv[4];
    r10_state_object sampler[10];
} H;

/* ---- the COM layer, enough for the device */
static uint32_t com_next;
static void com_make(void *object, r10_kind kind)
{
    r10_object *o = (r10_object *)object;
    const uint32_t guest = COM + 32u * com_next++, index = com_next;
    o->kind = kind; o->com.guest = guest; o->com.refs = 1000;
    MEM32(guest) = DEVICE_VTABLE; MEM32(guest + 4) = index;
    MEM32(guest + 8) = (uint32_t)(uintptr_t)o; MEM32(guest + 12) = (uint32_t)((uint64_t)(uintptr_t)o >> 32);
    MEM32(guest + 16) = VOID_COM_SEAL(guest, index);
}
void *void_com_host_checked(uint32_t guest) { fprintf(stderr, "bad object %08X\n", guest); abort(); }
uint32_t void_com_addref(void_com_object *o) { return (uint32_t)++o->refs; }
uint32_t void_com_release(void_com_object *o) { return (uint32_t)--o->refs; }
static unsigned lines;
void void_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    if (strstr(format, "different") || strstr(format, "differ")) { vfprintf(stderr, format, ap); fputc('\n', stderr); }
    va_end(ap);
    ++lines;
}

/* PSSetShaderResources / PSSetSamplers as they were before this package: the reference */
COM_METHOD(old, PSSetShaderResources, 4)
{
    r10_device *d = dev();
    r10_stage_state *s = &d->st.ps;
    for (uint32_t i = 0; i < ARG(2) && ARG(1) + i < R10_SRV_SLOTS; ++i) {
        uint32_t g = ARG(3) ? MEM32(ARG(3) + 4 * i) : 0;
        r10_view *v = NULL;
        if (g) { r10_object *o = (r10_object *)void_com_host(g); if (o->kind == R10_KIND_SRV) v = (r10_view *)o; }
        if (v && bound_as_target(d, v)) v = NULL;
        if (v != s->srv[ARG(1) + i]) { SET_REF(s->srv[ARG(1) + i], v); d->st.dirty |= R10_DIRTY_PS_RESOURCES; }
        if (v && ARG(1) + i + 1 > s->srv_max) s->srv_max = ARG(1) + i + 1;
    }
    while (s->srv_max && !s->srv[s->srv_max - 1]) --s->srv_max;
    return 0;
}
COM_METHOD(old, PSSetSamplers, 4)
{
    r10_device *d = dev();
    for (uint32_t i = 0; i < ARG(2) && ARG(1) + i < R10_SAMPLER_SLOTS; ++i) {
        uint32_t g = ARG(3) ? MEM32(ARG(3) + 4 * i) : 0;
        r10_state_object *v = g ? (r10_state_object *)r10_object_from(g, R10_KIND_SAMPLER) : NULL;
        if (v != d->st.ps.sampler[ARG(1) + i]) { SET_REF(d->st.ps.sampler[ARG(1) + i], v); d->st.dirty |= R10_DIRTY_PS_RESOURCES; }
    }
    return 0;
}
void (*lifted_host_lookup(uint32_t va))(void)
{
    if (va == METHODS + 4 * 4) return old_PSSetShaderResources;
    if (va == METHODS + 4 * 6) return old_PSSetSamplers;
    if (va == METHODS + 4 * 104) return NULL;
    return NULL;
}

/* ---- scenes */
static uint32_t dll(uint32_t va) { return va; }
static void rhi_vtable(void)
{
    MEM32(RHI_VTABLE + 0xD8) = 0x112A4640u; MEM32(RHI_VTABLE + 0xDC) = 0x112A45E0u;
    MEM32(RHI_VTABLE + 0x248) = 0x1129E760u; MEM32(RHI_VTABLE + 0x268) = 0x1129EDB0u; MEM32(RHI_VTABLE + 0x298) = 0x1129E780u;
    for (int i = 0; i < 98; ++i) MEM32(DEVICE_VTABLE + 4 * i) = METHODS + 4 * i;
}

static uint32_t keys[2][64];
static int nodes;
static void tree_add(uint32_t lo, uint32_t hi, uint32_t state)
{
    uint32_t at = MEM32(HEAD + 4), parent = HEAD;
    int left = 0;
    while (!MEM8(at + 0x19)) {
        if (MEM32(at + 0xC) == lo && MEM32(at + 0x10) == hi) return;
        parent = at;
        left = MEM32(at + 0x10) > hi || (MEM32(at + 0x10) == hi && MEM32(at + 0xC) > lo);
        at = MEM32(at + (left ? 0 : 8));
    }
    const uint32_t n = NODES + 32 * nodes;
    keys[0][nodes] = lo; keys[1][nodes] = hi; ++nodes;
    MEM32(n) = HEAD; MEM32(n + 4) = parent; MEM32(n + 8) = HEAD; MEM32(n + 0xC) = lo; MEM32(n + 0x10) = hi; MEM32(n + 0x14) = state;
    MEM8(n + 0x18) = 1; MEM8(n + 0x19) = 0;
    if (parent == HEAD) MEM32(HEAD + 4) = n; else MEM32(parent + (left ? 0 : 8)) = n;
}

static uint32_t state_at(uint32_t i) { return STATES + 80 * i + 8; }
static void desc_make(uint32_t at, int few)
{
    for (int k = 0; k < 13; ++k) MEM32(at + 4 * k) = few ? below(2) * 0x15 : rnd();
    if (few && below(2)) for (int k = 1; k < 13; ++k) MEM32(at + 4 * k) = 0;
}

static void scene(void)
{
    memset(GPTR(OBJ), 0, OBJ_SIZE);
    memset(&H, 0, sizeof H);
    const int nodes_before = nodes;
    com_next = 0; nodes = 0;
    for (uint32_t i = 0; i < 0x400; ++i) MEM32(CMD + 4 * i) = rnd();
    com_make(&H.device, R10_KIND_DEVICE);
    for (int i = 0; i < 6; ++i) { com_make(&H.res[i], R10_KIND_TEXTURE2D); H.res[i].desc.dim = i == 5 ? R10_DIM_BUFFER : R10_DIM_BUFFER + 2; }
    for (int i = 0; i < 12; ++i) {
        com_make(&H.srv[i], i == 11 ? R10_KIND_RTV : R10_KIND_SRV);
        H.srv[i].res = &H.res[below(6)]; H.srv[i].mips = 1 + below(3); H.srv[i].layers = 1; H.srv[i].first_mip = below(3);
    }
    for (int i = 0; i < 4; ++i) {
        com_make(&H.rtv[i], R10_KIND_RTV);
        H.rtv[i].res = &H.res[below(6)]; H.rtv[i].mips = 1; H.rtv[i].layers = 1; H.rtv[i].first_mip = below(3);
    }
    for (int i = 0; i < 10; ++i) com_make(&H.sampler[i], R10_KIND_SAMPLER);
    MEM32(RHI_POINTER) = RHI; MEM32(RHI) = RHI_VTABLE; MEM32(RHI + 8) = H.device.obj.com.guest;
    /* the state objects and the sampler cache with a random part of their descriptions */
    const uint32_t hash_size = 1u << below(5), states = 1 + below(12);
    uint32_t count = 0;
    for (uint32_t i = 0; i < hash_size; ++i) MEM32(HASH + 4 * i) = 0xFFFFFFFFu;
    MEM32(RHI + 0x194) = ENTRIES; MEM32(RHI + 0x1A0) = HASH; MEM32(RHI + 0x1A4) = hash_size;
    for (uint32_t i = 0; i < states; ++i) {
        const uint32_t v = state_at(i);
        MEM32(v - 8) = 0x1160BBBBu; MEM32(v - 4) = below(20) ? 1 + below(3) : 0;
        desc_make(v, 1);
        int known = below(8) == 0;
        for (uint32_t k = 0; k < count && !known; ++k) known = !memcmp(GPTR(ENTRIES + 60 * k + 4), GPTR(v), 52);
        if (known) continue;
        const uint32_t e = ENTRIES + 60 * count, slot = HASH + 4 * (MEM32(v) & (hash_size - 1));
        MEM32(e) = MEM32(slot); memcpy(GPTR(e + 4), GPTR(v), 52);
        MEM32(e + 56) = below(12) ? H.sampler[below(10)].obj.com.guest : 0;
        MEM32(slot) = count++;
    }
    MEM32(RHI + 0x198) = count;
    /* the map */
    MEM32(CMD + 0x1C0) = HEAD; MEM32(HEAD) = HEAD; MEM32(HEAD + 4) = HEAD; MEM32(HEAD + 8) = HEAD; MEM8(HEAD + 0x19) = 1;
    for (int i = 0; i < 16; ++i) { MEM32(CMD + 0x1C8 + 8 * i) &= below(4) ? 0x7FF : 0xFFF; MEM32(CMD + 0x1CC + 8 * i) &= 0xF800u >> below(5); }
    for (int i = below(40); i > 0; --i)
        tree_add(rnd() & 0x7FF & (below(2) ? 0x249 : 0x7FF), below(3) ? (below(2) << 11) : rnd() & 0xF800, below(15) ? state_at(below(states)) : 0);
    static uint32_t maps_made;      /* the engine only adds to its map: another map never has the size of the one before */
    MEM32(CMD + 0x1C4) = 256u * ++maps_made + (uint32_t)nodes;
    for (int i = nodes; i < nodes_before; ++i) {        /* nodes of the map before lie about, not in the tree: the memo must have forgotten them */
        const uint32_t n = NODES + 32 * i;
        MEM32(n) = HEAD; MEM32(n + 4) = HEAD; MEM32(n + 8) = HEAD; MEM32(n + 0xC) = keys[0][i]; MEM32(n + 0x10) = keys[1][i];
        MEM32(n + 0x14) = state_at(below(states));
    }
    for (int i = 0; i < 8; ++i) MEM32(TEXTURES + 32 * i + 4) = below(6) ? H.srv[below(12)].obj.com.guest : 0;
    /* bindings already on the device */
    r10_state *st = &H.device.st;
    st->rtv_count = below(3);
    for (uint32_t i = 0; i < st->rtv_count; ++i) st->rtv[i] = &H.rtv[below(4)];
    if (below(2)) st->dsv = &H.rtv[below(4)];
    for (int i = 0; i < 16; ++i) {
        r10_view *v = &H.srv[below(11)];
        if (below(3) && !bound_as_target(&H.device, v)) { st->ps.srv[i] = v; st->ps.srv_max = i + 1; }
        if (below(3)) st->ps.sampler[i] = &H.sampler[below(10)];
    }
}

static void registers(void)
{
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = below(2);
    g_esp = STACK + STACK_SIZE - 0x100 - 4 * below(8);
    MEM32(g_fs_base) = STACK + STACK_SIZE - 0x40;
    for (int i = 0; i < 8; ++i) { g_xmm[i].u64[0] = rnd(); g_xmm[i].u64[1] = rnd(); }
    for (int i = 0; i < 16; ++i) MEM32(g_esp + 4 * i) = rnd();
}

static unsigned taken[8], cases[8];

static void textures(void)
{
    registers();
    g_ecx = CMD;
    const uint32_t slot = below(60) ? below(16) : 16 + below(3), texture_slot = below(60) ? below(3) ? slot : below(16) : 16 + below(3);
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4);
    arg[0] = slot << 16 | texture_slot;
    if (nodes && below(6) && slot < 16) {      /* aim at a key of the map */
        const int n = below(nodes);
        const uint32_t lo = keys[0][n], hi = keys[1][n], junk = below(2) ? rnd() : 0;
        arg[1] = (lo & 7) | (junk & ~7u); arg[2] = (lo >> 3 & 7) | (junk & ~7u); arg[3] = (lo >> 6 & 7) | (junk & ~7u);
        arg[4] = (lo >> 9 & 3) | (junk & ~3u); arg[6] = (hi >> 11 & 1) | (junk & ~1u);
        if (below(8)) { MEM32(CMD + 0x1C8 + 8 * slot) = lo; MEM32(CMD + 0x1CC + 8 * slot) = below(2) ? hi : hi ^ 0x800; }
    } else for (int i = 1; i < 7; ++i) arg[i] = below(8);
    static const uint32_t odd[] = { 0, 0x80000000u, 1, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 0xFF812345u, 0x3F800000u };
    arg[5] = below(3) ? (uint32_t)(int32_t)rnd() & 0xBFFFFFFFu : odd[below(9)];
    arg[7] = below(8) ? TEXTURES + 32 * below(8) : 8 * below(2);
    if (below(200) == 0) MEM32(RHI) = RHI_VTABLE + 4;
    taken[0] += same_result("textures", void_bs2_set_texture, sub_10CCE0B0);
    MEM32(RHI) = RHI_VTABLE;
    ++cases[0];
    /* a state object that changes its description at the same address */
    if (below(10) == 0) { uint32_t v = state_at(below(6)); if (below(2)) desc_make(v, 1); else memcpy(GPTR(v), GPTR(state_at(below(6))), 52); }
}

static void record(void)
{
    MEM32(RHI_POINTER) = RHI; MEM32(RHI) = below(50) ? RHI_VTABLE : 0x11111110u;
    if (MEM32(RHI) != RHI_VTABLE) MEM32(0x11111110u + 0x268) = 0x1129EDB0u;
    for (uint32_t i = 0; i < 0x170 / 4; ++i) MEM32(RECORD + 4 * i) = rnd();
    const int full = below(3);
    for (int i = 0; i < 6; ++i) { MEM32(COUNTED + 32 * i) = 0; MEM32(COUNTED + 32 * i + 4) = 1 + below(30); }
    for (int i = 0; i < ELEMENTS; ++i) MEM32(RECORD + 8 + 16 * i) = full && below(full * 4) == 0 ? COUNTED + 32 * below(6) + 8 : 0;
    if (below(3) == 0) MEM32(RECORD) = 0;
    registers();
    g_ecx = RECORD;
    if (below(3) == 0) MEM32(g_esp + 8) = 0;
}
static void bindings_case(void)
{
    static int (*const native[3])(void) = { void_bs2_bindings_new, void_bs2_bindings_reset, void_bs2_bindings_free };
    static void (*const lifted[3])(void) = { sub_10C85D90, sub_10C839E0, sub_10C84C40 };
    const int what = below(3);
    record();
    /* the lifted code would destroy an object whose last reference goes: the native one has to refuse exactly then */
    int dies = 0;
    if (what && (what == 2 || MEM32(RECORD)))
        for (int i = 0; i < 6; ++i) {
            uint32_t n = 0;
            for (int k = 0; k < ELEMENTS; ++k) n += MEM32(RECORD + 8 + 16 * k) == COUNTED + 32u * i + 8;
            if (n >= MEM32(COUNTED + 32 * i + 4) && n) dies = 1;
        }
    const int got = same_result("bindings", native[what], lifted[what]);
    if (dies && got) { fprintf(stderr, "bindings: a last reference was taken\n"); exit(1); }
    if (!dies && !got && MEM32(RHI) == RHI_VTABLE) { fprintf(stderr, "bindings: refused without need\n"); exit(1); }
    taken[1 + what] += got; ++cases[1 + what];
}

static void compare_case(void)
{
    const uint32_t a = TEXT + below(20), b = TEXT + 0x400 + below(20), n = below(4) ? below(90) : 52;
    for (uint32_t i = 0; i < 100; ++i) MEM8(a + i) = MEM8(b + i) = (uint8_t)rnd();
    for (int i = below(3); i > 0; --i) MEM8(b + below(95)) = (uint8_t)rnd();
    registers();
    MEM32(g_esp + 4) = a; MEM32(g_esp + 8) = below(20) ? b : a; MEM32(g_esp + 12) = n;
    taken[4] += same_result("memcmp", void_bs2_memcmp, sub_10D11AA0); ++cases[4];
}

/* the shader of a draw as hints: exactly the lines that 10C93BE0 reads next, and nothing of a shader without its four maps */
static void note_shader_case(void)
{
    const uint32_t at = TEXT + 0x100, maps = at + 0x40, map = at + 0x80;
    for (uint32_t i = 0; i < 0x200; i += 4) MEM32(at + i) = 0xFFFFFF00u;
    const uint32_t modules = below(4) ? 4 : below(9);
    MEM32(at + 4) = maps; MEM32(at + 8) = modules;
    uint32_t want[16], n = 0, have = 0;
    want[n++] = at; want[n++] = maps;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t m = map + 0x40 * i, numbers = map + 0x100 + 0x40 * i; const int count = (int)below(4) - 1;
        MEM32(maps + 4 * i) = below(3) ? m : 0; MEM32(m) = numbers; MEM32(m + 4) = (uint32_t)count;
        if (!MEM32(maps + 4 * i)) continue;
        want[n++] = m;
        if (count > 0) want[n++] = numbers;
    }
    notes_round();
    void_bs2_note_shader(0);
    void_bs2_note_shader(at);
    for (uint32_t i = 0; i < r10_ahead_notes.used; ++i, ++have) if (i >= n || r10_ahead_notes.line[i] != (uint32_t)((uintptr_t)GPTR(want[i]) >> 6)) { fprintf(stderr, "note %u of a shader\n", i); exit(1); }
    if (have != (modules == 4 && r10_noting() ? n : 0)) { fprintf(stderr, "%u notes of a shader, not %u\n", have, n); exit(1); }
}

/* void_bs2_note and void_bs2_note_lights: exactly the addresses that the engine's code reads next, nothing behind a missing pointer */
static void note_more_case(void)
{
    uint32_t want[64], n = 0, have = 0;
    const uint32_t base = OBJ + 0x1E000, a = below(4) ? base + 4u * below(0x100) : 0, b = below(4) ? base + 0x800 + 4u * below(0x100) : 0;
    static uint8_t keep[0x1000];
    memcpy(keep, GPTR(base), sizeof keep);
    if (a) want[n++] = a;
    if (b) want[n++] = b;
    const uint32_t list = base + 0x400, items = base + 0x440 + 4u * below(8), actors = base + 0x600, count = below(9);
    MEM32(list + 4) = items; MEM32(list + 8) = count ? count : below(2) ? 0u : 0xFFFFFFFFu;
    want[n++] = list;
    for (uint32_t i = 0; i < count && i < 6; ++i) {
        const uint32_t item = items + 0x1C * i, actor = below(4) ? actors + 16u * below(16) : 0, object = below(4) ? actors + 0x100 + 16u * below(16) : 0;
        MEM32(item) = actor; MEM32(item + 4) = object;
        want[n++] = item;
        if (!actor || !object) continue;
        want[n++] = actor + 0xC8; want[n++] = object + 0xA0; want[n++] = object + 0x100;
    }
    notes_round();
    void_bs2_note(a, b); void_bs2_note_lights(list);
    for (uint32_t i = 0; i < n; ++i) {      /* a line that was noted a moment ago is left out */
        const uint32_t line = (uint32_t)((uintptr_t)GPTR(want[i]) >> 6);
        if (have < r10_ahead_notes.used && r10_ahead_notes.line[have] == line) { ++have; continue; }
        int before = 0;
        for (uint32_t k = 0; k < have; ++k) before |= r10_ahead_notes.line[k] == line;
        if (r10_noting() && !before) { fprintf(stderr, "line of %08X is missing\n", want[i]); exit(1); }
    }
    if (have != r10_ahead_notes.used) { fprintf(stderr, "%u notes too many\n", r10_ahead_notes.used - have); exit(1); }
    memcpy(GPTR(base), keep, sizeof keep);
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
    rng_state = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) * 2654435761u | 1u : 1u;
    lifted_reserve();
    g_fs_base = TIB;
    rhi_vtable();
    area_add(GPTR(OBJ), OBJ_SIZE, 0);
    area_add(GPTR(0x11821000u), 0x1000, 0);
    area_add(&H, sizeof H, 0);
    area_add(GPTR(STACK), STACK_SIZE, STACK);
    for (int mode = 1; mode <= 2; ++mode) {
        bindings_mode = samplers_mode = memcmp_mode = mode;
        for (unsigned r = 0; r < rounds; ++r) {
            notes_round();
            note_shader_case(); note_more_case(); notes_round();
            if (r % 16 == 0) { scene(); rhi_vtable(); }
            textures(); bindings_case(); compare_case();
        }
        printf("mode %d: textures %u of %u native, new %u/%u, reset %u/%u, free %u/%u, memcmp %u/%u: all equal\n", mode, taken[0], cases[0],
               taken[1], cases[1], taken[2], cases[2], taken[3], cases[3], taken[4], cases[4]);
    }
    printf("compare mode: %llu + %llu + %llu calls, %llu different\n", (unsigned long long)samplers_tally.calls, (unsigned long long)bindings_tally.calls,
           (unsigned long long)memcmp_tally.calls, (unsigned long long)(samplers_tally.different + bindings_tally.different + memcmp_tally.different));
    if (samplers_tally.different || bindings_tally.different || memcmp_tally.different) return 1;
    (void)dll; (void)lines;
    return 0;
}
