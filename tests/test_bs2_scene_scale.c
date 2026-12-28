/* Keep the guest scene and effects at one extent. Only the HUD should see the restored viewport. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { OWNER = 0x10000, VIEW = 0x11000, DEVICE = 0x12000, STACK = 0x13000 };
static uint32_t guest[0x14000 / 4], g_ecx, g_esp = STACK;
static const uint32_t full[] = {0, 0, 123, 1800, 810, 456};
#define MEM32(p) guest[(p) / 4]
#define GPTR(p) (&MEM32(p))
#define void_log(...) ((void)0)
#define void_vm_writable(p, n) ((uint64_t)(p) + (n) <= sizeof guest)
#define void_vm_readable void_vm_writable
typedef uint32_t void_regs;
static void void_regs_save(void_regs *r) { *r = g_ecx; }
static void void_regs_load(void_regs *r) { g_ecx = *r; }
static int hdr, scaled, area, unavailable, fail, applied;
static char events[16];
static unsigned count;
static void event(char c) { assert(count + 1 < sizeof events); events[count++] = c; events[count] = 0; }
static void void_call_guest_this(uint32_t pc, uint32_t self, int n, void *args)
{
    assert(pc == 0x10CD07A0u && self == VIEW && !n && !args);
    g_ecx = 0; /* verify register restoration */
    ++applied;
}

#include "scene.inc"

void r10_scene_area(uint32_t w, uint32_t h, uint32_t fw, uint32_t fh)
{
    if (w) assert(w == 1350 && h == 608 && fw == 1800 && fh == 810);
    else assert(!h && !fw && !fh);
    area = !!w;
}
static void check_extent(void)
{
    assert(area == scaled && void_bioshock_scene_percent() == (scaled ? 75 : 100));
    assert(MEM32(VIEW + 24) == (scaled ? 1350 : 1800));
    assert(MEM32(VIEW + 28) == (scaled ? 608 : 810));
    assert(MEM32(DEVICE + 0x1A8) == 1800 && MEM32(DEVICE + 0x1AC) == 810);
}
void sub_10CDD0D0(void) { assert(g_ecx == OWNER); check_extent(); event('B'); }
void sub_10CDE710(void)
{
    if (hdr) { check_extent(); event('T'); } /* tone mapping */
    check_extent();
    event('E'); /* last effect, also reached without HDR */
    if (scaled) MEM32(VIEW + 32) = 0;
    g_ecx = 42;
}
int r10_upscale_available(int mode) { return unavailable != mode; }
int r10_upscale_scene(int mode, uint32_t w, uint32_t h)
{
    assert(!area && scaled && w == 1350 && h == 608 && applied == 1);
    event((char)('0' + mode));
    return fail != mode;
}

static void frame(int percent, int mode, int use_hdr, int expect_scaled, const char *order)
{
    count = applied = 0;
    hdr = use_hdr;
    scaled = expect_scaled;
    void_bioshock_render_scale(percent);
    void_bioshock_upscaler(mode);
    g_ecx = OWNER;
    scene_begin();
    scene_end();
    assert(!strcmp(events, order) && applied == 2 * scaled && g_ecx == 42);
    assert(!scene.owner && !area && void_bioshock_scene_percent() == 100);
    assert(!memcmp(GPTR(VIEW + 12), full, sizeof full)); /* HUD */
    assert(void_bioshock_picture_upscaler() == (percent == 100 ? mode : 0));
}

int main(void)
{
    MEM32(OWNER + 0x3C) = VIEW;
    MEM32(OWNER + 0x40) = MEM32(VIEW + 0x26C) = DEVICE;
    MEM32(STACK + 4) = 1;
    MEM32(DEVICE + 0x1A8) = full[3];
    MEM32(DEVICE + 0x1AC) = full[4];
    memcpy(GPTR(VIEW + 12), full, sizeof full);
    unavailable = fail = -1;
    frame(75, 0, 1, 1, "BTE0");
    frame(75, 0, 0, 1, "BE0");
    frame(75, 1, 1, 1, "BTE1");
    frame(75, 3, 0, 1, "BE3");
    fail = 1;
    frame(75, 1, 0, 1, "BE10");
    unavailable = 1;
    frame(75, 1, 1, 1, "BTE0");
    frame(100, 1, 1, 0, "BTE");
    frame(100, 0, 0, 0, "BE");
    unavailable = 0;
    frame(75, 0, 0, 0, "BE");
    unavailable = -1;
    fail = 0;
    frame(75, 0, 0, 1, "BE0");
    frame(75, 0, 1, 0, "BTE");
    puts("PASS: BS2 HDR on/off, effects before upscale, native HUD, FSR/SGSR, fallback and native resolution");
}
