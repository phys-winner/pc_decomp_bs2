#include "host.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
/* Translucent draw order of flat sheets (leaf litter, dirt and mist lying over a floor). FTranslucentDrawItem (10BCE800) sorts
 * by the distance to the item's centre (mode 0) unless the material asks for mode 2: a plane through the sheet, everything on
 * the camera's side of it is drawn after it. A leaf sheet is many metres wide, so a mist sprite between it and the camera was
 * often drawn first: the floor got the veil, the leaves did not, and looked like black spots (D4).
 * Mode 2 for these sheets was no cure (R9): the engine (10A50A50) compares by the plane only where two spheres touch and by
 * distance elsewhere, so three items can form a ring, and it stops at the first plane that is not behind the new item. At
 * Adonis: puddle before fog (plane), fog before a wall sheet (plane), wall sheet before puddle (distance, no contact): the
 * puddle came after its fog, black. The water surfaces in view split the list, and one of them, far away, cut the ring; a step
 * that took it out of the picture closed it.
 * So the engine only finds the plane (seams 10BCE842, 10BCE9C7). The sort itself runs with the game's own mode 0
 * (void_bs2_sheet_order, 10A50A50), and its finished list is corrected (void_bs2_sheet_sorted): an item that touches a sheet
 * and stands on the camera's side of it comes after the sheet, one that lies under it before; everything else keeps its place.
 * BIOSHOCK_SHEET_SORT: 0 the game's own order, 1 this one (default), 2 the engine's mode 2 as before (QA). */
#define SHEET_FLAT 0.1f      /* thinnest extent / second extent */
#define SHEET_EXTENT 128.0f  /* second extent (half size), world units */
#define SHEET_LEVEL 16.0f    /* closer to the plane than this: neither above nor under it, the game's order stays */
#define SHEET_ITEMS 256
#define SHEETS 64
#define ITEM_ACTOR 0x114BAFF8u /* method table of FTranslucentDrawItem for actors: +4 mode, +8 centre, +14 radius, +18 plane, +28 camera's distance to it, +50 proxy */
static int sheet_mode = -1;
static _Thread_local int sheet_asked;
static _Thread_local unsigned sheet_count;
static _Thread_local uint32_t sheets[SHEETS];
int void_bs2_sheet_sort(uint32_t proxy, uint32_t mode)
{
    if (sheet_mode < 0) {
        const char *v = getenv("BIOSHOCK_SHEET_SORT");
        int on = v ? atoi(v) : 1;
        void_log("[sheet-sort] %d", on);
        sheet_mode = on == 0 || on == 2 ? on : 1;
    }
    sheet_asked = sheet_mode && !mode && MEM8(MEM32(proxy) + 0x9D) == 8; /* DT_StaticMesh */
    return sheet_asked;
}
int void_bs2_sheet_keep(uint32_t proxy, uint32_t extent)
{
    if (!sheet_asked) return 1;
    sheet_asked = 0;
    float e[3];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t row = proxy + 0xC0 + 16 * i; /* local to world */
        e[i] = fabsf(MEMF(extent + 4 * i)) * sqrtf(MEMF(row) * MEMF(row) + MEMF(row + 4) * MEMF(row + 4) + MEMF(row + 8) * MEMF(row + 8));
    }
    unsigned thin = e[0] <= e[1] ? (e[0] <= e[2] ? 0 : 2) : (e[1] <= e[2] ? 1 : 2);
    float a = e[(thin + 1) % 3], b = e[(thin + 2) % 3], second = a < b ? a : b;
    return second >= SHEET_EXTENT && e[thin] <= second * SHEET_FLAT;
}
/* The sort mode the game itself gives the item, as 10BCE81F reads it. */
static uint32_t sheet_own_mode(uint32_t proxy)
{
    uint32_t actor = MEM32(proxy), sorted = MEM8(actor + 0x9D) ? MEM32(actor + 0xA0) : 0;
    return sorted ? MEM8(sorted + 0x2BC) : 0;
}
/* Entry of the sort: list +0 = the items to sort (nodes {item, next}), +4 the splitting nodes, +8 the result. */
void void_bs2_sheet_order(uint32_t list)
{
    sheet_count = 0;
    if (sheet_mode != 1) return;
    for (uint32_t node = MEM32(list); node; node = MEM32(node + 4)) {
        uint32_t item = MEM32(node);
        if (MEM32(item + 4) != 2 || MEM32(item) != ITEM_ACTOR || sheet_own_mode(MEM32(item + 0x50)) == 2) continue;
        MEM32(item + 4) = 0;
        if (sheet_count < SHEETS) sheets[sheet_count++] = item;
    }
}
struct sheet_item { uint32_t node, item, mode; int sheet; float c[3], r; };
static int sheet_touch(const struct sheet_item *a, const struct sheet_item *b)
{
    float x = a->c[0] - b->c[0], y = a->c[1] - b->c[1], z = a->c[2] - b->c[2], r = a->r + b->r;
    return x * x + y * y + z * z <= r * r;
}
/* Height of the item over the sheet, positive on the camera's side. */
static float sheet_height(const struct sheet_item *s, const struct sheet_item *x)
{
    float a = MEMF(s->item + 0x18), b = MEMF(s->item + 0x1C), c = MEMF(s->item + 0x20), n = sqrtf(a * a + b * b + c * c);
    if (!(n > 0)) return 0;
    float h = (x->c[0] * a + x->c[1] * b + x->c[2] * c - MEMF(s->item + 0x24)) / n;
    return MEMF(s->item + 0x28) < 0 ? -h : h;
}
/* The finished list, first = drawn first. */
void void_bs2_sheet_sorted(uint32_t head)
{
    struct sheet_item v[SHEET_ITEMS];
    uint64_t before[SHEET_ITEMS][SHEET_ITEMS / 64], done[SHEET_ITEMS / 64] = { 0 };
    unsigned n = 0, pairs = 0;
    if (!sheet_count) return;
    for (uint32_t node = head; node; node = MEM32(node + 4), ++n) {
        if (n == SHEET_ITEMS) return;
        struct sheet_item *p = &v[n];
        p->node = node; p->item = MEM32(node); p->mode = MEM32(p->item + 4); p->sheet = 0;
        for (unsigned i = 0; i < 3; ++i) p->c[i] = MEMF(p->item + 8 + 4 * i);
        p->r = MEMF(p->item + 0x14);
        for (unsigned i = 0; i < sheet_count; ++i) if (sheets[i] == p->item) p->sheet = 1;
    }
    memset(before, 0, n * sizeof before[0]);
    for (unsigned s = 0; s < n; ++s) if (v[s].sheet) for (unsigned x = 0; x < n; ++x) {
        if (x == s || v[x].mode == 1 || v[x].mode == 3 || (v[x].sheet && x < s) || !sheet_touch(&v[s], &v[x])) continue;
        int own = v[x].sheet || v[x].mode == 2; /* two planes: the larger one decides, as in the engine */
        unsigned plane = own && v[x].r > v[s].r ? x : s, other = plane == s ? x : s;
        float h = sheet_height(&v[plane], &v[other]);
        if (!(fabsf(h) > SHEET_LEVEL)) continue;
        unsigned first = h > 0 ? plane : other, last = h > 0 ? other : plane;
        before[last][first / 64] |= 1ull << first % 64;
        ++pairs;
    }
    if (!pairs) return;
    /* Always the first item of the game's order whose forerunners are drawn; in a ring (not seen) simply the first one left. */
    uint32_t order[SHEET_ITEMS];
    int moved = 0;
    for (unsigned k = 0; k < n; ++k) {
        int pick = -1, left = -1;
        for (unsigned i = 0; i < n && pick < 0; ++i) {
            if (done[i / 64] >> i % 64 & 1) continue;
            if (left < 0) left = (int)i;
            unsigned w = 0;
            while (w < SHEET_ITEMS / 64 && !(before[i][w] & ~done[w])) ++w;
            if (w == SHEET_ITEMS / 64) pick = (int)i;
        }
        if (pick < 0) pick = left;
        done[pick / 64] |= 1ull << pick % 64;
        order[k] = v[pick].item;
        moved |= pick != (int)k;
    }
    if (moved) for (unsigned k = 0; k < n; ++k) MEM32(v[k].node) = order[k];
}
