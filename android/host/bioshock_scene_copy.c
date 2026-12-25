#include "host.h"
#include <stdlib.h>
/* Copies of the scene colour for refracting materials (glass, wet surfaces, water jets, heat). Before every such object the
 * engine copies the scene (sub_10CDC890) and passes the object's rectangle on the screen (probably for the consoles); the
 * PC renderer ignores it and copies the whole picture. One view can have more than 20 of these objects, most of them small.
 * Give the rectangle, a little larger, to render10 (r10_area_copy_box in r10_present.c).
 * OFF by default: with the rectangles the neon sign behind the waterfall of the 15:36 save disappears and a dotted line shows at
 * the edge of the other waterfall (falls.png), so something reads the copy outside the rectangle. BIOSHOCK_SCENE_COPY=<n> (QA) =
 * rectangle + n/64 of the picture width on every side, 0 = whole copies. */
static _Thread_local int32_t copy_rect[4];
static _Thread_local int copy_rect_set;
static int copy_margin = -1, copy_log, copy_find, copy_near;
/* QA (BIOSHOCK_SCENE_COPY=300 + margin): learn the rectangles of a still picture for 3 s, then let only one of them at a time copy
 * its rectangle, 2 s each; the log says which. 500 + margin = the other way round, only one whole copy. Shows which object breaks the picture. */
static int find_turn(uint32_t rect)
{
    static int32_t known[64][4];
    static int count, shown = -1;
    static uint64_t start;
    uint64_t now = void_perf_now_ns() / 1000000u;
    if (!start || now - start > 200000u) { start = now; count = 0; shown = -1; }
    int hit = -1;
    for (int i = 0; i < count && hit < 0; ++i) {
        int same = 1;
        for (uint32_t k = 0; k < 4; ++k) if (abs(known[i][k] - (int32_t)MEM32(rect + 4 * k)) > 3) same = 0;
        if (same) hit = i;
    }
    if (now - start < 3000u) {
        if (hit < 0 && count < 64) { for (uint32_t k = 0; k < 4; ++k) known[count][k] = (int32_t)MEM32(rect + 4 * k); ++count; }
        return 0;
    }
    int turn = (int)((now - start - 3000u) / 2000u);
    if (turn > count) turn = count;
    if (turn != shown) {
        shown = turn;
        if (turn < count) void_log("[scene-copy] only %d of %d: %d %d %d %d", turn, count, known[turn][0], known[turn][1], known[turn][2], known[turn][3]);
        else void_log("[scene-copy] find done");
    }
    if (copy_find == 2) return hit != turn; /* the other way round: one whole copy, all others rectangles */
    return turn < count && hit == turn;
}
/* rect: guest int[4] left, top, right, bottom in scene pixels, 0 = no rectangle; box: the same as float[6] {left, top, near,
 * right, bottom, far} in 0..1 before the clamp. */
void void_bs2_scene_copy_rect(uint32_t rect, uint32_t box)
{
    if (copy_margin < 0) {
        const char *v = getenv("BIOSHOCK_SCENE_COPY");
        copy_margin = v && atoi(v) > 0 ? atoi(v) : 0;
        copy_near = copy_margin >= 600;                /* 600 + n: rectangles, but whole copies for objects next to the camera */
        copy_find = copy_near ? 0 : copy_margin >= 500 ? 2 : copy_margin >= 300;
        copy_log = copy_margin >= 100 && !copy_find && !copy_near;   /* 100 + n: also log the boxes now and then */
        copy_margin %= 100;
        void_log("[scene-copy] %d (0 = whole picture)", copy_margin);
    }
    copy_rect_set = copy_margin > 0 && rect;
    static unsigned count;
    if (copy_log && rect && box && count++ % 4000 < 50) {
        const float *f = (const float *)ADDR(box);
        void_log("[scene-copy] box %.3f %.3f %.5f | %.3f %.3f %.5f -> %d %d %d %d", f[0], f[1], f[2], f[3], f[4], f[5],
                 (int)MEM32(rect), (int)MEM32(rect + 4), (int)MEM32(rect + 8), (int)MEM32(rect + 12));
    }
    /* A corner of the object at or behind the camera (depth 0): the rectangle is wrong, take the whole picture. */
    if (copy_rect_set && box) {
        const float *f = (const float *)ADDR(box);
        if (!(f[2] > 0.001f && f[5] > 0.001f && f[2] < 1.0f && f[5] < 1.0f)) copy_rect_set = 0;
        /* An object next to the camera (the waterfalls of D7: near depth 0.961 and 0.977, all others >= 0.9909) refracts far
         * outside its rectangle and would show what an older copy left there. */
        else if (copy_near && (f[2] < f[5] ? f[2] : f[5]) < 0.985f) copy_rect_set = 0;
    }
    if (copy_rect_set && copy_find && !find_turn(rect)) copy_rect_set = 0;
    if (copy_rect_set) for (uint32_t i = 0; i < 4; ++i) copy_rect[i] = (int32_t)MEM32(rect + 4 * i);
}
int void_bs2_scene_copy_box(uint32_t width, uint32_t height, uint32_t out[6])
{
    if (!copy_rect_set) return 0;
    int32_t w = (int32_t)width, h = (int32_t)height, margin = w * copy_margin / 64; /* the refraction reads a little outside the object */
    int32_t l = copy_rect[0] - margin, t = copy_rect[1] - margin, r = copy_rect[2] + margin, b = copy_rect[3] + margin;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > w) r = w;
    if (b > h) b = h;
    if (l >= r || t >= b || (r - l == w && b - t == h)) return 0;
    out[0] = (uint32_t)l; out[1] = (uint32_t)t; out[2] = 0; out[3] = (uint32_t)r; out[4] = (uint32_t)b; out[5] = 1;
    return 1;
}
