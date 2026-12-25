/*
 * Hints for the draws of a frame from the frame before it (BIOSHOCK_R10_AHEAD).
 *
 * A quarter of the render thread's samples sit on single load instructions that wait for memory, many of them in the work per draw: the
 * shader map's entry, the counted references, and for every texture the chain guest block, view, resource, image. A draw's objects are
 * the same as in the last frame, and so is nearly always the order of the draws. So the code that touches such memory leaves the line's
 * address in a log (r10_note), and when a draw starts, the lines that the NEXT draw needed one frame ago are fetched, all at once.
 *
 * These are hints only: nothing is read through a logged address, a prefetch of freed or unmapped memory does nothing, and a wrong guess
 * costs a few cycles. The thread that draws writes the log. A note of another thread can be lost or land beside its draw, never outside
 * the log: every index is bounded where it is used.
 */
#include "r10.h"
#include <stdlib.h>
#include <string.h>

enum { AHEAD_DRAWS = 4096, AHEAD_SEARCH = 64, AHEAD_MOST = 256 };
/* line[]: the notes of a frame in order. end[i]: where draw i was finished, so [end[i], end[i + 1]) belongs to draw i + 1: its state
 * changes and the draw itself. */
typedef struct ahead_log { uint32_t draws, key[AHEAD_DRAWS], end[AHEAD_DRAWS], line[R10_AHEAD_LINES]; } ahead_log;
static ahead_log logs[2];
static uint32_t now;                        /* the log being written; the other one is the past frame's */
static uint32_t expected;                   /* the draw of the past frame that should come next */
static uint32_t open_key;
static int mode = -1, open_draw;
static uint64_t log_frame = ~0ull;
struct r10_ahead_notes r10_ahead_notes = { logs[0].line, 0, 0, { 0 } };

/* mode 2: how much of what a draw touched was foretold */
static struct { uint64_t draws, found, lines, foretold, fetched; uint32_t frames, from, to; } seen;

/* The address bits that a line number has lost (from 2^38 on): those of this library's data, or none for guest memory. */
#ifndef R10_AHEAD_FETCH
#define R10_AHEAD_FETCH(p) __builtin_prefetch((const void *)(p), 0, 3)
#endif
static inline uint64_t high_bits(const void *p) { return (uint64_t)(uintptr_t)p & 0x00FFFFC000000000ull; }
static uint64_t host_high;

static void start_frame(uint64_t frame)
{
    if (mode < 0) {
        const char *e = getenv("BIOSHOCK_R10_AHEAD");
        mode = e && *e ? atoi(e) : 0;   /* off: on the phone the hints cost more than they saved (2026-12-23: +4.3 M instructions per picture, no fps) */
        if (mode < 0 || mode > 3) mode = 0;
        void *heap = malloc(64);
        host_high = high_bits(logs);
        R10_LOG("draw hints from the frame before: BIOSHOCK_R10_AHEAD=%d%s", mode, high_bits(heap) == host_high ? "" : "; heap and library lie too far apart, hints for host memory miss");
        free(heap);
    }
    log_frame = frame;
    if (!mode) return;
    if (mode == 2 && ++seen.frames == 1024u) {
        const double draws = (double)(seen.draws ? seen.draws : 1);
        R10_LOG("draw hints: %llu draws per frame, %.1f %% found again; %.1f new lines per draw, %.1f %% of them foretold; %.1f lines fetched per draw", (unsigned long long)(seen.draws / seen.frames),
                100.0 * (double)seen.found / draws, (double)seen.lines / draws, 100.0 * (double)seen.foretold / (double)(seen.lines ? seen.lines : 1), (double)seen.fetched / draws);
        memset(&seen, 0, sizeof seen);
    }
    now ^= 1u;
    logs[now].draws = 0;
    expected = 0; open_draw = 0;
    seen.from = seen.to = 0;
    memset(r10_ahead_notes.recent, 0, sizeof r10_ahead_notes.recent);
    r10_ahead_notes.line = logs[now].line;
    r10_ahead_notes.used = 0;
    r10_ahead_notes.room = R10_AHEAD_LINES;
}

/* A draw starts. key: what it draws with (the same draw has the same key in every frame; two draws may share one). */
void r10_ahead_step(uint64_t frame, uint32_t key)
{
    if (__builtin_expect(frame != log_frame, 0)) start_frame(frame);
    if (!mode) return;
    const ahead_log *p = &logs[now ^ 1u];
    const uint32_t n = p->draws;
    uint32_t j = expected;
    open_key = key; open_draw = 1;
    if (j >= n || p->key[j] != key) {                       /* draws have come or gone: look around for the place */
        const uint32_t last = j + AHEAD_SEARCH < n ? j + AHEAD_SEARCH : n, first = j > AHEAD_SEARCH ? j - AHEAD_SEARCH : 0;
        uint32_t k = j;
        while (k < last && p->key[k] != key) ++k;
        if (k >= last) {
            k = j;
            while (k > first && p->key[k - 1u] != key) --k;
            if (k == first) { seen.from = seen.to = 0; return; }        /* a new draw: the expected one still comes */
            --k;
        }
        j = k;
    }
    expected = j + 1u;
    const uint32_t ahead = mode == 3 ? 2u : 1u, to = j + ahead < n ? j + ahead : n - 1u, from = p->end[j];
    uint32_t count = p->end[to] - from;                     /* 0 behind the last draw; huge if another thread wrote in between */
    if (from >= R10_AHEAD_LINES || count > R10_AHEAD_LINES - from) count = 0;
    if (count > AHEAD_MOST) count = AHEAD_MOST;
    if (mode == 2) { ++seen.found; seen.fetched += count; seen.from = from; seen.to = from + count; }
    const uint64_t high = host_high;
    for (const uint32_t *line = p->line + from, *stop = line + count; line < stop; ++line) {
        const uint64_t at = (uint64_t)*line << 6;
        R10_AHEAD_FETCH(*line >> 26 == (uint32_t)(VOID_GUEST_BASE >> 32) ? at : at | high);
    }
}

/* The picture is complete: no notes until the next one's first draw. */
void r10_ahead_idle(void) { r10_ahead_notes.room = 0; }

/* The draw is recorded: what follows belongs to the next one. */
void r10_ahead_drawn(void)
{
    if (!mode || !open_draw) return;
    ahead_log *l = &logs[now];
    const uint32_t used = r10_ahead_notes.used;
    open_draw = 0;
    if (l->draws >= AHEAD_DRAWS) return;
    if (mode == 2) {
        static uint32_t told_from, told_to;                 /* the guess made at the draw before was for this one */
        const uint32_t from = l->draws ? l->end[l->draws - 1u] : 0, *past = logs[now ^ 1u].line;
        ++seen.draws; seen.lines += used - from;
        for (uint32_t i = from; i < used; ++i) for (uint32_t k = told_from; k < told_to; ++k) if (past[k] == l->line[i]) { ++seen.foretold; break; }
        told_from = seen.from; told_to = seen.to;
    }
    l->key[l->draws] = open_key;
    l->end[l->draws++] = used;
}
