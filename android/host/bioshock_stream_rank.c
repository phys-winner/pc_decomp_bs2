#include "host.h"
#include <math.h>
#include <stdlib.h>
/* The content streamer's thread (10B885A0) weighs every streamed object of the level ten times a second (10B94FD0). It does so with the machine
 * held on the core that all guest threads share: 2.0 to 3.1 % of that core in the profiles of 2026-12-23, in one piece of 2 to 5 ms, during which
 * the picture waits. Two thirds of it are two small functions and a sort, most of their time spent waiting for memory:
 *  - 10B91310  one object's weight: its radius over the squared distance to the listener (through the zone portals, when there is a table),
 *              and the two flags "wanted" / "near".
 *  - 10B94430  the loop of 10B94410: the weight times the object's factor as an integer, the largest per resource, and the list of resources.
 *  - 10B944D7  qsort of that list, largest first (10B90910).
 * They are written here with the operations and the roundings of the lifted code; the sort is the C library's own algorithm, so that equal ranks
 * keep the same order. An element whose resource does not fit into the list is left to the lifted body (it grows the array); then this goes on.
 * BIOSHOCK_STREAM_RANK: 0 lifted, 1 or absent this, 2 lifted and compared. */
enum { AHEAD_FAR = 12, AHEAD_NEAR = 6, FACTOR = 0x114821A8, PASS = 0x1183995C, THOUSAND = 0x11476000, WANTED = 0x114B9240, NEAR = 0x114B9218,
       HALF = 0x1145B368, THREE = 0x1145B36C, ONE = 0x1145AC54, FROZEN = 0x11839958, ALWAYS_NEAR = 0x1184164C };
static int rank_flag = -1;
static __thread int rank_inner;         /* mode 2: the lifted function runs inside its own native */
static struct { uint64_t compared, different; } rank_n;

static int rank_mode(void)
{
    if (rank_flag < 0) {
        const char *env = getenv("BIOSHOCK_STREAM_RANK");
        rank_flag = env && *env ? atoi(env) : 1;
        if (rank_flag < 0 || rank_flag > 2) rank_flag = 1;
        void_log("[stream-rank] BIOSHOCK_STREAM_RANK=%d", rank_flag);
    }
    return rank_flag;
}
static void rank_check(int ok, const char *what, uint32_t at)
{
    ++rank_n.compared;
    if (!ok && ++rank_n.different <= 12) void_log("[stream-rank] DIFFERENT: %s, object %08X", what, at);
    if (rank_n.compared == 4096u || !(rank_n.compared & 0x3FFFFu)) void_log("[stream-rank] compared %llu, different %llu", (unsigned long long)rank_n.compared, (unsigned long long)rank_n.different);
}

static inline float f32_at(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline double f64_at(uint32_t va) { double v; memcpy(&v, GPTR(va), 8); return v; }
static inline uint32_t bits(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }

/* 109A2DF0: every sum in double, every store in float; y*y + x*x, then z*z */
static inline float distance2(uint32_t from, uint32_t to)
{
    const float x = (float)((double)f32_at(to) - f32_at(from)), y = (float)((double)f32_at(to + 4) - f32_at(from + 4)), z = (float)((double)f32_at(to + 8) - f32_at(from + 8));
    const float xx = (float)((double)x * x), yy = (float)((double)y * y), zz = (float)((double)z * z);
    return (float)((double)yy + xx + zz);
}
/* 10924F90 with 10922C90: the root as x * (1/sqrt x) and one step of Newton */
static inline float distance(uint32_t from, uint32_t to)
{
    const float x = distance2(from, to), r = 1.0f / sqrtf(x), near = r * x * r;
    const float v = (f32_at(THREE) - near) * (r * f32_at(HALF)) * x;
    return 0.0f != x ? v : 0.0f;
}
static inline float at_least_one(float v) { return 1.0f >= v ? 1.0f : v; }

typedef struct weight { float value; uint32_t flags; } weight;
static weight weigh(uint32_t level, uint32_t o, uint32_t zone, uint32_t listener, uint32_t listener_zone)
{
    const uint32_t table = MEM32(level + 0x42D0u);
    float d;
    int32_t zones;
    if (!table || zone == listener_zone || (int32_t)zone >= (zones = (int32_t)MEM32(MEM32(level + 0xB8u) + 0x154u)) || (int32_t)listener_zone >= zones)
        d = distance2(listener, o + 0x14u);
    else {
        uint32_t there, back;
        if (MEM32(table + 0x48u) == (uint32_t)zones) {
            const uint32_t rows = MEM32(table + 0x44u);
            there = MEM32(rows + 12u * zone) + 16u * listener_zone;
            back = MEM32(rows + 12u * listener_zone) + 16u * zone;
        } else {
            const uint32_t width = MEM32(table + 0x50u), cells = MEM32(table + 0x38u);
            there = cells + 44u * (width * zone + listener_zone);
            back = cells + 44u * (width * listener_zone + zone);
        }
        if (1.0f > f32_at(there)) d = distance2(listener, o + 0x14u);
        else {
            const float a = distance(there + 4u, o + 0x14u), b = distance(back + 4u, listener);
            const float all = (float)((double)f32_at(there) + a + b);
            d = (float)((double)all * all);
        }
    }
    const float first = (float)((double)f32_at(o + 0x20u) / (double)at_least_one(d));
    weight w = { (float)((double)first * f64_at(THOUSAND)), MEM32(o + 0x10u) };
    if ((double)w.value > f64_at(WANTED)) w.flags |= 6u;
    else if (w.value > f32_at(NEAR)) w.flags = (w.flags & ~2u) | 4u;
    else w.flags &= ~6u;
    if (MEM32(ALWAYS_NEAR)) w.flags |= 4u;
    return w;
}

extern void sub_10B91310(void);
/* Entry of 10B91310(level, object, zone, listener, listener's zone), a cdecl function without a result; 1 = done. */
int void_bs2_stream_weight(void)
{
    const int mode = rank_mode();
    if (!mode || rank_inner || MEM32(FROZEN)) return 0;
    const uint32_t esp = g_esp, o = MEM32(esp + 8u);
    const weight w = weigh(MEM32(esp + 4u), o, MEM32(esp + 12u), MEM32(esp + 16u), MEM32(esp + 20u));
    if (mode == 2) {
        rank_inner = 1; sub_10B91310(); rank_inner = 0;
        rank_check(MEM32(o) == bits(w.value) && MEM32(o + 0x10u) == w.flags, "weight", o);
        return 1;                       /* registers and stack are those of the lifted body */
    }
    MEM32(o) = bits(w.value);
    MEM32(o + 0x10u) = w.flags;
    g_esp = esp + 4u;
    return 1;
}
/* Loop head 10B95250, which calls it for entry i of the cell's {zone, object}: only fetches. */
void void_bs2_stream_ahead(uint32_t cell, uint32_t i)
{
    if (rank_mode() != 1 || (int32_t)(i + AHEAD_NEAR) >= (int32_t)MEM32(cell + 0x58u)) return;
    const uint32_t o = MEM32(MEM32(cell + 0x54u) + 8u * (i + AHEAD_NEAR) + 4u);
    __builtin_prefetch(GPTR(o), 1, 3);
    __builtin_prefetch(GPTR(o + 0x20u), 0, 3);
}

static inline void ahead(uint32_t data, uint32_t i, uint32_t count)
{
    if (i + AHEAD_FAR < count) __builtin_prefetch(GPTR(MEM32(data + 4u * (i + AHEAD_FAR))), 1, 3);
    if (i + AHEAD_NEAR < count) {
        const uint32_t e = MEM32(data + 4u * (i + AHEAD_NEAR));
        __builtin_prefetch(GPTR(MEM32(e) + 0x108u), 1, 3);
        __builtin_prefetch(GPTR(MEM32(e + 4u)), 0, 3);
    }
}

/* __ftol2 (111196C6) of a float: towards zero, the low word; an integer it cannot hold is 8000000000000000h. */
static inline uint32_t low_word(float v) { return v >= -9223372036854775808.0f && v < 9223372036854775808.0f ? (uint32_t)(int64_t)v : 0; }

/* mode 2: what the lifted body has to leave behind for the element it was given */
static __thread struct { uint32_t e, resource, rank, best, owner, pass, list, used, at; } told;
static void told_check(void)
{
    if (!told.e) return;
    rank_check(MEM32(told.e + 0xCu) == told.rank && MEM32(told.resource + 0x108u) == told.best && MEM32(told.resource + 0x10Cu) == told.owner &&
               MEM32(told.resource + 0x110u) == told.pass && MEM32(told.list + 4u) == told.used &&
               (!told.at || MEM32(MEM32(told.list) + 4u * told.at - 4u) == told.resource), "rank", told.e);
    told.e = 0;
}

/* Loop head 10B94430: elements = [esp+14h], list = ebp, i = ebx, last = esp+18h (where the lifted code keeps its float). Returns the element that the
 * lifted code has to do itself, or the count. */
uint32_t void_bs2_stream_rank(uint32_t elements, uint32_t list, uint32_t i, uint32_t last)
{
    const int mode = rank_mode();
    if (!mode) return i;
    told_check();
    const uint32_t count = MEM32(elements + 4u), data = MEM32(elements), pass = MEM32(PASS);
    for (; (int32_t)i < (int32_t)count; ++i) {
        if (mode == 1) ahead(data, i, count);
        const uint32_t e = MEM32(data + 4u * i), resource = MEM32(e), weights = MEM32(e + 4u);
        const float scaled = weights ? (float)((double)f32_at(weights) * f64_at(FACTOR)) : 0.0f, product = (float)((double)f32_at(e + 8u) * scaled);
        const uint32_t rank = low_word(product), used = MEM32(list + 4u), best = MEM32(resource + 0x108u), before = MEM32(resource + 0x110u);
        const int larger = (int32_t)best < (int32_t)rank, listed = (!weights || (MEM8(weights + 0x10u) & 4u)) && before != pass;
        if (mode == 2) {
            told.e = e; told.resource = resource; told.rank = rank; told.best = larger ? rank : best; told.owner = larger ? e : MEM32(resource + 0x10Cu);
            told.pass = listed ? pass : before; told.list = list; told.used = used + (uint32_t)listed; told.at = listed ? told.used : 0;
            break;
        }
        if (listed && (int32_t)(used + 1u) > (int32_t)MEM32(list + 8u)) break;
        MEM32(last) = bits(product);
        MEM32(e + 0xCu) = rank;
        if (larger) { MEM32(resource + 0x108u) = rank; MEM32(resource + 0x10Cu) = e; }
        if (listed) {
            MEM32(resource + 0x110u) = pass;
            MEM32(list + 4u) = used + 1u;
            MEM32(MEM32(list) + 4u * used) = resource;
        }
    }
    return i;
}

/* The C library's qsort (1003CF00: median of three, up to 8 elements by selection of the largest) for {rank, resource}. The comparator 10B90910 is
 * b's rank minus a's in 32 bits: it can wrap, so it stays a subtraction. */
typedef struct ranked { uint32_t rank, resource; } ranked;
static inline int32_t behind(const ranked *a, const ranked *b) { return (int32_t)(b->rank - a->rank); }
static inline void swap_ranked(ranked *a, ranked *b) { const ranked t = *a; *a = *b; *b = t; }
static void sort_ranked(ranked *lo, ranked *hi)
{
    struct { ranked *lo, *hi; } left[40];
    int waiting = 0;
    for (;;) {
        if (hi - lo + 1 <= 8) {
            for (; hi > lo; --hi) {
                ranked *top = lo;
                for (ranked *p = lo + 1; p <= hi; ++p) if (behind(p, top) > 0) top = p;
                swap_ranked(top, hi);
            }
        } else {
            ranked *mid = lo + (hi - lo + 1) / 2, *up = lo, *down = hi;
            if (behind(lo, mid) > 0) swap_ranked(lo, mid);
            if (behind(lo, hi) > 0) swap_ranked(lo, hi);
            if (behind(mid, hi) > 0) swap_ranked(mid, hi);
            for (;;) {
                if (mid > up) do ++up; while (up < mid && behind(up, mid) <= 0);
                if (mid <= up) do ++up; while (up <= hi && behind(up, mid) <= 0);
                do --down; while (down > mid && behind(down, mid) > 0);
                if (down < up) break;
                swap_ranked(up, down);
                if (mid == down) mid = up;
            }
            ++down;
            if (mid < down) do --down; while (down > mid && behind(down, mid) == 0);
            if (mid >= down) do --down; while (down > lo && behind(down, mid) == 0);
            if (down - lo >= hi - up) {
                if (lo < down) { left[waiting].lo = lo; left[waiting++].hi = down; }
                if (up < hi) { lo = up; continue; }
            } else {
                if (up < hi) { left[waiting].lo = up; left[waiting++].hi = hi; }
                if (lo < down) { hi = down; continue; }
            }
        }
        if (!waiting) return;
        lo = left[--waiting].lo; hi = left[waiting].hi;
    }
}

/* The call of qsort(data, count, 4, 10B90910) at 10B944D7. phase 0 before it: 1 = sorted, the call is not needed. phase 1 after the lifted sort. */
int void_bs2_stream_sort(uint32_t data, uint32_t count, int phase)
{
    static __thread ranked *copy; static __thread uint32_t room, kept;
    if (rank_mode() == 0) return 0;
    if (phase) {
        int ok = 1;
        if (!kept) return 0;
        for (uint32_t i = 0; i < count; ++i) ok &= MEM32(data + 4u * i) == copy[i].resource;
        rank_check(ok, "sort", data);
        return 0;
    }
    told_check();
    kept = 0;
    if ((int32_t)count < 2) return rank_mode() == 1;
    if (count > room) {
        ranked *more = realloc(copy, (count + count / 2u) * sizeof *copy);
        if (!more) return 0;
        copy = more; room = count + count / 2u;
    }
    for (uint32_t i = 0; i < count; ++i) { const uint32_t resource = MEM32(data + 4u * i); copy[i] = (ranked){ MEM32(resource + 0x108u), resource }; }
    sort_ranked(copy, copy + count - 1);
    if (rank_mode() == 2) { kept = 1; return 0; }
    for (uint32_t i = 0; i < count; ++i) MEM32(data + 4u * i) = copy[i].resource;
    return 1;
}
