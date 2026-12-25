/* gameswf's glyph packer, pack_rectangle 10DA49A0: where does a glyph of w x h go in the 512 x 512 font atlas? The original asks 10DA2EE0 for
 * every candidate point ({x, y} at 119B8854, count 119B8858) whether {x, x+w, y, y+h} leaves the atlas or cuts one of the covered rectangles
 * ({x0, x1, y0, y1} at 119B8848, count 119B884C). The caller tries every glyph that is left whenever one does not fit: 439,000 searches, 82
 * million rectangles and 6.2 billion rounds for the 1,782 glyphs of one start, 78 % of the seconds before the first menu picture.
 *
 * Only the search is native: the number of the first point that fits, or of the last point when none does. The seam at 10DA49A7 puts it into
 * ebx, the loop counter, where the original has 0. The lifted code goes on from there: it asks 10DA2EE0 for that point itself, slides the
 * rectangle to the left, keeps both lists, or leaves at its own exit. So its registers, flags and stack are those of the original's last round.
 *
 * run[y][x] is the number of free cells from x to the right in row y. A rectangle is free when it lies in the atlas and run >= w in each of its
 * rows. wide[h - 1][i] is the smallest run over h rows from point i on, 0 when they leave the atlas; it is made for one height after the other,
 * as far as a search needs it, and holds until a list changes. The lists change only in 10DA4730 (a new atlas), 10DA4840 and 10DA4910 (a glyph
 * was placed) and 10DA53F0 (end of a movie's fonts); each placement comes after a search, so the covered list only grows by the end of it
 * between two searches, or starts again from nothing, and the search of the empty atlas sees that.
 *
 * BIOSHOCK_ATLAS_PACKER 0 original, 1 native (default), 2 compare: 10DA2EE0 is asked for every point as in the original, differences are logged,
 * and the original search does the work (the start then takes two times the original's search). */
#include "host.h"
#define EDGE 512
#define COVERED 0x119B8848u
#define POINTS 0x119B8854u
#define LIST_LIMIT 65536
extern void sub_10DA2EE0(void);

static int packer_mode = -1;
static int32_t (*covered)[4], (*points)[2];      /* the lists the tables are made from */
static int covered_n, covered_room, points_n = -1, points_room, heights, usable;
static uint16_t (*run)[EDGE], *wide, *lowest;    /* wide: EDGE rows of points_room */
static uint64_t searches, first_ns, own_way, total, total_own_way, differences;     /* of this movie's fonts; since the start */

int void_bs2_atlas_packer_mode(void)
{
    if (packer_mode < 0) {
        const char *env = getenv("BIOSHOCK_ATLAS_PACKER");
        packer_mode = env && *env >= '0' && *env <= '2' && !env[1] ? *env - '0' : 1;
        void_log("[atlas] glyph packer mode %d (0 original, 1 native, 2 compare)", packer_mode);
    }
    return packer_mode;
}

static void *room(void *old, size_t bytes)
{
    void *p = realloc(old, bytes);
    if (!p) void_fatal("no memory for the glyph packer");
    return p;
}

/* The tables for the lists of now. 0: something the tables cannot say (a rectangle without area, anything outside the atlas). */
static int lists_taken(const int32_t (*c)[4], int cn, const int32_t (*p)[2], int pn)
{
    if (!run) run = room(NULL, EDGE * sizeof *run), covered_n = -1;
    if (cn < covered_n || covered_n < 0 || memcmp(c, covered, (size_t)covered_n * sizeof *c)) {      /* another atlas */
        for (int y = 0; y < EDGE; ++y) for (int x = 0; x < EDGE; ++x) run[y][x] = (uint16_t)(EDGE - x);
        covered_n = 0;
    }
    if (cn > covered_room) covered = room(covered, (size_t)(covered_room = cn + 256) * sizeof *covered);
    points_n = -1;                                                 /* nothing holds until the end of this function */
    for (; covered_n < cn; ++covered_n) {
        const int32_t *r = c[covered_n], x0 = r[0], x1 = r[1], y0 = r[2], y1 = r[3];
        if (x0 < 0 || x1 <= x0 || x1 > EDGE || y0 < 0 || y1 <= y0 || y1 > EDGE) return 0;
        memcpy(covered[covered_n], r, sizeof *covered);
        for (int y = y0; y < y1; ++y) {
            uint16_t *row = run[y];
            for (int x = x0; x < x1; ++x) row[x] = 0;
            for (int x = 0; x < x0; ++x) { const uint16_t to = (uint16_t)(x0 - x); if (row[x] > to) row[x] = to; }
        }
    }
    if (pn > points_room) {
        points_room = pn + 256;
        points = room(points, (size_t)points_room * sizeof *points);
        lowest = room(lowest, (size_t)points_room * sizeof *lowest);
        free(wide);
        wide = room(NULL, (size_t)points_room * EDGE * sizeof *wide);
    }
    for (int i = 0; i < pn; ++i) {
        if (p[i][0] < 0 || p[i][0] > EDGE || p[i][1] < 0 || p[i][1] > EDGE) return 0;
        points[i][0] = p[i][0]; points[i][1] = p[i][1];
        lowest[i] = EDGE;
    }
    points_n = pn;
    heights = 0;
    return 1;
}

static int first_fit(int w, int h)
{
    const int n = points_n;
    for (; heights < h; ++heights) {
        uint16_t *row = wide + (size_t)heights * (size_t)points_room;
        for (int i = 0; i < n; ++i) {
            const int x = points[i][0], y = points[i][1];
            const uint16_t here = x < EDGE && y < EDGE - heights ? run[y + heights][x] : 0;
            row[i] = lowest[i] = here < lowest[i] ? here : lowest[i];
        }
    }
    const uint16_t *row = wide + (size_t)(h - 1) * (size_t)points_room, want = (uint16_t)w;
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        uint16_t any = 0;
        for (int k = 0; k < 16; ++k) any |= (uint16_t)(row[i + k] >= want);
        if (any) break;
    }
    while (i < n && row[i] < want) ++i;
    return i;
}

/* The first point of the original's order, by the original's own test. The rectangle and the call go below the caller's stack. */
static int first_fit_original(int w, int h)
{
    void_regs saved;
    void_regs_save(&saved);
    const int n = (int32_t)MEM32(POINTS + 4u);
    int i = 0;
    for (; i < n; ++i) {
        const uint32_t p = MEM32(POINTS) + 8u * (uint32_t)i, x = MEM32(p), y = MEM32(p + 4u), rect = saved.esp - 0x40u;
        MEM32(rect) = x; MEM32(rect + 4u) = x + (uint32_t)w; MEM32(rect + 8u) = y; MEM32(rect + 12u) = y + (uint32_t)h;
        g_esp = rect;
        PUSH32(g_esp, rect);
        PUSH32(g_esp, 0x10DA49E0u);
        sub_10DA2EE0();
        if (g_eax & 0xFFu) break;
    }
    void_regs_load(&saved);
    return i;
}

/* 10DA49A7, with the machine: the start value of the original's search loop. */
uint32_t void_bs2_atlas_start(uint32_t width, uint32_t height)
{
    const int mode = void_bs2_atlas_packer_mode();
    if (!searches++) first_ns = void_perf_now_ns();
    if (!mode) return 0;
    const int w = (int32_t)width, h = (int32_t)height, cn = (int32_t)MEM32(COVERED + 4u), pn = (int32_t)MEM32(POINTS + 4u);
    if (pn <= 0) return 0;
    if (w < 1 || h < 1 || w > LIST_LIMIT || h > LIST_LIMIT || cn < 0 || cn > LIST_LIMIT || pn > LIST_LIMIT) return ++own_way, 0;
    const int32_t (*c)[4] = (const int32_t (*)[4])GPTR(MEM32(COVERED)), (*p)[2] = (const int32_t (*)[2])GPTR(MEM32(POINTS));
    if (cn != covered_n || pn != points_n || memcmp(p, points, (size_t)pn * sizeof *p) || (cn && memcmp(c[cn - 1], covered[cn - 1], sizeof *c)))
        usable = lists_taken(c, cn, p, pn);
    if (!usable) return ++own_way, 0;
    const int fit = w > EDGE || h > EDGE ? pn : first_fit(w, h);
    if (mode == 1) return (uint32_t)(fit < pn ? fit : pn - 1);
    const int original = first_fit_original(w, h);
    if (original != fit && differences++ < 32)
        void_log("[atlas] DIFFERENT: %d x %d, %d covered, %d points: point %d, the original takes %d", w, h, cn, pn, fit, original);
    return 0;
}

/* 10DA54D5, with the machine: the fonts of a movie are done. The tables go, the log gets a line. */
void void_bs2_atlas_done(void)
{
    if (!searches) return;
    total += searches;
    total_own_way += own_way;
    if (searches >= 1000 || packer_mode == 2 || own_way)
        void_log("[atlas] mode %d: %llu searches in %.1f ms (fonts of one movie); since the start %llu, left to the original %llu, different %llu", packer_mode,
                 (unsigned long long)searches, (double)(void_perf_now_ns() - first_ns) / 1e6, (unsigned long long)total,
                 (unsigned long long)total_own_way, (unsigned long long)differences);
    searches = own_way = 0;
    free(run); free(covered); free(points); free(wide); free(lowest);
    run = NULL; covered = NULL; points = NULL; wide = NULL; lowest = NULL;
    covered_n = covered_room = points_room = heights = usable = 0;
    points_n = -1;
}
