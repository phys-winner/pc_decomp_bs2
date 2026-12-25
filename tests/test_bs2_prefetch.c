/* host/bioshock_prefetch.c: no write, no read outside the objects, no wrong pointer followed, and the fields that stalled are fetched the intended number of entries ahead.
 *     clang --target=aarch64-linux-gnu -std=gnu11 -O1 -Iandroid/host -Iandroid/runtime -static -o /tmp/prefetch tests/test_bs2_prefetch.c
 *     qemu-aarch64 /tmp/prefetch [rounds] [seed]
 * Guest memory is read-only while the functions run. Every object ends where its page ends and the next page does not exist; all fields the loops do
 * not use hold 0xDEAD0001, an address that does not exist either. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
static void fetched(uint32_t a);
#define PREFETCH(a) fetched(a)
#include "../android/host/bioshock_prefetch.c"
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s (round %d)\n", __LINE__, #ok, round_now); exit(1); } } while (0)
enum { ARENA = 0x20000000, PAGES = 6000, N = 90 };
static int round_now;
static uint32_t seed = 1, next_page, log_at[4096];
static int log_count;
static uint8_t seen[PAGES * 4096 / 4];                      /* fetched words of the arena, this loop */
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
static void fetched(uint32_t a)
{
    CHECK(log_count < 4096);
    log_at[log_count++] = a;
    if (a >= ARENA && a < ARENA + PAGES * 4096u) seen[(a - ARENA) / 4] = 1;
}
static int was(uint32_t a) { return seen[(a - ARENA) / 4]; }
static struct { uint32_t at, pages; } mapped[PAGES]; static int mapped_count;
static uint32_t object(uint32_t size)                       /* ends at the end of its page(s) */
{
    size = (size + 15) & ~15u;
    const uint32_t pages = (size + 4095) / 4096;
    CHECK(next_page + pages + 1 < PAGES);
    const uint32_t at = ARENA + next_page * 4096u;
    next_page += pages + 1;
    mapped[mapped_count].at = at; mapped[mapped_count++].pages = pages;
    mprotect(GPTR(at), pages * 4096u, PROT_READ | PROT_WRITE);
    const uint32_t o = at + pages * 4096u - size;
    for (uint32_t i = 0; i < size; i += 4) MEM32(o + i) = 0xDEAD0001u;
    return o;
}
static void begin(void)
{
    for (int i = 0; i < mapped_count; ++i) mprotect(GPTR(mapped[i].at), mapped[i].pages * 4096u, PROT_READ);
    memset(seen, 0, sizeof seen);
    log_count = 0;
}
static void fresh(void) { madvise(GPTR(ARENA), PAGES * 4096u, MADV_DONTNEED); mprotect(GPTR(ARENA), PAGES * 4096u, PROT_NONE); next_page = 1; mapped_count = 0; }
static uint32_t array_of(const uint32_t *v, int n) { const uint32_t a = object(4u * (uint32_t)n) + (((4u * (uint32_t)n + 15) & ~15u) - 4u * (uint32_t)n); for (int i = 0; i < n; ++i) MEM32(a + 4u * (uint32_t)i) = v[i]; return a; }

static void emitters(void)
{
    for (int i = 0; i < N; ++i) {
        if (i % 30 == 0) fresh();
        uint32_t e[9]; const int n = (int)rnd(9);
        for (int j = 0; j < n; ++j) e[j] = rnd(5) ? object(0x3C) : 0;
        const uint32_t actor = object(0x4CC);
        MEM32(actor + 0x460) = (uint32_t)n;
        MEM32(actor + 0x45C) = n ? array_of(e, n) : 0xDEAD0000u;                /* an empty array has no valid address */
        begin();
        void_bs2_prefetch_emitters(actor);
        CHECK(was(actor + 0x490) && was(actor + 0x4C8));
        for (int j = 0; j < n && j < 6; ++j) if (e[j]) CHECK(was(e[j]) && was(e[j] + 0x38));
    }
}
static void visible(void)
{
    uint32_t o[N], p[N] = { 0 }; int kind[N], old[N] = { 0 };
    fresh();
    const int n = 1 + (int)rnd(N);
    for (int i = 0; i < n; ++i) {
        o[i] = object(0x414); kind[i] = (int)rnd(3); MEM8(o[i] + 0x408) = (uint8_t)kind[i];
        if (kind[i] == 2) continue;                                             /* 400 stays invalid */
        MEM32(o[i] + 0x400) = 0;
        if (rnd(5)) { p[i] = object(0x240); MEM32(o[i] + 0x400) = p[i]; old[i] = (int)rnd(2); MEM32(p[i] + 0x14) = old[i] ? 777 : 776; }
    }
    const uint32_t array = array_of(o, n);
    begin();
    for (int i = 0; i < n; ++i) {
        void_bs2_prefetch_visible(array, (uint32_t)i, (uint32_t)n);
        { const int j = i + 14; if (j < n) CHECK(was(o[j] + 0x400) && was(o[j] + 0x410)); }
        { const int j = i + 9; if (j < n && p[j]) CHECK(was(p[j] + 4)); }
        { const int j = i + 5; if (j < n && p[j]) CHECK(was(p[j] + 0x90) == !old[j]); }
    }
}
static void lights(void)
{
    uint32_t a[N], p[N] = { 0 };
    fresh();
    const int n = (int)rnd(N);
    for (int i = 0; i < n; ++i) { a[i] = object(0x410); MEM32(a[i] + 0x404) = 0; if (rnd(5)) { p[i] = object(0x104); MEM32(a[i] + 0x404) = p[i]; } }
    a[n] = 0;
    uint32_t array = array_of(a, n + 1);                                        /* the page ends behind the closing 0 */
    begin();
    for (int i = 0; i <= n; ++i) {
        void_bs2_prefetch_lights(array + 4u * (uint32_t)i);
        for (int j = i; j <= i + LIGHT_FAR && j < n; ++j) CHECK(was(a[j] + 0x404) && was(a[j] + 0xC8) && was(a[j] + 0x58) && was(a[j] + 0x88));
        for (int j = i + 1; j <= (i < 1 ? 0 : i < 3 ? i + 1 : i + LIGHT_NEAR) && j < n; ++j) if (j > 1 && p[j]) CHECK(was(p[j] + 4) && was(p[j] + 0x28) && was(p[j] + 0x98) && was(p[j] + 0x100));
    }
    fresh();
    uint32_t owner[N];
    for (int i = 0; i < n; ++i) { a[i] = object(0x104); MEM32(a[i]) = owner[i] = rnd(6) ? object(0xCC) : 0; }
    array = array_of(a, n + 1);
    begin();
    for (int i = 0; i <= n; ++i) {
        void_bs2_prefetch_light_objects(array + 4u * (uint32_t)i);
        for (int j = i; j <= i + LIGHT_FAR && j < n; ++j) CHECK(was(a[j] + 0x100) && was(a[j] + 4) && was(a[j] + 0x98));
        for (int j = i + 1; j <= (i < 1 ? 0 : i < 3 ? i + 1 : i + LIGHT_NEAR) && j < n; ++j) if (j > 1 && owner[j]) CHECK(was(owner[j] + 0xC8) && was(owner[j] + 0x58) && was(owner[j] + 0x88));
    }
}
static void lists(void)
{
    for (int what = 0; what < 7; ++what) {                                      /* 0-2 primitives, 3 lit, 4 elements, 5 10C523B0, 6 10B38650 */
        static const uint32_t next_at[7] = { 4, 4, 4, 4, 0x14, 8, 0x14 }, item_at[7] = { 0, 0, 0, 0, 0, 0, 0xC };
        uint32_t node[N], p[N], own[N] = { 0 }, part[N] = { 0 }, batch[N] = { 0 };
        fresh();
        const int n = 1 + (int)rnd(N);
        for (int i = 0; i < n; ++i) {
            node[i] = object(next_at[what] + 4);
            p[i] = what == 4 && !rnd(4) ? 0 : object(0x230);
            if (what == 0) {                /* 10C52620 follows [p + 4C] only when all of this holds; else the pointer is a wild one */
                const int flags = (int)rnd(4), kind = rnd(4) ? 8 : (int)rnd(256), owner = rnd(5) != 0;
                MEM32(p[i] + 0x90) = (flags & 1 ? 2u << rnd(2) : 0) | (flags & 2 ? 0 : 8u << rnd(2)); MEM8(p[i] + 0x60) = (uint8_t)kind; MEM32(p[i] + 0x64) = owner;
                if (flags == 3 && kind == 8 && owner) MEM32(p[i] + 0x4C) = own[i] = rnd(4) ? object(0x78) : 0;
            }
            if (what == 4) {                /* a static mesh: [p + 4C] mesh, [mesh + 88] sections, [mesh + 7C] batches; every other case leads nowhere */
                const int other = rnd(3) ? 0 : 1 + (int)rnd(3);
                MEM32(node[i] + 0xC) = other == 1; MEM32(node[i] + 0x10) = 0xDEAD0001u;
                if (p[i]) { MEM32(p[i] + 0x50) = other == 2 ? 0xFFFFFFFFu : rnd(9); MEM32(p[i] + 0x21C) = other == 3; }
                if (p[i] && !other) {
                    const uint32_t section = rnd(8), at = rnd(8), parts = object(0x20 * (section + 1));
                    own[i] = object(0x8C); batch[i] = object(0x38 * (at + 1)); part[i] = parts + 0x20 * section;
                    MEM32(p[i] + 0x4C) = own[i]; MEM32(own[i] + 0x7C) = batch[i]; MEM32(own[i] + 0x88) = parts; MEM32(node[i] + 0x10) = section; MEM32(part[i] + 0x18) = at;
                    batch[i] += 0x38 * at;
                }
            }
            MEM32(node[i] + item_at[what]) = p[i];
            if (!p[i]) continue;
            if (what == 1) MEM32(p[i] + 0x4C) = own[i] = rnd(4) ? object(0x78) : 0;
            if (what == 3) MEM32(p[i]) = own[i] = object(0x148);
        }
        for (int i = 0; i < n; ++i) MEM32(node[i] + next_at[what]) = i + 1 < n ? node[i + 1] : 0;
        begin();
        for (int i = 0; i < n; ++i) {
            if (what < 3) void_bs2_prefetch_primitives(node[i], what);
            else if (what == 3) void_bs2_prefetch_lit(node[i]);
            else if (what == 4) void_bs2_prefetch_elements(node[i]);
            else void_bs2_prefetch_drawn(node[i], next_at[what], item_at[what]);
            { const int j = i + 2; if (j < n && what < 3) CHECK(was(p[j] + 0x90) && was(p[j] + (what == 1 ? 0x4C : 0x1E8)) && (what != 2 || was(p[j] + 0xF0))); }
            { const int j = i + 1; if (j < n && what < 2 && own[j]) CHECK(was(own[j] + 0x74)); }
            { const int j = i + 2; if (j < n && what == 3) CHECK(was(p[j] + 0x210)); }
            { const int j = i + 1; if (j < n && what == 3) CHECK(was(own[j] + 0xC8)); }
            { const int j = i + 4; if (j < n && what == 4 && p[j]) CHECK(was(p[j] + 0x4C) && was(p[j] + 0x1E8)); }
            { const int j = i + 3; if (j < n && what == 4 && own[j]) CHECK(was(own[j] + 0x7C) && was(own[j] + 0x88)); }
            { const int j = i + 2; if (j < n && what == 4 && own[j]) CHECK(was(part[j] + 0x18)); }
            { const int j = i + 1; if (j < n && what == 4 && own[j]) CHECK(was(batch[j] + 0x18) && was(batch[j] + 0x34)); }
            { const int j = i + 1; if (j < n && what >= 5) CHECK(was(p[j] + 0xC0) && was(p[j] + 0x1E0)); }
        }
    }
}
int main(int argc, char **argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 200;
    if (argc > 2) seed = (uint32_t)atoi(argv[2]);
    CHECK(mmap(GPTR(ARENA), PAGES * 4096u, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != MAP_FAILED);
    CHECK(mmap(GPTR(0x11839000u), 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
    MEM32(0x11839928u) = 777;
    mprotect(GPTR(0x11839000u), 4096, PROT_READ);
    long total = 0;
    prefetch_mode = 1;
    for (round_now = 0; round_now < rounds; ++round_now) { emitters(); total += log_count; visible(); lights(); lists(); total += log_count; }
    /* switched off: not even a read */
    prefetch_mode = 0; log_count = 0;
    void_bs2_prefetch_emitters(0xDEAD0000u); void_bs2_prefetch_visible(0xDEAD0000u, 0, 100); void_bs2_prefetch_lights(0xDEAD0000u);
    void_bs2_prefetch_light_objects(0xDEAD0000u); void_bs2_prefetch_lit(0xDEAD0000u);
    void_bs2_prefetch_primitives(0xDEAD0000u, 0); void_bs2_prefetch_elements(0xDEAD0000u); void_bs2_prefetch_drawn(0xDEAD0000u, 8, 0);
    CHECK(!log_count);
    printf("%d rounds, seed %s: no write, no read outside, every checked field fetched in time (%ld prefetches seen)\n", rounds, argc > 2 ? argv[2] : "1", total);
    return 0;
}
