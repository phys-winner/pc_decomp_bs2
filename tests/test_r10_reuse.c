/* tests/test_r10_reuse.py: r10_reuse.h and r10_partners.h against a model of the engine, the CPU and a GPU that runs behind.
 * main() returns the number of the line that failed. */
#include "r10_reuse.h"
#include "r10_partners.h"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

/* every byte of a buffer as one flag, against the spans */
static uint8_t truth[4096];
static int spans(void)
{
    for (int round = 0; round < 300; ++round) {
        r10_spans s = { 0 };
        for (uint32_t i = 0; i < sizeof truth; ++i) truth[i] = 0;
        for (int step = 0; step < 40; ++step) {
            uint32_t lo = rnd(4000), hi = lo + 1 + rnd(96);
            int hit = 0;
            for (uint32_t i = lo; i < hi; ++i) hit |= truth[i];
            CHECK(!hit || r10_spans_hit(&s, lo, hi));        /* never misses */
            r10_spans_add(&s, lo, hi);
            for (uint32_t i = lo; i < hi; ++i) truth[i] = 1;
            CHECK(s.count <= R10_SPANS);
            for (uint32_t i = 0; i < sizeof truth; ++i) if (truth[i]) CHECK(r10_spans_hit(&s, i, i + 1));
        }
    }
    /* the engine's order: one mesh behind the other, rounded up to 128, is never a second round; the first byte again is */
    r10_spans s = { 0 };
    for (uint32_t at = 0; at < 2000000; ) {
        uint32_t size = 32 * (1 + rnd(3000));
        CHECK(!r10_spans_hit(&s, at, at + size));
        r10_spans_add(&s, at, at + size);
        CHECK(s.count == 1);
        r10_spans_add(&s, at, at + size);
        CHECK(s.count == 1);
        at = (at + size + 127) & ~127u;
    }
    CHECK(r10_spans_hit(&s, 0, 32));
    return 0;
}

/* Two buffers that change places per scene; the GPU is `lag` pictures behind. Returns the overwrites of bytes still to be read. */
static int race(int fixed, unsigned lag, unsigned scenes, uint32_t slots, unsigned *waits)
{
    struct { r10_spans written; uint64_t used[8], when[8]; uint8_t exists[8]; uint32_t slot; } b[2] = { 0 };
    int bad = 0;
    *waits = 0;
    b[0].exists[0] = b[1].exists[0] = 1;
    unsigned turn = 0;
    for (uint64_t picture = 1; picture < 200; ++picture) {
        uint64_t done = picture > lag ? picture - lag : 0;
        for (unsigned scene = 0; scene < scenes; ++scene, turn ^= 1) {
            uint32_t at = 0;
            for (int mesh = 0; mesh < 6; ++mesh) {
                uint32_t size = 32 * (1 + rnd(3000)), lo = at, hi = at + size;
                if (r10_spans_hit(&b[turn].written, lo, hi)) {
                    b[turn].written.count = 0;
                    if (b[turn].used[b[turn].slot] > done) {
                        if (!fixed) ++bad;
                        else {
                            uint32_t next = r10_slot_pick(slots, b[turn].slot, b[turn].exists, b[turn].used, done);
                            CHECK(next < slots && next != b[turn].slot);
                            if (b[turn].exists[next] && b[turn].used[next] > done) { ++*waits; if (b[turn].used[next] < picture) done = b[turn].used[next]; }
                            b[turn].exists[next] = 1; b[turn].slot = next; b[turn].used[next] = 0;
                        }
                    }
                }
                r10_spans_add(&b[turn].written, lo, hi);
                b[turn].used[b[turn].slot] = picture;
                at = (hi + 127) & ~127u;
            }
        }
    }
    return -bad;
}

static int partners_test(void)
{
    static r10_partners t;
    CHECK(!r10_partners_has(&t, 5, 77));
    r10_partners_add(&t, 5, 77);
    CHECK(r10_partners_has(&t, 5, 77) && !r10_partners_has(&t, 6, 77) && !r10_partners_has(&t, 5, 78));
    r10_partners_add(&t, 5, 77 + R10_PARTNERS);
    CHECK(r10_partners_has(&t, 5, 77 + R10_PARTNERS) && t.count == 2);
    r10_partners_add(&t, 6, 9);
    CHECK(!r10_partners_has(&t, 6, 77) && r10_partners_has(&t, 6, 9));
    for (uint64_t i = 1; i < 1000; ++i) r10_partners_add(&t, 7, i * 31);     /* full: stays searchable */
    CHECK(t.count == R10_PARTNERS / 2 && r10_partners_has(&t, 7, 31) && !r10_partners_has(&t, 7, 999 * 31));
    const uint64_t a[2] = { 1, 2 }, b[2] = { 2, 1 };
    CHECK(r10_partner_key(a, 2) != r10_partner_key(b, 2) && r10_partner_key(a, 2));
    return 0;
}

static int bank(void)
{
    r10_wait_bank off = { 0 }, b = { 0 };
    CHECK(r10_wait_left(&off, 1, 100) == 0);
    b.limit = 64;
    uint64_t now = 1000, waited = 0;
    for (uint64_t picture = 1; picture <= 100; ++picture, now += 17) {        /* a pipeline that never comes */
        uint64_t left = r10_wait_left(&b, picture, now);
        CHECK(left <= 64);
        r10_wait_spent(&b, left);
        CHECK(r10_wait_left(&b, picture, now) == 0);
        waited += left; now += left;
    }
    CHECK(waited >= 256 && waited <= 256 + (now - 1000) / 20 + 1);
    now += 100000;
    CHECK(r10_wait_left(&b, 500, now) == 64);
    return 0;
}

/* Pictures of 16 ms; `need` ms of compiling are asked for at picture `at`. Returns the ms without a new picture; *holes: shown with some. */
static unsigned hold_run(r10_hold *h, uint64_t *now, unsigned pictures, unsigned at, unsigned need, unsigned *holes)
{
    const uint64_t ms = 1000000u;
    uint64_t left = 0, frozen = 0;
    *holes = 0;
    for (unsigned i = 0; i < pictures; ++i) {
        if (i == at) left = need * ms;
        *now += 16 * ms;
        left = left > 16 * ms ? left - 16 * ms : 0;
        const int missing = left != 0;
        if (r10_hold_picture(h, *now, 1, missing)) {
            uint64_t wait = missing ? (left < h->left ? left : h->left) : 0;
            *now += wait; left -= wait; frozen += 16 * ms + wait;
        } else *holes += missing;
    }
    return (unsigned)(frozen / ms);
}

static int hold_test(void)
{
    const uint64_t ms = 1000000u;
    r10_hold off = { 0 }, h = { .play = 500 * ms, .scene = 6000 * ms };
    unsigned holes, frozen;
    uint64_t now = 5000 * ms;
    CHECK(!r10_hold_picture(&off, now, 1, 1));
    for (int i = 0; i < 100; ++i, now += 16 * ms) CHECK(!r10_hold_picture(&h, now, 0, 0));      /* loading screen */
    frozen = hold_run(&h, &now, 50, 0, 2500, &holes);                                           /* the first picture of the scene */
    CHECK(!holes && frozen >= 2480 && frozen <= 2560);
    frozen = hold_run(&h, &now, 400, 50, 200, &holes);                                          /* a new room */
    CHECK(!holes && frozen >= 180 && frozen <= 250);
    CHECK(!hold_run(&h, &now, 400, 1000, 0, &holes) && !holes);                                  /* nothing asked for: nothing held */
    frozen = hold_run(&h, &now, 1000, 10, 5000, &holes);                                        /* far too much: holes, no long freeze */
    CHECK(holes && frozen >= 280 && frozen <= 1000);
    for (int i = 0; i < 100; ++i, now += 16 * ms) CHECK(!r10_hold_picture(&h, now, 0, 0));      /* the next load */
    frozen = hold_run(&h, &now, 700, 0, 9000, &holes);
    CHECK(holes && frozen >= 5900 && frozen <= 6600);
    return 0;
}

int main(void)
{
    int r;
    unsigned waits;
    if ((r = spans()) || (r = partners_test()) || (r = bank()) || (r = hold_test())) return r;
    CHECK(race(0, 2, 1, 6, &waits) == 0);           /* the EVENT of BeginDrawingViewport: the picture before the last is done */
    CHECK(race(0, 3, 1, 6, &waits) < 0);            /* without it: overwritten while they are read */
    CHECK(race(0, 2, 2, 6, &waits) < 0);            /* two scenes a picture: also with it */
    for (unsigned lag = 1; lag <= 4; ++lag) for (unsigned scenes = 1; scenes <= 3; ++scenes) {
        CHECK(race(1, lag, scenes, 6, &waits) == 0);
        if (scenes == 1) CHECK(!waits);             /* one scene: never a wait */
    }
    return 0;
}
