/* Draw order of flat translucent sheets (android/host/bioshock_sheet_sort.c) inside a copy of the engine's own sort: comparator
 * 10A4F6A0, splitting node and insertion lists of 10A50A50. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include "host.h"
uint8_t test_memory[1 << 20];
void void_log(const char *f, ...) { (void)f; }
#include "../android/host/bioshock_sheet_sort.c"
enum { ITEMS = 0x1000, PROXIES = 0x20000, ACTORS = 0x60000, NODES = 0x80000, LIST = 0x100 };
static unsigned count;
static float camera[3];
static uint32_t item_of(unsigned i) { return ITEMS + i * 0x60; }
static unsigned add(float x, float y, float z, float r, int sheet)
{
    unsigned i = count++;
    uint32_t t = item_of(i), proxy = PROXIES + i * 0x180, actor = ACTORS + i * 0x100, node = NODES + i * 8;
    float d = (x - camera[0]) * (x - camera[0]) + (y - camera[1]) * (y - camera[1]) + (z - camera[2]) * (z - camera[2]);
    MEM32(t) = ITEM_ACTOR; MEM32(t + 4) = sheet ? 2 : 0; MEM32(t + 0x50) = proxy; MEM32(proxy) = actor; MEM8(actor + 0x9D) = 8; MEM32(actor + 0xA0) = 0;
    MEMF(t + 8) = x; MEMF(t + 12) = y; MEMF(t + 16) = z; MEMF(t + 0x14) = r; MEMF(t + 0x2C) = d;
    MEMF(t + 0x18) = 0; MEMF(t + 0x1C) = 0; MEMF(t + 0x20) = 1; MEMF(t + 0x24) = z; MEMF(t + 0x28) = camera[2] > z ? 1.0f : -1.0f;
    MEM32(node) = t; MEM32(node + 4) = 0;
    if (i) MEM32(node - 4) = node; else MEM32(LIST) = node;
    return i;
}
/* 10A4F6A0: 1 = the new item a comes after b */
static int engine_after(uint32_t a, uint32_t b)
{
    uint32_t ma = MEM32(a + 4), mb = MEM32(b + 4);
    unsigned how = (mb == 2 ? 1 : mb) * 2 | (ma == 2 ? 1 : ma);
    if ((ma == 2 && !mb) || (mb == 2 && !ma) || (ma == 2 && mb == 2)) {
        float x = MEMF(a + 8) - MEMF(b + 8), y = MEMF(a + 12) - MEMF(b + 12), z = MEMF(a + 16) - MEMF(b + 16);
        if (sqrtf(x * x + y * y + z * z) > MEMF(a + 0x14) + MEMF(b + 0x14)) how = 0;
    }
    if (how == 3) how = ma == 1 ? 1 : mb == 1 || MEMF(b + 0x14) > MEMF(a + 0x14) ? 2 : 1; /* a splitting surface (mode 1) always gives the plane */
    if (!how) return MEMF(b + 0x2C) > MEMF(a + 0x2C);
    uint32_t s = how == 1 ? a : b, o = how == 1 ? b : a;
    float h = (MEMF(o + 8) * MEMF(s + 0x18) + MEMF(o + 12) * MEMF(s + 0x1C) + MEMF(o + 16) * MEMF(s + 0x20) - MEMF(s + 0x24)) * MEMF(s + 0x28);
    return how == 1 ? h < 0 : h > 0;
}
/* 10A50A50: every item goes to one side of the splitting node (item NODE, here one), there into a list (10A4FF40, 10A4FEE0):
 * the planes first, each item before the first plane, then before the first other one, that it does not come after. */
static unsigned place[256];
static uint32_t splitter;
static void insert(uint32_t *list, unsigned *n, uint32_t t)
{
    unsigned lo = 0, hi = *n;
    for (unsigned mode = 2; mode != ~0u; mode = mode ? 0 : ~0u) for (unsigned k = lo; k < hi; ++k) {
        if (MEM32(MEM32(list[k]) + 4) != mode) continue;
        if (engine_after(MEM32(t), MEM32(list[k]))) lo = k; else { hi = k; break; }
    }
    memmove(list + hi + 1, list + hi, (*n - hi) * sizeof *list);
    list[hi] = t; ++*n;
}
static void sort(void)
{
    static uint32_t side[2][256]; unsigned n[2] = { 0, 0 }, k = 0;
    void_bs2_sheet_order(LIST);
    for (unsigned pass = 0; pass < 2; ++pass) for (uint32_t node = MEM32(LIST); node; node = MEM32(node + 4))
        if ((MEM32(MEM32(node) + 4) == 2) == !pass) { unsigned near = splitter && !engine_after(splitter, MEM32(node)); insert(side[near], &n[near], node); }
    uint32_t last = 0, head = 0;
    for (unsigned s = 0; s < 2; ++s) for (unsigned i = 0; i < n[s]; ++i) { if (last) MEM32(last + 4) = side[s][i]; else head = side[s][i]; last = side[s][i]; MEM32(last + 4) = 0; }
    void_bs2_sheet_sorted(head);
    for (uint32_t node = head; node; node = MEM32(node + 4)) place[(MEM32(node) - ITEMS) / 0x60] = k++;
}
/* Seen from above: sheets and fog quads (flat, plane mode by our seam), mist over them, under them things of both kinds (mode 0, or
 * the game's own plane mode like the puddle of Adonis), and one upright splitting node. */
enum { SPLIT = 0x90000 };
static unsigned sheets_n;
static void scene(uint32_t seed)
{
#define R(lo, hi) ((lo) + ((hi) - (lo)) * (float)rand() / (float)RAND_MAX)
    srand(seed); count = 0; memset(test_memory, 0, sizeof test_memory);
    camera[0] = R(-300, 300); camera[1] = R(-300, 300); camera[2] = R(200, 400);
    sheets_n = 1 + rand() % 5;
    unsigned mist = 1 + rand() % 10, under = rand() % 5;
    for (unsigned i = 0; i < sheets_n; ++i) add(R(-1500, 1500), R(-1500, 1500), R(0, 90), R(180, 1100), 1);
    for (unsigned i = 0; i < mist; ++i) add(R(-1500, 1500), R(-1500, 1500), R(110, 190), R(60, 900), 0);
    for (unsigned i = 0; i < under; ++i) {
        unsigned k = add(R(-1500, 1500), R(-1500, 1500), R(-120, -20), R(60, 300), rand() % 2);
        MEM32(ACTORS + k * 0x100 + 0xA0) = SPLIT + 0x800; /* a material with the game's own mode 2, see sheet_own_mode */
    }
    MEM8(SPLIT + 0x800 + 0x2BC) = 2;
    float a = R(0, 6.28f), x = R(-1500, 1500), y = R(-1500, 1500);
    splitter = SPLIT;
    MEM32(SPLIT + 4) = 1; MEMF(SPLIT + 8) = x; MEMF(SPLIT + 12) = y; MEMF(SPLIT + 16) = 100; MEMF(SPLIT + 0x14) = R(100, 400);
    MEMF(SPLIT + 0x18) = cosf(a); MEMF(SPLIT + 0x1C) = sinf(a); MEMF(SPLIT + 0x24) = x * cosf(a) + y * sinf(a);
    MEMF(SPLIT + 0x28) = camera[0] * cosf(a) + camera[1] * sinf(a) - MEMF(SPLIT + 0x24);
    MEMF(SPLIT + 0x2C) = (x - camera[0]) * (x - camera[0]) + (y - camera[1]) * (y - camera[1]) + (100 - camera[2]) * (100 - camera[2]);
}
/* The black puddle of Adonis (R9), values of the phone's log: puddle under the fog, fog under X, X farther away than the puddle without
 * touching it. A ring for the engine; the far water surface at -4105 cuts it as long as it is in view. */
static int puddle_before_fog(int mode, int far_water)
{
    count = 0; memset(test_memory, 0, sizeof test_memory); sheet_mode = mode;
    camera[0] = -42429; camera[1] = -11617; camera[2] = -3921;
    unsigned x = add(-42954, -13179, -3668, 232, 1), puddle = add(-42861, -12337, -4167, 105, 1), fog = add(-42247, -12327, -4124, 1133, 1);
    MEMF(item_of(x) + 0x18) = 0.6f; MEMF(item_of(x) + 0x1C) = 0.8f; MEMF(item_of(x) + 0x20) = 0;
    MEMF(item_of(x) + 0x24) = -42954 * 0.6f - 13179 * 0.8f; MEMF(item_of(x) + 0x28) = 1;
    MEM8(SPLIT + 0x800 + 0x2BC) = 2;
    MEM32(ACTORS + puddle * 0x100 + 0xA0) = SPLIT + 0x800; /* the game's own mode 2; X and the fog are sheets of ours */
    splitter = far_water ? SPLIT : 0;
    MEM32(SPLIT + 4) = 1; MEMF(SPLIT + 8) = -42226; MEMF(SPLIT + 12) = -13385; MEMF(SPLIT + 16) = -4105; MEMF(SPLIT + 0x14) = 182;
    MEMF(SPLIT + 0x20) = 1; MEMF(SPLIT + 0x24) = -4105; MEMF(SPLIT + 0x28) = 184;
    sort();
    return place[puddle] < place[fog];
}
int main(int argc, char **argv)
{
    unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 20000, over[3] = { 0 }, below[3] = { 0 }, pairs = 0, same = 0, changed = 0, lost = 0;
    for (unsigned k = 0; k < rounds; ++k) {
        unsigned game[256], wrong_in_game = 0;
        for (unsigned mode = 0; mode < 3; ++mode) {   /* 0 the game's own order, 1 the correction, 2 plane mode for the sheets */
            unsigned wrong = 0;
            scene(k + 1); sheet_mode = (int)mode;
            if (!mode) for (unsigned i = 0; i < sheets_n; ++i) MEM32(item_of(i) + 4) = 0;
            memset(place, 0xFF, sizeof place);
            sort();
            for (unsigned i = 0; i < count; ++i) lost += place[i] >= count;
            for (unsigned s = 0; s < sheets_n; ++s) for (unsigned x = 0; x < count; ++x) {
                struct sheet_item a = { 0 }, b = { 0 };
                a.item = item_of(s); b.item = item_of(x);
                for (unsigned c = 0; c < 3; ++c) { a.c[c] = MEMF(a.item + 8 + 4 * c); b.c[c] = MEMF(b.item + 8 + 4 * c); }
                a.r = MEMF(a.item + 0x14); b.r = MEMF(b.item + 0x14);
                float h = b.c[2] - a.c[2];
                if (x == s || (x < sheets_n && x < s) || fabsf(h) <= SHEET_LEVEL || !sheet_touch(&a, &b)) continue;
                pairs += mode == 1;
                if (h > 0 && place[x] < place[s]) { ++over[mode]; ++wrong; }
                if (h < 0 && place[x] > place[s]) { ++below[mode]; ++wrong; }
            }
            if (!mode) { memcpy(game, place, sizeof game); wrong_in_game = wrong; }
            if (mode == 1 && !wrong_in_game) { ++same; changed += memcmp(game, place, sizeof game) != 0; }
        }
    }
    printf("%u scenes, %u touching pairs; too early over a sheet: game %u, planes %u, corrected %u; too late under it: game %u, planes %u, corrected %u; "
           "%u scenes already right, changed %u; lost items %u\n", rounds, pairs, over[0], over[2], over[1], below[0], below[2], below[1], same, changed, lost);
    int seen = puddle_before_fog(2, 1), black = !puddle_before_fog(2, 0), cured = puddle_before_fog(1, 1) && puddle_before_fog(1, 0);
    printf("puddle of Adonis: planes right with the far water %d, black without it %d; corrected right in both %d\n", seen, black, cured);
    int ok = seen && black && cured && pairs && over[0] && below[0] && over[2] + below[2] && !over[1] && !below[1] && same && !changed && !lost;
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
