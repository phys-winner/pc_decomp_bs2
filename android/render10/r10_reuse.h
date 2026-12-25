/* Which bytes of a NO_OVERWRITE buffer the draws of its present round may read, and the storage for the next round.
 *
 * The engine fills its dynamic vertex buffers from byte 0 upwards with Map(NO_OVERWRITE) only, never DISCARD: the moving meshes in two
 * sets of 2 MiB buffers that change places at the end of a scene (10CC8540, 10CC83A0), the DrawPrimitiveUP data in 8 MiB rings
 * (112A6C50). What kept it from writing over a picture that the GPU still draws was the EVENT it waits for in BeginDrawingViewport
 * (112ACEB0), and BIOSHOCK_R10_EVENT_WAIT=0 answers that at once. So the backend looks itself: a write into bytes of the present
 * round begins a new one, in other storage when the GPU is not done with the old. No GL here: tests/test_r10_reuse.c. */
#ifndef R10_REUSE_H
#define R10_REUSE_H
#include <stdint.h>

#define R10_SPANS 8u
#define R10_SPAN_GAP 128u           /* 10CC5E60 rounds each mesh up to 128 bytes: nothing begins in the bytes between */

typedef struct r10_spans { uint32_t count, lo[R10_SPANS], hi[R10_SPANS]; } r10_spans;

static inline int r10_spans_hit(const r10_spans *s, uint32_t lo, uint32_t hi)
{
    for (uint32_t i = 0; i < s->count; ++i) if (lo < s->hi[i] && s->lo[i] < hi) return 1;
    return 0;
}

/* Never forgets a byte. Without a free place two neighbours become one, with the bytes between them. */
static inline void r10_spans_add(r10_spans *s, uint32_t lo, uint32_t hi)
{
    if (lo >= hi) return;
    for (uint32_t i = 0; i < s->count; ++i) if (lo >= s->lo[i] && hi <= s->hi[i]) return;
    for (uint32_t i = 0; i < s->count; ) {      /* take in what touches it */
        if ((uint64_t)lo < (uint64_t)s->hi[i] + R10_SPAN_GAP && (uint64_t)s->lo[i] < (uint64_t)hi + R10_SPAN_GAP) {
            if (s->lo[i] < lo) lo = s->lo[i];
            if (s->hi[i] > hi) hi = s->hi[i];
            --s->count;
            s->lo[i] = s->lo[s->count]; s->hi[i] = s->hi[s->count];
            i = 0;
        } else ++i;
    }
    if (s->count == R10_SPANS) {
        uint32_t best = 0, distance = UINT32_MAX;
        for (uint32_t i = 0; i < s->count; ++i) {
            const uint32_t d = lo >= s->hi[i] ? lo - s->hi[i] : s->lo[i] - hi;
            if (d < distance) { distance = d; best = i; }
        }
        if (s->lo[best] < lo) lo = s->lo[best];
        if (s->hi[best] > hi) hi = s->hi[best];
        --s->count;
        s->lo[best] = s->lo[s->count]; s->hi[best] = s->hi[s->count];
        r10_spans_add(s, lo, hi);               /* it may touch others now; there is a free place */
        return;
    }
    s->lo[s->count] = lo; s->hi[s->count++] = hi;
}

/* The storage of the next round. used[i]: the last picture whose draws read slot i (0 none); every picture up to `done` is finished.
 * A finished slot, else one that does not exist yet, else the one the GPU leaves first: the caller waits when used[] > done. */
static inline uint32_t r10_slot_pick(uint32_t slots, uint32_t current, const uint8_t *exists, const uint64_t *used, uint64_t done)
{
    uint32_t fresh = slots, oldest = slots;
    for (uint32_t i = 0; i < slots; ++i) {
        if (i == current) continue;
        if (!exists[i]) { if (fresh == slots) fresh = i; continue; }
        if (used[i] <= done) return i;
        if (oldest == slots || used[i] < used[oldest]) oldest = i;
    }
    return fresh < slots ? fresh : oldest;
}
#endif
