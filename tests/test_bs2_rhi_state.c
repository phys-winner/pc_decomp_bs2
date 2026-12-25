/* The native indexed draw, state commit and small leaves (render10/r10_engine_bs2.c) against the lifted code: registers,
 * flags, XMM, x87 state, mxcsr, every guest byte, the device state with its reference counts and what reaches the backend.
 * The lifted side calls the device methods as they were before (old_...). tests/test_bs2_rhi_leaves.py builds it. */
#include "bs2_lifted.h"
#include "../android/render10/r10_device.c"
#undef MODE
#include "../android/render10/r10_engine_bs2.c"
#include "../android/render10/r10_ahead.c"
#include "r10_ahead_notes.h"

enum { STACK = 0x100000, STACK_SIZE = 0x8000, OBJ = 0x200000, OBJ_SIZE = 0x40000, TIB = 0x180000,
       CMD = OBJ, DECLS = OBJ + 0x1000, RHI = OBJ + 0x5000, STATES = OBJ + 0x6000, NODES = OBJ + 0x9000, HEADS = OBJ + 0xF000,
       CACHES = OBJ + 0x10000, TABLES = OBJ + 0x1C000, COM = OBJ + 0x20000, CBS = OBJ + 0x22000, LIST = OBJ + 0x24000, DATA = OBJ + 0x26000,
       SHADER_DATA = OBJ + 0x2A000, DEVICE_VTABLE = OBJ + 0x3F000, CHILD_VTABLE = OBJ + 0x3F400, METHODS = 0xF0000000, CHILD = 0xF1000000, MEMCPY = 0xF2000000 };
enum { STATE_COUNT = 6, BUFFERS = 10 };

static struct host_side {
    r10_device device;
    r10_resource cb[2][3], ib[4], odd;
    r10_private priv[4][2];
    r10_state_object depth[6], raster[6], blend[6];
    r10_layout layout[4];
    r10_shader ps[3], vs[3];
    r10_resource tex[3];
    r10_view srv[8], rtv[3];
    r10_state_object sampler[4];
    uint64_t written, versions;
    r10_draw_seen seen;
} H;

/* ---- the COM layer, enough for the device */
static uint32_t com_next;
static uint32_t com_make(void *object, r10_kind kind, uint32_t vtable)
{
    r10_object *o = (r10_object *)object;
    const uint32_t guest = COM + 32u * com_next++, index = com_next;
    o->kind = kind; o->com.guest = guest; o->com.refs = 1000;
    MEM32(guest) = vtable; MEM32(guest + 4) = index;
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

/* ---- the device methods as they were before */
#include "r10_device_before.h"
COM_METHOD(old, UpdateSubresource, 7)
{
    r10_device *d = dev();
    r10_resource *r = r10_resource_from(ARG(1));
    if (ARG(2) || ARG(3) || r->desc.dim != R10_DIM_BUFFER) abort();
    ++d->stats.updates;
    ++r->version;
    d->be->resource_update(d, r, 0, 0, 0, 0, r->desc.width, 1, 1, GPTR(ARG(4)), r->desc.width, r->desc.width);
    return 0;
}
COM_METHOD(old, DrawIndexed, 4) { draw(dev(), 1, ARG(1), 1, ARG(2), (int32_t)ARG(3), 0); return 0; }
COM_METHOD(old, DrawIndexedInstanced, 6) { draw(dev(), 1, ARG(1), ARG(2), ARG(3), (int32_t)ARG(4), ARG(5)); return 0; }
COM_METHOD(kid, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(kid, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(kid, GetPrivateData, 4)      /* r10_private_get for plain data */
{
    r10_object *o = (r10_object *)void_com_host(THIS_);
    r10_private *p = o->priv;
    while (p && memcmp(p->guid, GPTR(ARG(1)), 16)) p = p->next;
    if (!p) { MEM32(ARG(2)) = 0; return 0x887A0002u; }
    if (MEM32(ARG(2)) < p->size) { MEM32(ARG(2)) = p->size; return 0x887A0001u; }
    memcpy(GPTR(ARG(3)), GPTR(p->data), p->size);
    MEM32(ARG(2)) = p->size;
    return 0;
}
static void import_memcpy(void)
{
    const uint32_t *a = (const uint32_t *)GPTR(g_esp + 4u);
    memmove(GPTR(a[0]), GPTR(a[1]), a[2]);
    g_eax = a[0]; g_esp += 4u;
}
void (*lifted_host_lookup(uint32_t va))(void)
{
    switch (va) {
    case METHODS + 0x0C: return old_VSSetConstantBuffers;
    case METHODS + 0x28: return old_PSSetConstantBuffers;
    case METHODS + 0x2C: return old_IASetInputLayout;
    case METHODS + 0x34: return old_IASetIndexBuffer;
    case METHODS + 0x48: return old_IASetPrimitiveTopology;
    case METHODS + 0x20: return old_DrawIndexed;
    case METHODS + 0x38: return old_DrawIndexedInstanced;
    case METHODS + 0x64: return old_OMSetBlendState;
    case METHODS + 0x68: return old_OMSetDepthStencilState;
    case METHODS + 0x74: return old_RSSetState;
    case METHODS + 0x88: return old_UpdateSubresource;
    case CHILD + 4: return kid_AddRef;
    case CHILD + 8: return kid_Release;
    case CHILD + 16: return kid_GetPrivateData;
    case MEMCPY: return import_memcpy;
    }
    return NULL;
}
static uint64_t hash_of(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001B3ull;
    return h;
}
static void backend_update(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t depth,
                           const void *data, uint32_t row, uint32_t slice)
{
    H.written = hash_of(H.written * 31 + (uintptr_t)r + x, data, w);
}
static r10_backend backend;

/* ---- engine state objects, maps and caches */
enum { DEPTH, RASTER, STENCIL, BLEND };
static const struct { uint32_t map, words, bytes, cache, key; } kinds[4] = {
    [DEPTH] = { 0x2A0, 1, 52, 0x1A8, 104 }, [RASTER] = { 0x294, 3, 40, 0x1BC, 52 }, [STENCIL] = { 0x2AC, 2, 56, 0x1A8, 104 }, [BLEND] = { 0x288, 2, 84, 0x1D0, 72 } };
static const uint32_t now_at[4] = { 0x17C, 0x194, 0x184, 0x16C }, was_at[4] = { 0x180, 0x1A0, 0x18C, 0x174 };
static uint32_t node_next, key_of[4][8][3], key_count[4];
static uint32_t state_at(int kind, uint32_t i) { return STATES + 0x800u * kind + 0x80u * i + 8u; }

static int before(int kind, const uint32_t *a, uint32_t node)      /* the engine's order of the packed words */
{
    if (kind == RASTER) {
        for (int i = 0; i < 3; ++i) if (a[i] != MEM32(node + 0xC + 4 * i)) return a[i] < MEM32(node + 0xC + 4 * i);
        return 0;
    }
    if (kind != DEPTH && a[1] != MEM32(node + 0x10)) return a[1] < MEM32(node + 0x10);
    return a[0] < MEM32(node + 0xC);
}
static void tree_add(int kind, const uint32_t *key, uint32_t state)
{
    const uint32_t words = kinds[kind].words, nil = 0xC + 4 * words + 5, head = MEM32(CMD + kinds[kind].map + 4);
    uint32_t at = MEM32(head + 4), parent = head;
    int left = 0;
    while (!MEM8(at + nil)) {
        if (!memcmp(GPTR(at + 0xC), key, 4 * words)) return;
        parent = at;
        left = before(kind, key, at);
        at = MEM32(at + (left ? 0 : 8));
    }
    const uint32_t n = NODES + 0x30 * node_next++;
    MEM32(n) = head; MEM32(n + 4) = parent; MEM32(n + 8) = head;
    memcpy(GPTR(n + 0xC), key, 4 * words);
    MEM32(n + 0xC + 4 * words) = state;
    MEM8(n + nil - 1) = 1; MEM8(n + nil) = 0;
    if (parent == head) MEM32(head + 4) = n; else MEM32(parent + (left ? 0 : 8)) = n;
    memcpy(key_of[kind][key_count[kind]++], key, 4 * words);
}
/* entry layouts: next, key, object */
static void cache_add(uint32_t map, const uint32_t *key, uint32_t key_bytes, uint32_t hash, uint32_t object)
{
    const uint32_t step = 8 + key_bytes, entries = MEM32(RHI + map), n = MEM32(RHI + map + 4), size = MEM32(RHI + map + 0x10);
    for (uint32_t i = 0; i < n; ++i) if (!memcmp(GPTR(entries + step * i + 4), key, key_bytes)) return;
    if (n >= 60) return;
    const uint32_t e = entries + step * n, slot = MEM32(RHI + map + 0xC) + 4 * (hash & (size - 1));
    MEM32(e) = MEM32(slot); memcpy(GPTR(e + 4), key, key_bytes); MEM32(e + 4 + key_bytes) = object;
    MEM32(slot) = n; MEM32(RHI + map + 4) = n + 1;
}
static uint32_t guest_of(void *o) { return ((r10_object *)o)->com.guest; }

static void depth_key(uint32_t depth, uint32_t stencil, uint32_t *key)
{
    memcpy(key, GPTR(depth), 52); memcpy(key + 13, GPTR(stencil), 52);
    if (below(8)) cache_add(0x1A8, key, 104, key[19], guest_of(&H.depth[below(6)]));
}

static void rhi_vtable(void)
{
    static const uint32_t slots[][2] = { { 0xC0, 0x112A44B0 }, { 0xE4, 0x112A46A0 }, { 0xE8, 0x112A46D0 }, { 0xFC, 0x112A4700 }, { 0x100, 0x112A4750 }, { 0x104, 0x112A47B0 },
        { 0x178, 0x112A42B0 }, { 0x1D8, 0x112A75D0 }, { 0x1DC, 0x112A4280 }, { 0x22C, 0x1129EAE0 }, { 0x230, 0x1129EA60 }, { 0x234, 0x1129E9E0 }, { 0x238, 0x1129E960 },
        { 0x23C, 0x1129E8E0 }, { 0x240, 0x1129E860 }, { 0x244, 0x1129E7E0 }, { 0x284, 0x1129EA00 }, { 0x288, 0x1129E980 }, { 0x28C, 0x1129E900 }, { 0x290, 0x1129E880 }, { 0x294, 0x1129E800 } };
    for (unsigned i = 0; i < sizeof slots / sizeof *slots; ++i) MEM32(RHI_VTABLE + slots[i][0]) = slots[i][1];
    MEM32(0x114465CC) = MEMCPY;
    *(float *)GPTR(0x11839FAC) = -0.0000375f; *(double *)GPTR(0x115A41E0) = 16777216.0;
    static const uint8_t guid[16] = { 0x61, 0xE0, 0x7E, 0xF4, 0x5F, 0x06, 0x37, 0x47, 0xAF, 0x94, 0x00, 0x62, 0x37, 0xCB, 0x60, 0x3C };
    memcpy(GPTR(INDEX_FORMAT_GUID), guid, 16);
    /* the image's jump tables of 112A3C40 (primitives to indices) and 112A3BF0 (primitive to topology) */
    static const uint32_t indices[7] = { 0x112A3C4F, 0x112A3C54, 0x112A3C59, 0x112A3C62, 0x112A3C62, 0x112A3C62, 0x112A3C5D };
    static const uint32_t topologies[7] = { 0x112A3C1C, 0x112A3BFC, 0x112A3C02, 0x112A3C0E, 0x112A3C0E, 0x112A3C0E, 0x112A3C08 };
    memcpy(GPTR(0x112A3C74), indices, 28); memcpy(GPTR(0x112A3C24), topologies, 28);
}

static void scene(void)
{
    memset(GPTR(OBJ), 0, OBJ_SIZE);
    memset(&H, 0, sizeof H);
    com_next = node_next = 0;
    memset(key_count, 0, sizeof key_count);
    for (int i = 0; i < 128; ++i) MEM32(DEVICE_VTABLE + 4 * i) = METHODS + 4 * i;
    for (int i = 0; i < 32; ++i) MEM32(CHILD_VTABLE + 4 * i) = CHILD + 4 * i;
    for (uint32_t i = 0; i < 0x400; ++i) MEM32(CMD + 4 * i) = rnd();
    for (uint32_t i = 0; i < 0x80; ++i) MEM32(RHI + 4 * i) = below(3);
    com_make(&H.device, R10_KIND_DEVICE, DEVICE_VTABLE);
    H.device.be = &backend; backend.resource_update = backend_update;
    MEM32(RHI_POINTER) = RHI; MEM32(RHI) = RHI_VTABLE; MEM32(RHI + 8) = guest_of(&H.device);
    for (int i = 0; i < 6; ++i) { com_make(&H.depth[i], R10_KIND_DEPTH, CHILD_VTABLE); com_make(&H.raster[i], R10_KIND_RASTER, CHILD_VTABLE); com_make(&H.blend[i], R10_KIND_BLEND, CHILD_VTABLE); }
    for (int i = 0; i < 4; ++i) com_make(&H.layout[i], R10_KIND_LAYOUT, CHILD_VTABLE);
    for (int i = 0; i < 3; ++i) { com_make(&H.ps[i], R10_KIND_PS, CHILD_VTABLE); com_make(&H.vs[i], R10_KIND_VS, CHILD_VTABLE); }
    for (int i = 0; i < 4; ++i) com_make(&H.sampler[i], R10_KIND_SAMPLER, CHILD_VTABLE);
    for (int i = 0; i < 3; ++i) { com_make(&H.tex[i], R10_KIND_TEXTURE2D, CHILD_VTABLE); H.tex[i].desc.dim = R10_DIM_TEXTURE2D; }
    for (int i = 0; i < 8; ++i) { com_make(&H.srv[i], i == 7 ? R10_KIND_RTV : R10_KIND_SRV, CHILD_VTABLE); H.srv[i].res = &H.tex[below(3)]; H.srv[i].mips = 1 + below(3); H.srv[i].layers = 1; H.srv[i].first_mip = below(3); }
    for (int i = 0; i < 3; ++i) { com_make(&H.rtv[i], R10_KIND_RTV, CHILD_VTABLE); H.rtv[i].res = &H.tex[i]; H.rtv[i].mips = 1; H.rtv[i].layers = 1; H.rtv[i].first_mip = below(3); }

    /* constant buffers: three size classes of 1024, 512, 256 bytes */
    for (int s = 0; s < 2; ++s) {
        const uint32_t cb = CBS + 0x100 * s, at = CBS + 0x800 + 0x100 * s;
        MEM32(RHI + (s ? 0x1F0 : 0x1E4)) = CBS + 0x700 + 4 * s; MEM32(CBS + 0x700 + 4 * s) = cb;
        MEM32(cb + 0x1C) = RHI; MEM32(cb + 0x20) = 1024; MEM32(cb + 0x24) = below(2); MEM32(cb + 0x28) = SHADER_DATA + 0x1000 * s;
        MEM32(cb + 0x2C) = at; MEM32(cb + 0x34) = at + 0x20; MEM32(cb + 0x38) = 3; MEM32(cb + 0x30) = below(3); MEM32(cb + 0x3C) = 16 * below(65);
        for (int k = 0; k < 3; ++k) {
            r10_resource *r = &H.cb[s][k];
            com_make(r, R10_KIND_BUFFER, CHILD_VTABLE);
            r->desc.dim = R10_DIM_BUFFER; r->desc.width = 2048u >> k; r->subresources = 1;
            MEM32(at + 4 * k) = at + 0x40 + 4 * k; MEM32(at + 0x40 + 4 * k) = guest_of(r);
        }
        for (int k = 0; k < 512; ++k) MEM32(SHADER_DATA + 0x1000 * s + 4 * k) = rnd();
    }
    for (int i = 0; i < 4; ++i) {
        r10_resource *r = &H.ib[i];
        com_make(r, R10_KIND_BUFFER, CHILD_VTABLE);
        r->desc.dim = R10_DIM_BUFFER; r->desc.width = 4096; r->subresources = 1;
        MEM32(DATA + 16 * i) = below(2) ? 57 : 42;
        for (int k = 0; k < 2; ++k) for (int b = 0; b < 16; ++b) H.priv[i][k].guid[b] = (uint8_t)rnd();
        r10_private *p = &H.priv[i][below(2)];
        H.priv[i][0].next = &H.priv[i][1]; H.priv[i][0].size = H.priv[i][1].size = 4; H.priv[i][0].data = H.priv[i][1].data = DATA + 16 * i + 8;
        if (below(6)) { memcpy(p->guid, GPTR(INDEX_FORMAT_GUID), 16); p->data = DATA + 16 * i; }
        if (below(5)) r->obj.priv = &H.priv[i][0];
    }
    MEM32(RHI + 0x54) = LIST; MEM32(RHI + 0x58) = below(4); MEM32(RHI + 0x5C) = 8 + below(8); MEM32(RHI + 0x60) = below(3) ? below(2) : 2 + below(4);

    /* state objects, few different ones */
    for (int kind = 0; kind < 4; ++kind) for (uint32_t i = 0; i < STATE_COUNT; ++i) {
        const uint32_t v = state_at(kind, i);
        MEM32(v - 4) = below(25) ? 1 + below(3) : 0;
        for (uint32_t k = 0; k < kinds[kind].bytes / 4; ++k) MEM32(v + 4 * k) = below(4);
        if (kind == RASTER) MEM32(v + 12) = below(2) ? rnd() : 0;
    }
    /* the maps of the command context */
    for (int kind = 0; kind < 4; ++kind) {
        const uint32_t map = CMD + kinds[kind].map, head = HEADS + 0x40 * kind;
        MEM32(map + 4) = head; MEM32(head) = MEM32(head + 4) = MEM32(head + 8) = head; MEM8(head + 0xC + 4 * kinds[kind].words + 5) = 1;
        for (int i = 1 + below(8); i > 0; --i) {
            uint32_t key[3];
            for (int k = 0; k < 3; ++k) key[k] = below(3) ? below(3) : rnd();
            tree_add(kind, key, below(25) ? state_at(kind, below(STATE_COUNT)) : 0);
        }
    }
    /* the caches of the RHI */
    for (int i = 0; i < 3; ++i) {
        static const uint32_t maps[3] = { 0x1A8, 0x1BC, 0x1D0 };
        const uint32_t size = 1u << below(4), table = TABLES + 0x100 * i;
        MEM32(RHI + maps[i]) = CACHES + 0x4000 * i; MEM32(RHI + maps[i] + 4) = 0; MEM32(RHI + maps[i] + 8) = 64; MEM32(RHI + maps[i] + 0xC) = table; MEM32(RHI + maps[i] + 0x10) = size;
        for (uint32_t k = 0; k < size; ++k) MEM32(table + 4 * k) = 0xFFFFFFFFu;
    }
    uint32_t key[26];
    memcpy(GPTR(RHI + 0x64), GPTR(state_at(DEPTH, below(6))), 52);
    memcpy(GPTR(RHI + 0x98), GPTR(state_at(STENCIL, below(6))), 52);
    memcpy(GPTR(RHI + 0xCC), GPTR(state_at(RASTER, below(6))), 40);
    memcpy(GPTR(RHI + 0xF4), GPTR(state_at(BLEND, below(6))), 68);
    for (int a = 0; a < 6; ++a) for (int b = 0; b < 6; ++b) depth_key(state_at(DEPTH, a), state_at(STENCIL, b), key);
    const uint32_t bias = (uint32_t)(int32_t)__builtin_floor((double)(float)((double)*(float *)GPTR(0x11839FAC) * 16777216.0));
    for (int a = 0; a < 6; ++a) {
        memcpy(key, GPTR(state_at(RASTER, a)), 40);
        if (!key[1]) key[1] = 1;
        if (!key[0]) key[0] = 3;
        key[10] = bias + key[3]; key[11] = MEM32(RHI + 0x13C); key[12] = MEM32(RHI + 0x34);
        if (below(10)) cache_add(0x1BC, key, 52, key[1], guest_of(&H.raster[below(6)]));
        memcpy(key, GPTR(state_at(BLEND, a)), 68); key[17] = MEM8(RHI + 0x140);
        if (below(10)) cache_add(0x1D0, key, 72, key[9], below(15) ? guest_of(&H.blend[below(6)]) : 0);
    }
    /* vertex declarations with their bound shader state */
    for (int i = 0; i < 4; ++i) {
        const uint32_t ref = DECLS + 0x3800 + 32 * i + 8;
        MEM32(DECLS + 0xC00 * i + 0x844) = below(15) ? ref : 0;
        MEM32(ref) = below(15) ? guest_of(&H.layout[i]) : 0; MEM32(ref - 4) = 1 + below(3);
    }
    for (int i = 0; i < 3; ++i) { MEM32(DATA + 0x100 + 32 * i) = 1 + below(3); }
    r10_state *st = &H.device.st;
    st->sample_mask = below(2) ? 0xFFFFFFFFu : 1;
    st->depth = &H.depth[below(6)]; st->raster = &H.raster[below(6)]; st->blend = below(4) ? &H.blend[below(6)] : NULL; st->layout = below(4) ? &H.layout[below(4)] : NULL;
    st->vs.cb[0] = below(4) ? &H.cb[0][below(3)] : NULL; st->ps.cb[0] = below(4) ? &H.cb[1][below(3)] : NULL;
    st->rtv_count = below(3);
    for (uint32_t i = 0; i < st->rtv_count; ++i) st->rtv[i] = &H.rtv[below(3)];
    if (below(2)) st->dsv = &H.rtv[below(3)];
    st->ib = below(4) ? &H.ib[below(4)] : NULL; st->ib_format = 57; st->topology = 4;
    st->vs.shader = below(4) ? &H.vs[below(3)] : NULL; st->ps.shader = below(4) ? &H.ps[below(3)] : NULL;
}

static void registers(void)
{
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = below(2);
    g_esp = STACK + STACK_SIZE - 0x100 - 4 * below(8);
    MEM32(g_fs_base) = STACK + STACK_SIZE - 0x40;
    g_mxcsr = below(2) ? 0x1F80 : 0x3F80;
    for (int i = 0; i < 8; ++i) { g_xmm[i].u64[0] = rnd(); g_xmm[i].u64[1] = rnd(); }
    for (int i = 0; i < 16; ++i) MEM32(g_esp + 4 * i) = rnd();
    r10_draw_watch = &H.seen;
}

static unsigned taken[12], cases[12];

static void commit_case(void)
{
    /* the words: mostly one of the map, often unchanged */
    for (int kind = 0; kind < 4; ++kind) {
        const uint32_t bytes = 4 * kinds[kind].words;
        if (below(3)) memcpy(GPTR(CMD + now_at[kind]), key_of[kind][below(key_count[kind])], bytes);
        if (below(40) == 0) MEM32(CMD + now_at[kind]) = rnd();
        if (below(2)) memcpy(GPTR(CMD + was_at[kind]), GPTR(CMD + now_at[kind]), bytes);
    }
    MEM32(CMD + 0x68) = below(40) ? DECLS + 0xC00 * below(4) : 0;
    if (below(2)) MEM32(CMD + 0x1AC) = MEM32(CMD + 0x68);
    MEM32(CMD + 0x2C0) = DATA + 0x400 + 4 * below(16); MEM32(CMD + 0x2D8) = DATA + 0x1400 + 4 * below(16);
    for (int i = 0; i < 24; ++i) MEM32(DATA + 0x400 + 4 * below(0x800)) = rnd();
    MEM32(CMD + 0x2E8) = below(3) ? below(255) : below(40) ? 0 : 5000; MEM32(CMD + 0x2EC) = below(3) ? below(255) : below(40) ? 0 : 0x3FFF;
    MEM32(CMD + 0x2F0) = below(2); MEM32(CMD + 0x2F4) = below(2); MEM32(CMD + 0x2F8) = below(2);
    int changed[4];
    for (int kind = 0; kind < 4; ++kind) changed[kind] = memcmp(GPTR(CMD + was_at[kind]), GPTR(CMD + now_at[kind]), 4 * kinds[kind].words) != 0;
    registers();
    g_ecx = CMD;
    if (below(200) == 0) MEM32(RHI) = RHI_VTABLE + 4;
    const int got = same_result("state commit", void_bs2_commit_state, sub_10CCE4B0);
    taken[0] += got; ++cases[0];
    if (got) for (int kind = 0; kind < 4; ++kind) taken[4 + kind] += changed[kind];
    else {
        /* refused: only for a first use, a last reference, no declaration, too many constants, another RHI */
        const uint32_t decl = MEM32(CMD + 0x68), ref = decl ? MEM32(decl + 0x844) : 0;
        int reason = !ref || !MEM32(ref) || MEM32(RHI) != RHI_VTABLE || (MEM32(CMD + 0x2E8) >= 256 && MEM32(CMD + 0x2E8)) || MEM32(CMD + 0x2EC) >= 256;
        for (int kind = 0; kind < 4; ++kind) for (uint32_t i = 0; i < STATE_COUNT; ++i) reason |= changed[kind] && !MEM32(state_at(kind, i) - 4);
        if (!reason) {
            ++taken[3];
            if (lifted_alone(sub_10CCE4B0)) { fprintf(stderr, "state commit: refused without need\n"); exit(1); }
        }
    }
    MEM32(RHI) = RHI_VTABLE;
}
static void draw_case(void)
{
    static const uint32_t prims[5] = { 0, 0, 1, 2, 6 };
    for (int s = 0; s < 2; ++s) {
        const uint32_t cb = CBS + 0x100 * s;
        if (below(2)) MEM32(cb + 0x24) = below(3);
        if (below(2)) MEM32(cb + 0x3C) = below(20) ? 16 * below(65) : below(2) ? 0 : 1025;
        MEM32(SHADER_DATA + 0x1000 * s + 4 * below(256)) = rnd();
    }
    registers();
    g_ecx = RHI;
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4);
    arg[0] = below(80) ? guest_of(&H.ib[below(4)]) + 4 : 0; arg[1] = below(40) ? prims[below(5)] : 3 + below(5); arg[2] = below(2) ? below(1000) : (uint32_t)-(int)below(50);
    arg[5] = below(1000); arg[6] = below(400);
    if (arg[1] == 5 || !arg[0]) arg[1] = 9;      /* asserts and crashes of the engine: only the refusal is of interest */
    if (below(6) == 0) MEM32(RHI + 0x58) = below(12);
    taken[1] += same_result("indexed draw", void_bs2_draw_indexed, sub_112A6970); ++cases[1];
    if (MEM32(RHI + 0x58) > 7) MEM32(RHI + 0x58) = 0;
}
/* The device's binding methods against what they were (r10_device_before.h), with the bindings that are there already. */
static void (*method_now)(void);
static int method_native(void) { method_now(); return 1; }
static void method_case(void)
{
#define PAIR(name) { dev_##name, old_##name, #name }
    static const struct { void (*now)(void), (*before)(void); const char *name; } m[] = {
        PAIR(VSSetConstantBuffers), PAIR(PSSetConstantBuffers), PAIR(GSSetConstantBuffers), PAIR(VSSetShaderResources), PAIR(PSSetShaderResources), PAIR(GSSetShaderResources),
        PAIR(VSSetSamplers), PAIR(PSSetSamplers), PAIR(GSSetSamplers), PAIR(IASetVertexBuffers), PAIR(IASetIndexBuffer), PAIR(IASetInputLayout), PAIR(IASetPrimitiveTopology),
        PAIR(OMSetBlendState), PAIR(OMSetDepthStencilState), PAIR(RSSetState), PAIR(UpdateSubresource),
        PAIR(VSSetShader), PAIR(PSSetShader) };
    enum { ARRAY = DATA + 0x3D00 };
    const unsigned i = below(sizeof m / sizeof *m);
    registers();
    uint32_t *arg = (uint32_t *)GPTR(g_esp + 4), *list = (uint32_t *)GPTR(ARRAY);
    arg[0] = guest_of(&H.device);
    arg[1] = below(6) ? below(3) : below(20); arg[2] = below(6) ? below(5) : below(20); arg[3] = below(12) ? ARRAY : 0;
    for (int k = 0; k < 24; ++k) {
        void *o = i < 3 ? (void *)&H.cb[below(2)][below(3)] : i < 6 ? (void *)&H.srv[below(8)] : i < 9 ? (void *)&H.sampler[below(4)] : (void *)&H.ib[below(4)];
        list[k] = below(5) ? guest_of(o) : 0; list[24 + k] = 16 * below(3); list[48 + k] = 32 * below(2);
    }
    switch (i) {
    case 9: arg[4] = below(9) ? ARRAY + 96 : 0; arg[5] = below(9) ? ARRAY + 192 : 0; break;
    case 10: arg[1] = list[0]; arg[2] = below(2) ? 57 : 42; arg[3] = 2 * below(2); break;
    case 11: arg[1] = below(5) ? guest_of(&H.layout[below(4)]) : 0; break;
    case 13: arg[1] = below(5) ? guest_of(&H.blend[below(6)]) : 0; arg[2] = below(4) ? DATA + 0x400 + 16 * below(3) : 0; arg[3] = below(5) ? 0xFFFFFFFFu : 1; break;
    case 14: arg[1] = below(5) ? guest_of(&H.depth[below(6)]) : 0; arg[2] = below(3); break;
    case 15: arg[1] = below(5) ? guest_of(&H.raster[below(6)]) : 0; break;
    case 16: arg[1] = guest_of(&H.cb[below(2)][below(3)]); arg[2] = arg[3] = 0; arg[4] = SHADER_DATA; arg[5] = arg[6] = below(64); break;
    case 17: arg[1] = below(5) ? guest_of(&H.vs[below(3)]) : 0; break;
    case 18: arg[1] = below(5) ? guest_of(&H.ps[below(3)]) : 0; break;
    }
    method_now = m[i].now;
    taken[10] += same_result(m[i].name, method_native, m[i].before); ++cases[10];
}
static void leaf_cases(void)
{
    /* the 16 byte key map */
    enum { MAP = DATA + 0x3000, ENTRY = DATA + 0x3100, TABLE = DATA + 0x3000 + 0x40, KEY = DATA + 0x3F00 };
    const uint32_t size = 1u << below(5), n = below(20);
    for (uint32_t i = 0; i < size; ++i) MEM32(TABLE + 4 * i) = 0xFFFFFFFFu;
    MEM32(MAP) = ENTRY; MEM32(MAP + 4) = n; MEM32(MAP + 0xC) = TABLE; MEM32(MAP + 0x10) = size;
    const int wide = below(2);
    for (uint32_t i = 0; i <= n; ++i) {
        uint32_t k[4];
        for (int j = 0; j < 4; ++j) k[j] = wide ? rnd() : below(2);
        const uint16_t *w = (const uint16_t *)k;
        const uint32_t hash = w[0] * 0x2823Bu + w[1] * 0x1003u + w[2] * 0x407u + w[3] * 0x101u + w[4] * 0x43u + w[5] * 17u + w[6] * 5u + w[7], slot = TABLE + 4 * (hash & (size - 1));
        if (i == n) { memcpy(GPTR(KEY), below(4) && n ? GPTR(ENTRY + 24 * below(n) + 4) : (void *)k, 16); break; }
        MEM32(ENTRY + 24 * i) = MEM32(slot); memcpy(GPTR(ENTRY + 24 * i + 4), k, 16); MEM32(ENTRY + 24 * i + 20) = rnd(); MEM32(slot) = i;
    }
    registers();
    g_ecx = MAP; MEM32(g_esp + 4) = KEY;
    taken[2] += same_result("find", void_bs2_find_16, sub_10C91DF0); ++cases[2];
    /* reference copies */
    registers();
    g_ecx = KEY; MEM32(g_esp + 4) = KEY + 0x20;
    MEM32(KEY) = below(6) ? guest_of(&H.ps[below(3)]) + 4 : 0;
    taken[8] += same_result("pixel shader copy", void_bs2_copy_pixel_shader, sub_10C855C0); ++cases[8];
    registers();
    g_ecx = KEY; MEM32(g_esp + 4) = KEY + 0x20;
    MEM32(KEY) = below(6) ? DATA + 0x104 + 32 * below(3) : 0;
    taken[9] += same_result("vertex shader copy", void_bs2_copy_vertex_shader, sub_10C85580); ++cases[9];
}

/* A declaration is deleted (10C89DB0) and its memory gets another owner; the next commit must not look at it. */
void sub_10CC3A60(void);
static unsigned deleted[2];
static void deleted_case(void)
{
    enum { DEVICE = CMD - CTX, SCENE = DATA + 0x3F40 };
    const uint32_t declaration = DECLS + 0xC00 * below(4), other = DECLS + 0xC00 * below(4), reference = MEM32(declaration + 0x844), device = below(8) ? DEVICE : 0;
    if (!reference) return;
    static uint8_t kept[0xC00], before[0x400], after[0x400];
    memcpy(kept, GPTR(declaration), sizeof kept);
    const uint32_t count = MEM32(reference - 4), was = MEM32(CMD + 0x68), was_set = MEM32(CMD + 0x1AC);
    MEM32(reference - 4) = 3;
    MEM32(CMD + 0x68) = other; MEM32(CMD + 0x1AC) = below(4) ? DECLS + 0xC00 * below(4) : 0;
    MEM32(declaration + 0x88C) = device;
    MEM32(DEVICE + 0x204C) = below(2) ? SCENE : 0; MEM32(SCENE + 0x38) = below(2) ? declaration : other;
    const uint32_t cached = MEM32(SCENE + 0x38);
    memcpy(before, GPTR(CMD), sizeof before);
    registers();
    g_ecx = declaration;
    const uint32_t r[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    if (void_bs2_forget_declaration()) exit(1);
    const uint32_t s[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    const int current = device && other == declaration;
    memcpy(after, GPTR(CMD), sizeof after);
    if (current) memset(before + 0x68, 0, 4);
    if (device && *(uint32_t *)(before + 0x1AC) == declaration) *(uint32_t *)(before + 0x1AC) = 1;
    if (memcmp(r, s, sizeof r) || memcmp(before, after, sizeof before) || memcmp(kept, GPTR(declaration), 0x88C) ||
        MEM32(SCENE + 0x38) != (device && MEM32(DEVICE + 0x204C) && cached == declaration ? 0 : cached)) { fprintf(stderr, "deleted declaration: wrong change\n"); exit(1); }
    sub_10CC3A60();
    if (MEM32(declaration + 0x844) || MEM32(reference - 4) != 2) { fprintf(stderr, "deleted declaration: destructor\n"); exit(1); }
    if (current) {                          /* the memory gets another owner: what looks like a reference counts the looks */
        memset(GPTR(declaration), 0xEE, 0x890);
        MEM32(declaration + 0x844) = reference;
        for (int kind = 0; kind < 4; ++kind) memcpy(GPTR(CMD + was_at[kind]), GPTR(CMD + now_at[kind]), 4 * kinds[kind].words);
        MEM32(CMD + 0x2F4) = 1; MEM32(CMD + 0x2F8) = 1;
        registers();
        g_ecx = CMD;
        if (!void_bs2_commit_state()) sub_10CCE4B0();
        if (MEM32(CMD + 0x1AC) || (MEM32(CMD + 0x68))) { fprintf(stderr, "deleted declaration: commit\n"); exit(1); }
        ++deleted[1];
    }
    ++deleted[0];
    memcpy(GPTR(declaration), kept, sizeof kept);
    MEM32(reference - 4) = count; MEM32(CMD + 0x68) = was; MEM32(CMD + 0x1AC) = was_set;
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
    rng_state = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) * 2654435761u | 1u : 1u;
    lifted_reserve();
    g_fs_base = TIB;
    rhi_vtable();
    area_add(GPTR(OBJ), OBJ_SIZE, 0);
    area_add(&H, sizeof H, 0);
    area_add(GPTR(STACK), STACK_SIZE, STACK);
    for (int mode = 1; mode <= 2; ++mode) {
        state_mode = draw_mode = leaves_mode = mode;
        for (unsigned r = 0; r < rounds; ++r) {
            notes_round();
            if (r % 16 == 0) scene();
            commit_case(); draw_case(); leaf_cases(); method_case(); deleted_case();
        }
        printf("mode %d: commit %u of %u native (depth %u, raster %u, stencil %u, blend %u changed; %u first uses), draw %u/%u, find %u/%u, copies %u/%u %u/%u, %u device methods: all equal\n",
               mode, taken[0], cases[0], taken[4], taken[5], taken[6], taken[7], taken[3], taken[1], cases[1], taken[2], cases[2], taken[8], cases[8], taken[9], cases[9], taken[10]);
    }
    printf("deleted declarations: %u, %u of them the current one\n", deleted[0], deleted[1]);
    tally *t[4] = { &state_tally, &draw_tally, &find_tally, &copy_tally };
    for (int i = 0; i < 4; ++i) {
        printf("compare mode, %s: %llu calls, %llu different\n", t[i]->name, (unsigned long long)t[i]->calls, (unsigned long long)t[i]->different);
        if (t[i]->different || !t[i]->calls) return 1;
    }
    return 0;
}
