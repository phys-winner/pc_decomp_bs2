/* The native vertex stream set-up, command state replay, material words, record copy, shader GUID bits, matrix constants and shader texture (render10/r10_engine_bs2.c)
 * against the lifted code: registers, flags, XMM, x87 state, every guest byte, the device state with its reference counts.
 * The lifted side calls the device methods as they were before (old_...). tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include "../android/render10/r10_device.c"
#undef MODE
#include "../android/render10/r10_engine_bs2.c"
#include "../android/render10/r10_ahead.c"
#include "r10_ahead_notes.h"

enum { STACK = 0x100000, STACK_SIZE = 0x8000, OBJ = 0x200000, OBJ_SIZE = 0x40000, TIB = 0x180000,
       SELF = OBJ, RENDERER = OBJ + 0x1000, RHI = OBJ + 0x2000, OWNER = OBJ + 0x3000, CONTEXT = OWNER + CTX, HEAD = OBJ + 0x6000, NODES = OBJ + 0x6100,
       STATES = OBJ + 0x7000, ENTRIES = OBJ + 0x8000, HASH = OBJ + 0x9000, TEXTURES = OBJ + 0x9400, COM = OBJ + 0xA000, STREAM = OBJ + 0xC000,
       RESOURCE = OBJ + 0xD000, MESH = OBJ + 0xE000, MAP_ENTRIES = OBJ + 0xF000, MAP_TABLE = OBJ + 0xF800, DECLS = OBJ + 0x10000, RECORDS = OBJ + 0x18000,
       LISTS = OBJ + 0x1C000, SHADER_DATA = OBJ + 0x20000, ARGS = OBJ + 0x28000, REFS = OBJ + 0x29000, DEVICE_VTABLE = OBJ + 0x3F000, CHILD_VTABLE = OBJ + 0x3F400,
       DEAD_VTABLE = OBJ + 0x3F600, METHODS = 0xF0000000, CHILD = 0xF1000000, MEMCPY = 0xF2000000 };
enum { STREAMS = 24, SETS = 10, TEXTURE_COUNT = 10 };

static struct host_side {
    r10_device device;
    r10_resource vb[6], ib[3], tex[3];
    r10_shader vs[3], ps[3];
    r10_layout layout[4];
    r10_view srv[8], rtv[3];
    r10_state_object sampler[6];
} H;

/* ---- the COM layer, enough for the device */
static uint32_t com_next;
static uint32_t com_make(void *object, r10_kind kind)
{
    r10_object *o = (r10_object *)object;
    const uint32_t guest = COM + 32u * com_next++, index = com_next;
    o->kind = kind; o->com.guest = guest; o->com.refs = 1000;
    MEM32(guest) = kind == R10_KIND_DEVICE ? DEVICE_VTABLE : CHILD_VTABLE; MEM32(guest + 4) = index;
    MEM32(guest + 8) = (uint32_t)(uintptr_t)o; MEM32(guest + 12) = (uint32_t)((uint64_t)(uintptr_t)o >> 32);
    MEM32(guest + 16) = VOID_COM_SEAL(guest, index);
    return guest;
}
void *void_com_host_checked(uint32_t guest) { fprintf(stderr, "bad object %08X\n", guest); abort(); }
uint32_t void_com_addref(void_com_object *o) { return (uint32_t)++o->refs; }
uint32_t void_com_release(void_com_object *o) { return (uint32_t)--o->refs; }
void void_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    if (strstr(format, "differ")) { vfprintf(stderr, format, ap); fputc('\n', stderr); }
    va_end(ap);
}
static uint32_t guest_of(void *o) { return ((r10_object *)o)->com.guest; }

#include "r10_device_before.h"
COM_METHOD(kid, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(kid, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
static void import_memcpy(void)
{
    const uint32_t *a = (const uint32_t *)GPTR(g_esp + 4u);
    memmove(GPTR(a[0]), GPTR(a[1]), a[2]);
    g_eax = a[0]; g_esp += 4u;
}
void (*lifted_host_lookup(uint32_t va))(void)
{
    switch (va) {
    case METHODS + 0x10: return old_PSSetShaderResources;
    case METHODS + 0x14: return old_PSSetShader;
    case METHODS + 0x18: return old_PSSetSamplers;
    case METHODS + 0x1C: return old_VSSetShader;
    case METHODS + 0x2C: return old_IASetInputLayout;
    case METHODS + 0x30: return old_IASetVertexBuffers;
    case METHODS + 0x34: return old_IASetIndexBuffer;
    case METHODS + 0x4C: return old_VSSetShaderResources;
    case CHILD + 4: return kid_AddRef;
    case CHILD + 8: return kid_Release;
    case MEMCPY: return import_memcpy;
    }
    return NULL;
}

/* ---- the image: the RHI's vtable and those of every vertex stream class (+4 revision, +14 stride, +18 size, +20 components, +28 flags, +1C) */
static const uint32_t classes[][7] = {
    { 0x114662CC, 0x10955CB0, 0x1095AAF0, 0x1095AB00, 0x1095E800, 0x1095AB30, 0x1095E820 }, { 0x114B6080, 0x10955CB0, 0x10B2E730, 0x10B2E760, 0x10B2E990, 0x10B2E740, 0x10B2E9B0 },
    { 0x11462B98, 0x10955CB0, 0x10959D40, 0x10959DB0, 0x10959D50, 0x10959D90 }, { 0x114634A0, 0x10955CB0, 0x1095A170, 0x1095A1E0, 0x1095A180, 0x1095A1C0 },
    { 0x11463CD8, 0x10955CB0, 0x1095B310, 0x1095B360, 0x1095B320, 0x1095B340 }, { 0x11463D0C, 0x10955CB0, 0x1095B730, 0x1095B770, 0x1095B740, 0x1095B760 },
    { 0x11484770, 0x109E8C40, 0x109E6DF0, 0x109E6DE0, 0x109E6E00, 0x109538C0 }, { 0x1148522C, 0x109F7BE0, 0x109F7BF0, 0x109EC620, 0x109F7C00, 0x109F7BD0 },
    { 0x11497D04, 0x109E8C40, 0x10A72970, 0x10A734C0, 0x10A72980, 0x109538C0 }, { 0x1149815C, 0x109E8C40, 0x10A7A840, 0x10A7B770, 0x10A7A850, 0x109538C0 },
    { 0x114983C4, 0x109E8C40, 0x10A83870, 0x10A85800, 0x10A83880, 0x109538C0 }, { 0x114985FC, 0x109E8C40, 0x10A88BB0, 0x10A88FB0, 0x10A88BC0, 0x109538C0 },
    { 0x1149886C, 0x109E8C40, 0x10A8E680, 0x10A8ED00, 0x10A8E690, 0x109538C0 }, { 0x114988A0, 0x109E8C40, 0x10A8E740, 0x10A8ED70, 0x10A8E750, 0x109538C0 },
    { 0x114988D4, 0x109E8C40, 0x10A8E820, 0x10A8EDE0, 0x10A8E830, 0x109538C0 }, { 0x114BD708, 0x10C06460, 0x10C06480, 0x10C06470, 0x10C06490, 0x109538C0 },
    { 0x114BD830, 0x10C097B0, 0x10C09500, 0x10C097A0, 0x10C09510, 0x109538C0 }, { 0x114BD864, 0x10C09840, 0x10C095B0, 0x10C09830, 0x10C095C0, 0x10C09850 },
    { 0x114BD8C0, 0x10C09B10, 0x10C09AF0, 0x10C09B00, 0x10C09B30, 0x10C09B20 }, { 0x114BE9F8, 0x10C15230, 0x10C09500, 0x10C15270, 0x10C09510, 0x10C15240 },
    { 0x114BEA2C, 0x10C15330, 0x10C095B0, 0x10C15370, 0x10C095C0, 0x10C15340 }, { 0x114C0B0C, 0x10C47390, 0x10C47370, 0x10C47380, 0x10C473A0, 0x109538C0 },
    { 0x114C0B40, 0x10C47670, 0x10C47640, 0x10C47650, 0x10C47680, 0x109538C0 } };
enum { CLASSES = sizeof classes / sizeof *classes };
static void image(void)
{
    static const uint32_t slots[][2] = { { 0xBC, 0x112A4460 }, { 0xD8, 0x112A4640 }, { 0xDC, 0x112A45E0 }, { 0x178, 0x112A42B0 }, { 0x17C, 0x112A43E0 }, { 0x180, 0x1129AD90 },
        { 0x184, 0x112A4420 }, { 0x18C, 0x112A4260 }, { 0x218, 0x1129ED90 }, { 0x220, 0x1129EC80 }, { 0x224, 0x1129EBF0 }, { 0x22C, 0x1129EAE0 }, { 0x230, 0x1129EA60 },
        { 0x234, 0x1129E9E0 }, { 0x248, 0x1129E760 }, { 0x268, 0x1129EDB0 }, { 0x270, 0x1129ECB0 }, { 0x274, 0x1129EC20 }, { 0x27C, 0x1129EB10 }, { 0x280, 0x1129EA80 },
        { 0x284, 0x1129EA00 }, { 0x298, 0x1129E780 } };
    for (unsigned i = 0; i < sizeof slots / sizeof *slots; ++i) MEM32(RHI_VTABLE + slots[i][0]) = slots[i][1];
    for (int i = 0; i < CLASSES; ++i) {
        const uint32_t *c = classes[i], v = c[0];
        MEM32(v + 4) = c[1]; MEM32(v + 0x14) = c[2]; MEM32(v + 0x18) = c[3]; MEM32(v + 0x1C) = c[6] ? c[6] : 0x109538B0; MEM32(v + 0x20) = c[4]; MEM32(v + 0x28) = c[5];
    }
    MEM32(0x114465CC) = MEMCPY;
    static const uint32_t cases[5] = { 0x10C8ECFB, 0x10C8ED11, 0x10C8ED6E, 0x10C8ED50, 0x10C8ED8F };     /* jump table of 10C8ECF4 */
    memcpy(GPTR(0x10C8EDC4), cases, sizeof cases);
    static const uint32_t transforms[10] = { 0x10C8F816, 0x10C8F82E, 0x10C8F8B4, 0x10C8F85A, 0x10C8F87E, 0x10C8F8EA, 0x10C8F91E, 0x10C8FB47, 0x10C8FA7C, 0x10C8FAF3 };   /* of 10C8F80F */
    memcpy(GPTR(0x10C8FC18), transforms, sizeof transforms);
    for (int i = 0; i < 16; i += 5) *(float *)GPTR(0x116D2FF0 + 4 * i) = 1.0f;       /* unit matrix */
}

/* the sampler maps of 10CCE0B0, as in test_bs2_rhi_leaves.c */
static int nodes;
static uint32_t keys[2][64];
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
static uint32_t texture_at(uint32_t i) { return TEXTURES + 32 * i + 8; }       /* -4 count, +4 view */
static uint32_t counted_vs(uint32_t i) { return REFS + 32 * i + 8; }

static void registers(void)
{
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = below(2);
    g_esp = STACK + STACK_SIZE - 0x100 - 4 * below(8);
    MEM32(g_fs_base) = STACK + STACK_SIZE - 0x40;
    for (int i = 0; i < 8; ++i) { g_xmm[i].u64[0] = rnd(); g_xmm[i].u64[1] = rnd(); }
    for (int i = 0; i < 16; ++i) MEM32(g_esp + 4 * i) = rnd();
}

static uint32_t sets[SETS][5];      /* stream sets with a declaration: number, streams */
static uint32_t stream_at(uint32_t i) { return STREAM + 0x40 * i; }
/* What the stream says itself (lifted): the component list at out */
static uint32_t ask_set;
static uint32_t ask(uint32_t stream, uint32_t method, uint32_t out)
{
    registers();
    g_ecx = stream;
    if (method == 0x1C) { MEM32(g_esp + 4) = out; MEM32(g_esp + 8) = ask_set; }
    lifted_find(MEM32(MEM32(stream) + method))();
    return g_eax;
}
static uint32_t uv_sets[SETS][4];
static void declaration_add(uint32_t i, const uint32_t *set)
{
    const uint32_t decl = DECLS + 0x890 * i;
    for (uint32_t s = 0; s < set[0]; ++s) { ask_set = uv_sets[i][s] = below(3) ? 0 : below(4); MEM32(decl + 132 * s + 128) = ask(set[1 + s], 0x1C, decl + 132 * s); }
    MEM32(decl + 2112) = set[0];
    uint32_t types = 0, usages = 0;
    for (uint32_t s = 0; s < set[0]; ++s) for (uint32_t k = 0; k < MEM32(decl + 132 * s + 128); ++k) { types ^= MEM32(decl + 132 * s + 8 * k); usages ^= MEM32(decl + 132 * s + 8 * k + 4); }
    const uint32_t map = OWNER + 0xA4, slot = MEM32(map + 0xC) + 4 * ((types + 23 * usages) & (MEM32(map + 0x10) - 1)), n = MEM32(map + 4), e = MEM32(map) + 12 * n;
    MEM32(e) = MEM32(slot); MEM32(e + 4) = decl; MEM32(e + 8) = decl; MEM32(slot) = n; MEM32(map + 4) = n + 1;
    const uint32_t reference = REFS + 0x200 + 32 * i + 8;
    MEM32(decl + 0x844) = below(20) ? reference : 0;
    MEM32(reference) = below(10) ? guest_of(&H.layout[below(4)]) : 0; MEM32(reference - 4) = below(30) ? 1 + below(3) : 0;
}

static void scene(void)
{
    memset(GPTR(OBJ), 0, OBJ_SIZE);
    memset(GPTR(STREAM_LISTS), 0, 0x850);
    memset(&H, 0, sizeof H);
    com_next = 0; nodes = 0;
    for (int i = 0; i < 128; ++i) MEM32(DEVICE_VTABLE + 4 * i) = METHODS + 4 * i;
    for (int i = 0; i < 32; ++i) { MEM32(CHILD_VTABLE + 4 * i) = CHILD + 4 * i; MEM32(DEAD_VTABLE + 4 * i) = 0xDEAD0000 + i; }
    for (uint32_t i = 0; i < 0x1C0; ++i) { MEM32(SELF + 4 * i) = rnd(); MEM32(RENDERER + 4 * (i % 0x80)) = below(2) ? below(5) : rnd(); }
    for (uint32_t i = 0; i < 0x900; ++i) MEM32(OWNER + 4 * i) = below(3) ? rnd() : 0;
    com_make(&H.device, R10_KIND_DEVICE);
    MEM32(RHI_POINTER) = RHI; MEM32(RHI) = RHI_VTABLE; MEM32(RHI + 8) = guest_of(&H.device); MEM32(RHI + 0x60) = 1 + below(3);
    MEM32(SELF + 0x26C) = OWNER; MEM32(SELF + 0x6E8) = RENDERER; MEM32(RENDERER + 4) = SELF;
    for (int i = 0; i < 6; ++i) { com_make(&H.vb[i], R10_KIND_BUFFER); H.vb[i].desc.dim = R10_DIM_BUFFER; }
    for (int i = 0; i < 3; ++i) { com_make(&H.ib[i], R10_KIND_BUFFER); H.ib[i].desc.dim = R10_DIM_BUFFER; }
    for (int i = 0; i < 3; ++i) { com_make(&H.tex[i], R10_KIND_TEXTURE2D); H.tex[i].desc.dim = R10_DIM_TEXTURE2D; }
    for (int i = 0; i < 3; ++i) { com_make(&H.vs[i], R10_KIND_VS); com_make(&H.ps[i], R10_KIND_PS); }
    for (int i = 0; i < 4; ++i) com_make(&H.layout[i], R10_KIND_LAYOUT);
    for (int i = 0; i < 6; ++i) com_make(&H.sampler[i], R10_KIND_SAMPLER);
    for (int i = 0; i < 8; ++i) { com_make(&H.srv[i], i == 7 ? R10_KIND_RTV : R10_KIND_SRV); H.srv[i].res = &H.tex[below(3)]; H.srv[i].mips = 1 + below(3); H.srv[i].layers = 1; H.srv[i].first_mip = below(3); }
    for (int i = 0; i < 3; ++i) { com_make(&H.rtv[i], R10_KIND_RTV); H.rtv[i].res = &H.tex[i]; H.rtv[i].mips = 1; H.rtv[i].layers = 1; H.rtv[i].first_mip = below(3); }
    for (uint32_t i = 0; i < 6; ++i) { MEM32(counted_vs(i) - 4) = below(12) ? 1 + below(3) : 1; MEM32(counted_vs(i)) = below(10) ? guest_of(&H.vs[below(3)]) : 0; MEM32(counted_vs(i) - 8) = DEAD_VTABLE; }
    for (uint32_t i = 0; i < TEXTURE_COUNT; ++i) { MEM32(texture_at(i) - 8) = DEAD_VTABLE; MEM32(texture_at(i) - 4) = 1 + below(3); MEM32(texture_at(i) + 4) = below(6) ? guest_of(&H.srv[below(8)]) : 0; }

    /* samplers */
    const uint32_t hash_size = 1u << below(5), states = 1 + below(10);
    uint32_t count = 0;
    for (uint32_t i = 0; i < hash_size; ++i) MEM32(HASH + 4 * i) = 0xFFFFFFFFu;
    MEM32(RHI + 0x194) = ENTRIES; MEM32(RHI + 0x1A0) = HASH; MEM32(RHI + 0x1A4) = hash_size;
    for (uint32_t i = 0; i < states; ++i) {
        const uint32_t v = state_at(i);
        MEM32(v - 4) = below(60) ? 1 + below(3) : 0;
        for (int k = 0; k < 13; ++k) MEM32(v + 4 * k) = below(2) * 0x15;
        int known = below(40) == 0;
        for (uint32_t k = 0; k < count && !known; ++k) known = !memcmp(GPTR(ENTRIES + 60 * k + 4), GPTR(v), 52);
        if (known) continue;
        const uint32_t e = ENTRIES + 60 * count, slot = HASH + 4 * (MEM32(v) & (hash_size - 1));
        MEM32(e) = MEM32(slot); memcpy(GPTR(e + 4), GPTR(v), 52);
        MEM32(e + 56) = below(12) ? guest_of(&H.sampler[below(6)]) : 0;
        MEM32(slot) = count++;
    }
    MEM32(RHI + 0x198) = count;
    MEM32(CONTEXT + 0x1C0) = HEAD; MEM32(HEAD) = MEM32(HEAD + 4) = MEM32(HEAD + 8) = HEAD; MEM8(HEAD + 0x19) = 1;
    for (int i = 0; i < 16; ++i) { MEM32(CONTEXT + 0x1C8 + 8 * i) &= 0x7FF; MEM32(CONTEXT + 0x1CC + 8 * i) = 0; }
    /* every word that the records below can ask for: three equal address modes 0..3, any filter, both sRGB bits, and some with different modes */
    for (uint32_t i = 0; i < 40; ++i) {
        const uint32_t a = i & 3, lo = i < 32 ? a | a << 3 | a << 6 | (i >> 2 & 3) << 9 : (rnd() & 0x7FF);
        if (below(40)) tree_add(lo, i < 32 ? (i >> 4) << 11 : below(2) << 11, below(80) ? state_at(below(states)) : 0);
    }
    static uint32_t maps_made;      /* the engine only adds to its map: another map never has the size of the one before */
    MEM32(CONTEXT + 0x1C4) = 256u * ++maps_made + (uint32_t)nodes;

    /* streams with their buffers */
    MEM32(LISTS_READY) = 1;
    for (uint32_t i = 0; i < STREAMS; ++i) {
        const uint32_t s = stream_at(i), r = RESOURCE + 0x50 * i, owner = MESH + 0x100 * (i % 8), *c = (uint32_t *)classes[i < CLASSES ? i : below(CLASSES)];
        MEM32(s) = c[0]; MEM32(s + 0x10) = r;
        MEM32(s + 0x14) = c[1] == 0x10955CB0 || c[1] == 0x10C15230 || c[1] == 0x10C15330 ? below(4) : owner;
        MEM32(s + 0x18) = below(9); MEM32(s + 0x1C) = below(4); MEM32(s + 0x20) = below(2); MEM32(s + 0x28) = below(4);
        MEM32(r) = DEAD_VTABLE;
        MEM32(r + 0x38) = below(12) ? guest_of(&H.vb[below(6)]) + 4 : 0; MEM32(r + 0x44) = 16 * below(4);
    }
    for (int i = 0; i < 8; ++i) {
        const uint32_t m = MESH + 0x100 * i, other = MESH + 0x800 + 0x100 * i;
        for (int k = 0; k < 0x40; ++k) MEM32(m + 4 * k) = below(50);
        MEM32(m + 0x3C) = below(6) ? other : 0; MEM32(m + 0xA8) = below(3);
        MEM32(other + 0xC4) = below(6); MEM32(other + 0xC0) = LISTS + 0x3000;
        for (int k = 0; k < 0x100; ++k) MEM32(LISTS + 0x3000 + 4 * k) = below(60);
    }
    for (uint32_t i = 0; i < STREAMS; ++i) {
        const uint32_t r = RESOURCE + 0x50 * i;
        MEM32(r + 0x14) = ask(stream_at(i), 4, 0);
        const uint32_t flags = ask(stream_at(i), 0x28, 0);
        MEM32(r + 0x3C) = flags & 4 ? ask(stream_at(i), 0x18, 0) : rnd();
    }
    const uint32_t size = 1u << below(4);
    MEM32(OWNER + 0xA4) = MAP_ENTRIES; MEM32(OWNER + 0xA8) = 0; MEM32(OWNER + 0xB0) = MAP_TABLE; MEM32(OWNER + 0xB4) = size;
    for (uint32_t i = 0; i < size; ++i) MEM32(MAP_TABLE + 4 * i) = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < SETS; ++i) {
        sets[i][0] = 1 + below(4);
        for (uint32_t k = 0; k < sets[i][0]; ++k) sets[i][1 + k] = stream_at(below(STREAMS));
        declaration_add(i, sets[i]);
    }

    /* what the context and the device hold */
    r10_state *st = &H.device.st;
    for (uint32_t i = 0; i < 16; ++i) {
        r10_resource *vb = below(3) ? &H.vb[below(6)] : NULL;
        const uint32_t at = CONTEXT + 0x78 + 12 * i;
        MEM32(at) = vb ? guest_of(vb) + 4 : 0; MEM32(at + 4) = 16 * below(4); MEM32(at + 8) = below(2) ? 0x20 : 0x18;
        st->vb[i].buf = vb; st->vb[i].offset = MEM32(at + 4); st->vb[i].stride = MEM32(at + 8);
        if (below(9) == 0) st->vb[i].buf = &H.vb[below(6)];
    }
    MEM32(CONTEXT + 0x6C) = below(6) ? counted_vs(below(6)) : 0;
    MEM32(CONTEXT + 0x70) = below(6) ? guest_of(&H.ps[below(3)]) + 4 : 0;
    MEM32(CONTEXT + 0x138) = below(3) ? guest_of(&H.ib[below(3)]) + 4 : 0;
    st->ib = below(3) ? &H.ib[below(3)] : NULL; st->ib_format = below(2) ? 0x39 : 0x2A;
    st->vs.shader = below(3) ? &H.vs[below(3)] : NULL; st->ps.shader = below(3) ? &H.ps[below(3)] : NULL; st->layout = below(3) ? &H.layout[below(4)] : NULL;
    for (uint32_t i = 0; i < 10; ++i) MEM32(CONTEXT + 0x13C + 4 * i) = below(2) ? texture_at(below(TEXTURE_COUNT)) : 0;
    MEM32(CONTEXT + 0x2C0) = SHADER_DATA; MEM32(CONTEXT + 0x2D8) = SHADER_DATA + 0x2000;
    MEM32(CONTEXT + 0x2E8) = below(300); MEM32(CONTEXT + 0x2EC) = below(300);
    st->rtv_count = below(3);
    for (uint32_t i = 0; i < st->rtv_count; ++i) st->rtv[i] = &H.rtv[below(3)];
    if (below(2)) st->dsv = &H.rtv[below(3)];
    for (int i = 0; i < 16; ++i) {
        r10_view *v = &H.srv[below(7)];
        if (below(3) && !bound_as_target(&H.device, v)) { st->ps.srv[i] = v; st->ps.srv_max = i + 1; }
        if (below(3)) st->ps.sampler[i] = &H.sampler[below(6)];
        v = &H.srv[below(7)];
        if (below(3) == 0 && !bound_as_target(&H.device, v)) { st->vs.srv[i] = v; st->vs.srv_max = i + 1; }
    }
}

static unsigned taken[8], cases[8], first_uses, needless;
static void without_need(const char *what, void (*lifted)(void))
{
    if (lifted_alone(lifted)) { fprintf(stderr, "%s: refused without need\n", what); exit(1); }
    ++first_uses;
}

static void streams_case(void)
{
    const uint32_t chosen = below(SETS), *set = sets[chosen], n = set[0], odd = below(30) == 0;
    for (uint32_t i = 0; i < n; ++i) MEM32(ARGS + 4 * i) = odd ? stream_at(below(STREAMS)) : set[1 + i];
    for (uint32_t i = 0; i < 8; ++i) { MEM32(ARGS + 0x40 + 4 * i) = below(3) ? 0 : 32 * below(3); MEM32(ARGS + 0x80 + 4 * i) = i < 4 && below(20) ? uv_sets[chosen][i] : below(2) ? below(4) : rnd(); }
    const uint32_t s = MEM32(ARGS + 4 * below(n)), own = MEM32(s + 0x10), kept[3] = { own, MEM32(s + 0x28), MEM32(own + 0x3C) };
    if (below(40) == 0) MEM32(s + 0x10) = 0;
    if (below(40) == 0) MEM32(s + 0x28) += 1;
    if (below(40) == 0) MEM32(own + 0x3C) += 32;       /* the vertex data has grown since the upload */
    if (below(8) == 0) MEM32(RESOURCE + 0x50 * below(STREAMS) + 0x38) = guest_of(&H.vb[below(6)]) + 4;
    MEM32(OWNER + 0x190) = rnd();
    registers();
    g_ecx = SELF;
    MEM32(g_esp + 4) = ARGS; MEM32(g_esp + 8) = below(3) ? ARGS + 0x40 : 0; MEM32(g_esp + 12) = below(5) ? ARGS + 0x80 : 0; MEM32(g_esp + 16) = below(200) ? n : 0;
    const uint32_t layout_problem = MEM32(g_esp + 16) == 0;
    const int got = same_result("vertex streams", void_bs2_set_streams, sub_10CD1D80);
    taken[0] += got; ++cases[0];
    if (!got && !layout_problem) {
        int last = 0;       /* a layout reference without an owner: the original would destroy it */
        for (uint32_t i = 0; i < SETS; ++i) last |= !MEM32(REFS + 0x200 + 32 * i + 4);
        if (!last) without_need("vertex streams", sub_10CD1D80);
    }
    MEM32(s + 0x10) = kept[0]; MEM32(s + 0x28) = kept[1]; MEM32(own + 0x3C) = kept[2];
}

static void material(uint32_t at)
{
    MEM32(at) = below(5);
    for (int i = 1; i < 28; ++i) MEM32(at + 4 * i) = below(2) ? below(3) : i == 13 ? rnd() : 0;
}
static void words_case(void)
{
    material(ARGS + 0x200);
    if (below(60) == 0) MEM32(ARGS + 0x200) = 5 + below(4);
    if (below(4) == 0) MEM32(RENDERER + 0x30) = rnd();
    MEM32(CONTEXT + 0x16C) = rnd(); MEM32(CONTEXT + 0x17C) = rnd(); MEM32(CONTEXT + 0x19C) = rnd();
    registers();
    g_ecx = RENDERER; MEM32(g_esp + 4) = ARGS + 0x200; MEM32(g_esp + 8) = below(2) ? below(3) : 0;
    const uint32_t kind = MEM32(ARGS + 0x200), opaque = MEM32(g_esp + 8), blended = MEM32(ARGS + 0x21C), forced = MEM32(ARGS + 0x214);
    const int got = same_result("material state words", void_bs2_material_words, sub_10C90300);
    taken[1] += got; ++cases[1];
    if (!got && !(blended ? kind > 4 && !forced : opaque == 1)) { fprintf(stderr, "material state words: refused without need\n"); exit(1); }
}
static void record_case(void)
{
    enum { FROM = RECORDS + 0x3000, TO = RECORDS + 0x3400 };
    for (uint32_t i = 0; i < RECORD_BYTES / 4; ++i) { MEM32(FROM + 4 * i) = rnd(); MEM32(TO + 4 * i) = rnd(); }
    for (int i = 0; i < ELEMENTS; ++i) MEM32(FROM + 8 + 16 * i) = MEM32(TO + 8 + 16 * i) = 0;
    if (below(20) == 0) { MEM32((below(2) ? FROM : TO) + 8 + 16 * below(ELEMENTS)) = texture_at(0); }
    registers();
    g_ecx = TO; MEM32(g_esp + 4) = FROM;
    taken[2] += same_result("record copy", void_bs2_copy_record, sub_10CD4560); ++cases[2];
}

static void replay_case(void)
{
    const uint32_t r = RECORDS;
    for (uint32_t i = 0; i < 0x54; ++i) MEM32(r + 4 * i) = rnd();
    MEM32(r + 0xEC) = DECLS + 0x890 * below(SETS); MEM32(r + 0xE4) = ARGS + 0x300;
    MEM32(ARGS + 0x338) = below(3) ? MEM32(CONTEXT + 0x138) : below(4) ? guest_of(&H.ib[below(3)]) + 4 : 0;
    MEM32(r + 0x100) = below(3) ? counted_vs(below(6)) : below(9) ? MEM32(CONTEXT + 0x6C) : 0;
    MEM32(r + 0x104) = below(3) ? guest_of(&H.ps[below(3)]) + 4 : below(9) ? MEM32(CONTEXT + 0x70) : 0;
    material(r + 0x68);
    MEM32(r + 0x8C) = below(3) ? 0 : below(3);
    /* streams */
    const uint32_t streams = below(5);
    MEM32(r + 0xF0) = below(60) ? streams : 0xFFFFFFFFu; MEM32(r + 0xF4) = LISTS;
    for (uint32_t i = 0; i < streams; ++i) {
        if (below(3)) memcpy(GPTR(LISTS + 12 * i), GPTR(CONTEXT + 0x78 + 12 * i), 12);
        else { MEM32(LISTS + 12 * i) = below(6) ? guest_of(&H.vb[below(6)]) + 4 : 0; MEM32(LISTS + 12 * i + 4) = 16 * below(4); MEM32(LISTS + 12 * i + 8) = 0x20; }
        if (below(6) == 0) MEM32(LISTS + 12 * i + 4 * below(3)) = MEM32(CONTEXT + 0x78 + 12 * i);
        if (MEM32(LISTS + 12 * i) && MEM32(LISTS + 12 * i) < COM) MEM32(LISTS + 12 * i) = 0;
    }
    /* textures: +0 texture object, +4 counted texture, +8 slot, +C address / filter */
    const uint32_t textures = below(4) ? below(6) : below(17);
    MEM32(r + 0x108) = LISTS + 0x400; MEM32(r + 0x10C) = below(60) ? textures : 0xFFFFFFFFu;
    for (uint32_t i = 0; i < textures; ++i) {
        const uint32_t e = LISTS + 0x400 + 16 * i, tex = LISTS + 0x800 + 0x100 * i;
        for (int k = 0; k < 40; ++k) MEM32(tex + 4 * k) = rnd();
        MEM32(tex + 4) = below(4) ? tex + 0xA0 : 0; *(float *)GPTR(tex + 0xA0 + 0x14) = below(3) ? (float)below(20) / 4.0f - 2.0f : 0.0f;
        MEM32(tex + 0x38) = below(8) ? texture_at(below(TEXTURE_COUNT)) : 0; MEM32(tex + 0x64) = below(2);
        const uint32_t mode = below(4);
        for (int k = 0; k < 3; ++k) MEM32(tex + 0x7C + 4 * k) = mode;
        MEM32(e) = below(4) ? tex : 0; MEM32(e + 4) = MEM32(e) || below(3) == 0 ? 0 : texture_at(below(TEXTURE_COUNT));
        MEM32(e + 8) = (rnd() & 0xFFFF0000u) | (below(150) ? below(16) : 16);
        MEM32(e + 12) = (below(4) ? 0 : 0x80000000u) | below(4) << 16 | (below(4) ? below(4) : 0xFFF0u | below(4)) ;
    }
    /* vertex textures */
    const uint32_t targets = below(2) ? 0 : below(6);
    MEM32(r + 0x114) = LISTS + 0x600; MEM32(r + 0x118) = targets;
    for (uint32_t i = 0; i < targets; ++i) {
        const uint32_t e = LISTS + 0x600 + 16 * i, slot = below(8);
        MEM32(e) = rnd(); MEM32(e + 12) = rnd(); MEM32(e + 8) = slot;
        MEM32(e + 4) = below(3) ? texture_at(below(TEXTURE_COUNT)) : below(2) ? MEM32(CONTEXT + 0x13C + 4 * slot) : 0;
    }
    /* constants */
    MEM32(r + 0x120) = below(200); MEM32(r + 0x124) = below(200); MEM32(r + 0x128) = SHADER_DATA + 0x4000; MEM32(r + 0x134) = SHADER_DATA + 0x5000;
    MEM32(r + 0x12C) = below(3) ? below(200) : 0; MEM32(r + 0x138) = below(3) ? below(200) : 0;
    for (int i = 0; i < 24; ++i) MEM32(SHADER_DATA + 0x4000 + 4 * below(0x800)) = rnd();
    MEM32(r + 0x140) = LISTS; MEM32(r + 0x144) = below(60) ? below(9) ? 0 : 0xFFFFFFFFu : 1;
    for (int i = 0; i < 4; ++i) MEM32(CONTEXT + 0x16C + 4 * below(16)) = rnd();
    if (below(4) == 0) for (uint32_t i = 0; i < TEXTURE_COUNT; ++i) MEM32(texture_at(i) - 4) = 1 + below(3);
    if (below(4) == 0) for (uint32_t i = 0; i < 6; ++i) MEM32(counted_vs(i) - 4) = 1 + below(3);
    registers();
    g_ecx = r; MEM32(g_esp + 4) = SELF; MEM32(g_esp + 8) = rnd();
    free_edx = 1;
    const int got = same_result("command state replay", void_bs2_replay_state, sub_10CE70B0);
    free_edx = 0;
    taken[3] += got; ++cases[3];
    if (got) { taken[4] += streams; taken[5] += textures; taken[6] += targets; }
    else if (MEM32(r + 0x144) != 1) {
        int reason = !MEM32(r + 0x84) && MEM32(r + 0x8C) == 1;          /* the word that nobody wrote */
        for (uint32_t i = 0; i < SETS; ++i) reason |= !MEM32(REFS + 0x200 + 32 * i + 4);
        for (uint32_t i = 0; i < 10; ++i) reason |= !MEM32(state_at(i) - 4);
        if (!reason) without_need("command state replay", sub_10CE70B0);
    }
}

/* ---- package of the shader set-up: GUID bits, matrix constants, texture of a shader */
enum { MANAGER = OBJ + 0x30000, MATRICES = OBJ + 0x30100, VIEW = OBJ + 0x31000, FRAME = OBJ + 0x32000, WRITER = OBJ + 0x35000, MAP = OBJ + 0x35100,
       REGISTERS = OBJ + 0x35200, COMMAND = OBJ + 0x35400, BUILDER = OBJ + 0x35800, STATES5 = OBJ + 0x35900, VERTEX_BANK = OBJ + 0x36000, PIXEL_BANK = OBJ + 0x37000,
       SOURCES = OBJ + 0x38000, SHADER_TEXTURE = OBJ + 0x38800, BINDINGS = OBJ + 0x38C00 };
static unsigned taken5[8], cases5[8];
static void guid_case(void)
{
    static int (*const native[5])(void) = { void_bs2_guid_bits, void_bs2_guid_number, void_bs2_guid_flag, void_bs2_guid_post4, void_bs2_guid_post5 };
    static void (*const lifted[5])(void) = { sub_10A3D550, sub_10C90000, sub_10C970D0, sub_10C90A90, sub_10C90B80 };
    const unsigned i = below(5);
    MEM32(BUILDER) = below(30) ? 0 : BUILDER;
    for (int k = 1; k < 5; ++k) MEM32(BUILDER + 4 * k) = below(3) ? rnd() & rnd() : 0;
    const uint32_t used = MEM32(BUILDER + 0x14) = below(4) ? below(128) : below(5) * 32 - below(2);
    for (int k = 0; k < 0x20; ++k) MEM32(STATES5 + 4 * k) = below(20) ? below(5) : rnd();
    registers();
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4);
    int legal = used < 128 && !MEM32(BUILDER);
    if (i == 0) { g_ecx = BUILDER + 4; arg[0] = below(3) ? below(40) : rnd(); arg[1] = used; legal = used < 128; }
    else if (i == 1) { g_ecx = BUILDER; arg[2] = below(9); arg[1] = below(40) ? rnd() & ((1u << arg[2]) - 1) : below(300); legal &= arg[1] < 1u << arg[2] && used < arg[2] + 127; }
    else if (i == 2) { g_ecx = BUILDER; arg[1] = below(40) ? below(2) : 2; legal &= arg[1] < 2; }
    else { g_ecx = STATES5; arg[1] = BUILDER; }
    const int got = same_result("shader GUID", native[i], lifted[i]);
    taken5[0] += got; ++cases5[0];
    if (got != legal) { fprintf(stderr, "shader GUID %u: %s\n", i, got ? "taken, but the original reports an error" : "refused without need"); exit(1); }
}
static void matrix_case(void)
{
    static int (*const native[3])(void) = { void_bs2_matrix_view, void_bs2_matrix_screen, void_bs2_matrix_pixel };
    static void (*const lifted[3])(void) = { sub_10C98510, sub_10C91300, sub_10C90C90 };
    const unsigned i = below(3);
    if (!MEM32(MANAGER + 0x20) || below(8) == 0) {
        for (int k = 0; k < 16 * 16; ++k) *(float *)GPTR(MATRICES + 4 * k) = (float)(int32_t)rnd() / 65536.0f;
        for (int k = 0; k < 0x300; ++k) *(float *)GPTR(VIEW + 4 * k) = (float)(int32_t)rnd() / 1048576.0f;
        for (int k = 0; k < 0x900; ++k) MEM32(FRAME + 4 * k) = below(3) ? rnd() : 0;
        for (int k = 0; k < 4; ++k) *(float *)GPTR(MANAGER + 4 * k) = (float)below(1000) / 7.0f;
        MEM32(VIEW + 0x18) = 1 + below(2000); MEM32(VIEW + 0x1C) = 1 + below(2000); MEM32(VIEW + 0x26C) = FRAME;
        MEM32(FRAME + 0x1A0) = 1 + below(2000); MEM32(FRAME + 0x1A4) = 1 + below(2000);
        MEM32(MANAGER + 0xC) = VIEW; MEM32(MANAGER + 0x10) = SOURCES; MEM32(MANAGER + 0x14) = 4; MEM32(MANAGER + 0x1C) = MATRICES; MEM32(MANAGER + 0x20) = 10;
        MEM32(VIEW + 0x6E0) = MANAGER;
        MEM32(CONSTANT_WIDTH4) = below(5) ? 4 : below(9); MEM32(CONSTANT_WIDTH3) = below(5) ? 3 : below(9); MEM32(0x1148C374) = 0x3F800000;
        MEM32(FRAME + 0x2040) = MANAGER; MEM32(FRAME + 0x2320) = VERTEX_BANK; MEM32(FRAME + 0x2338) = PIXEL_BANK;
    }
    MEM32(FRAME + 0x160) = below(2) * rnd();
    MEM32(FRAME + 0x2060) = below(3);
    MEM32(MANAGER + 0x34) = below(3) ? 0 : rnd() & 0x3FF;
    for (int b = 0; b < 2; ++b) { const uint32_t bank = FRAME + 0x2318 + 0x18 * b; MEM32(bank) = below(3) ? 0xFFFF : below(800); MEM32(bank + 4) = below(3) ? 0 : below(900); }
    MEM32(MAP) = REGISTERS; MEM32(MAP + 4) = below(4) ? below(12) : 0xFFFFFFFFu * below(2);
    for (int k = 0; k < 12; ++k) MEM32(REGISTERS + 4 * k) = below(5) ? 4 * below(200) : 0xFFFFFFFFu;
    MEM32(WRITER) = rnd(); MEM32(WRITER + 4) = VIEW; MEM32(COMMAND + 0x15C) = FRAME;
    registers();
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4);
    g_ecx = WRITER;
    if (i == 0) { arg[1] = MAP; arg[2] = COMMAND; } else { arg[0] = MAP; arg[1] = COMMAND; }
    taken5[1 + i] += same_result(i == 0 ? "view matrix" : i == 1 ? "screen matrix" : "pixel matrix", native[i], lifted[i]); ++cases5[1 + i];
}
static void shader_texture_case(void)
{
    const uint32_t tex = SHADER_TEXTURE, mode = below(4), slot = below(60) ? below(20) : below(40);
    for (int k = 0; k < 40; ++k) MEM32(tex + 4 * k) = rnd();
    MEM32(tex + 4) = below(4) ? tex + 0xA0 : 0; *(float *)GPTR(tex + 0xA0 + 0x14) = below(3) ? (float)below(20) / 4.0f - 2.0f : 0.0f;
    MEM32(tex + 0x38) = below(8) ? texture_at(below(TEXTURE_COUNT)) : 0; MEM32(tex + 0x64) = below(2);
    for (int k = 0; k < 3; ++k) MEM32(tex + 0x7C + 4 * k) = mode;
    for (uint32_t k = 0; k < RECORD_BYTES / 4; ++k) MEM32(BINDINGS + 4 * k) = rnd();
    MEM32(BINDINGS) = below(3) ? SELF : 0; MEM32(BINDINGS + 0x160) = CONTEXT; MEM32(BINDINGS + 0x144) = below(20);
    for (int k = 0; k < ELEMENTS; ++k) MEM32(BINDINGS + 8 + 16 * k) = below(40) ? 0 : texture_at(0);
    registers();
    g_ecx = BINDINGS;
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4);
    arg[0] = slot << 16 | below(16); arg[1] = tex; arg[2] = below(4);
    taken5[4] += same_result("shader texture", void_bs2_shader_texture, sub_10C95590); ++cases5[4];
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
    rng_state = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) * 2654435761u | 1u : 1u;
    lifted_reserve();
    g_fs_base = TIB;
    image();
    area_add(GPTR(OBJ), OBJ_SIZE, 0);
    area_add(GPTR(STREAM_LISTS), 0x850, 0);
    area_add(&H, sizeof H, 0);
    area_add(GPTR(STACK), STACK_SIZE, STACK);
    /* the classes: what the table says against the lifted getters */
    for (int mode = 1; mode <= 2; ++mode) {
        streams_mode = replay_mode = guid_mode = constants_mode = mode;
        for (unsigned r = 0; r < rounds; ++r) {
            notes_round();
            if (r % 16 == 0) scene();
            streams_case(); words_case(); record_case(); replay_case();
            guid_case(); guid_case(); matrix_case(); matrix_case(); matrix_case(); shader_texture_case();
        }
        printf("mode %d: streams %u of %u native, material words %u/%u, record copy %u/%u, replay %u/%u (%u streams, %u textures, %u vertex textures), %u refused with need: all equal\n",
               mode, taken[0], cases[0], taken[1], cases[1], taken[2], cases[2], taken[3], cases[3], taken[4], taken[5], taken[6], first_uses);
        printf("mode %d: GUID %u/%u, view matrix %u/%u, screen matrix %u/%u, pixel matrix %u/%u, shader texture %u/%u: all equal\n", mode, taken5[0], cases5[0],
               taken5[1], cases5[1], taken5[2], cases5[2], taken5[3], cases5[3], taken5[4], cases5[4]);
    }
    tally *t[7] = { &streams_tally, &replay_tally, &words_tally, &record_tally, &guid_tally, &matrix_tally, &shader_texture_tally };
    for (int i = 0; i < 7; ++i) {
        printf("compare mode, %s: %llu calls, %llu different\n", t[i]->name, (unsigned long long)t[i]->calls, (unsigned long long)t[i]->different);
        if (t[i]->different || !t[i]->calls) return 1;
    }
    return 0;
}
