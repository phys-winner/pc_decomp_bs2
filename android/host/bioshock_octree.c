/*
 * BS2: which children of an octree cell a ray enters first (10C56860), the leaf of the engine's line check (10C58C30 -> 10C57C10 / 10C57360 for
 * every cell on the way). The original clears a table of 2,048 bytes on its stack, fills in eight entries, turns eleven comparisons into the
 * floats 0 or 1, 2, 4 .. 1024, adds them up and converts eight sums back to integers to look into that table.
 * All it can say is the expression below: a sum finds an entry only when every comparison it adds up holds.
 *
 *   BIOSHOCK_OCTREE   1 = native (default), 2 = both, a difference is logged and the original counts, 0 = original
 */
#include "host.h"
#include <stdlib.h>
#include <string.h>

void sub_10C56860(void);

/* Six parameters of the ray: entry x, y, z and middle x, y, z of the cell. a - b < 0 or not a number, as FCOMI and JB see it. */
static inline uint32_t before(float a, float b) { return !(a - b >= 0.0f); }

static int mode = -1, inner;
static unsigned long long calls, different;

int void_bs2_octree_first(void)
{
    if (__builtin_expect(mode < 0, 0)) {
        const char *e = getenv("BIOSHOCK_OCTREE");
        mode = e && *e >= '0' && *e <= '2' ? *e - '0' : 1;
    }
    if (!mode || inner) return 0;
    float t[6];
    memcpy(t, GPTR(g_esp + 4u), sizeof t);
    const float x = t[0], y = t[1], z = t[2], xm = t[3], ym = t[4], zm = t[5];
    const uint32_t yx = before(y, x), zx = before(z, x), zy = before(z, y), xmz = before(xm, z), ymz = before(ym, z), zmy = before(zm, y);
    const uint32_t found = ((yx & zx & before(ym, x)) | ymz) << 1 | ((yx & zx & before(zm, x)) | (zy & zmy)) | ((zy & before(xm, y)) | xmz) << 2;
    if (__builtin_expect(mode == 2, 0)) {
        inner = 1;
        sub_10C56860();
        inner = 0;
        ++calls;
        if (g_eax != found && ++different <= 16) void_log("[bs2] octree: %08X, original %08X (%a %a %a, %a %a %a)", found, g_eax, x, y, z, xm, ym, zm);
        if (!(calls & 0xFFFFFu)) void_log("[bs2] octree: %llu calls, %llu different", calls, different);
        return 1;
    }
    float rest = ym - z;
    if (__builtin_expect(rest != rest, 0)) { const volatile double a = ym, b = z; rest = (float)(a - b); }       /* which of two NaNs */
    g_eax = found;
    g_ecx = zy | zmy | xmz | ymz ? 0x7FFFFFFFu : 0u;            /* what the conversions leave behind */
    g_edx = 0;
    memset(&g_xmm[0], 0, 2 * sizeof g_xmm[0]);
    if (ymz) g_xmm[0].f32[0] = 1024.0f;
    memcpy(&g_xmm[1], &rest, sizeof rest);
    g_flag_k = FK_ADD; g_flag_a = g_esp - 0x82Cu; g_flag_b = 0x82Cu; g_flag_cf = g_esp < g_flag_a;
    g_esp += 4u;
    return 1;
}
