/* The mouse in BioShock 2's menus (android/host/bioshock_mouse_bs2.h) against a movie that multiplies counts with a gain nobody tells us,
 * takes the records some presents late, and gives its axis handler the rest of the way for ours. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bioshock_mouse_bs2.h"

static int clampi(int v, int hi) { return v < 0 ? 0 : v > hi ? hi : v; }

typedef struct { int raw, axis; uint64_t due; uint32_t seq; } record;

/* One record of the ring reaches the movie: what input.c does at the axis handler. */
static void take(mouse_steer *m, void_tap_sample *s, record r, float real)
{
    int *at = r.axis ? &s->y : &s->x, limit = r.axis ? s->height : s->width;
    float move = (float)r.raw * real;                       /* the picture's y grows downwards, the axis upwards */
    if (r.axis) move = -move;
    if (m->seq[r.axis] == r.seq) { move = mouse_steer_rest(m, r.axis, *at); m->seq[r.axis] = 0; }
    *at = clampi(*at + (int)(r.axis ? -move : move), limit);
}

int main(void)
{
    static const float real_gains[] = {.36f, 1, 2.77f, 3.6f, 10, 27.7f, 36}, told[] = {1, 3.6f, -1, 0, NAN};
    int checks = 0, worst = 0;
    for (unsigned g = 0; g < sizeof real_gains / sizeof *real_gains; ++g)
        for (unsigned t = 0; t < sizeof told / sizeof *told; ++t)
            for (int lag = 0; lag < 6; ++lag)               /* presents between a record and the movie's new point */
                for (int moves = 1; moves < 40; moves += 13) {
                    void_tap_sample s; memset(&s, 0, sizeof s);
                    s.movie = 5; s.width = 2085; s.height = 948; s.x = 1042; s.y = 474; s.gain[0] = s.gain[1] = told[t];
                    record ring[64]; int count = 0, x = 0, y = 0, there = 0, frames = 0;
                    uint32_t seq = 0;
                    mouse_steer m; memset(&m, 0, sizeof m);
                    for (uint64_t f = 1; f < 200 && !there; ++f, ++frames) {
                        if ((int)f <= moves) { x = 1042 - (int)f * 26; y = 474 + (int)f * 11; mouse_steer_to(&m, 7, x, y, f * 16666667); }
                        int kept = 0;
                        for (int i = 0; i < count; ++i) if (ring[i].due <= f) take(&m, &s, ring[i], real_gains[g]); else ring[kept++] = ring[i];
                        count = kept;
                        int raw[2], unread = m.seq[0] || m.seq[1];
                        there = mouse_steer_step(&m, &s, unread, f, f * 16666667, raw) && (int)f >= moves;
                        assert(!unread || (!raw[0] && !raw[1]));
                        for (int axis = 0; axis < 2; ++axis) if (raw[axis]) {
                            assert(count < 64);
                            ring[count++] = (record){raw[axis], axis, f + 1 + (uint64_t)lag, ++seq};
                            m.seq[axis] = seq;
                        }
                    }
                    assert(there && abs(s.x - x) <= 1 && abs(s.y - y) <= 1);
                    if (frames - moves > worst) worst = frames - moves;
                    /* What is left in the ring after the end does not move the cursor. */
                    int end_x = s.x, end_y = s.y;
                    for (int i = 0; i < count; ++i) take(&m, &s, ring[i], real_gains[g]);
                    assert(s.x == end_x && s.y == end_y);
                    ++checks;
                }
    /* A movie without a cursor: the click is let go after 300 ms, nothing is sent then. */
    void_tap_sample s; memset(&s, 0, sizeof s); s.width = 100; s.height = 100; s.gain[0] = s.gain[1] = 1;
    mouse_steer m; memset(&m, 0, sizeof m); int raw[2];
    assert(mouse_steer_step(&m, &s, 0, 1, 1, raw) == 1);
    mouse_steer_to(&m, 1, 50, 50, 0);
    assert(mouse_steer_step(&m, &s, 0, 1, 1, raw) == 0 && raw[0] == 50 && raw[1] == 50);
    assert(mouse_steer_step(&m, &s, 0, 2, 2, raw) == 0 && !raw[0] && !raw[1]);
    assert(mouse_steer_step(&m, NULL, 0, 3, 3, raw) == 0 && !raw[0] && m.active);
    assert(mouse_steer_step(&m, &s, 1, 9, 9, raw) == 0 && !raw[0] && !raw[1]);
    assert(mouse_steer_step(&m, &s, 0, 9, MOUSE_STEER_NS + 1, raw) == 1 && !raw[0] && !m.active);
    assert(mouse_steer_rest(&m, 0, 10) == 0);
    /* A point outside the picture ends at its edge; a large gain still sends a count. */
    s.x = s.y = 100; mouse_steer_to(&m, 1, 500, 500, 0);
    assert(mouse_steer_rest(&m, 0, 40) == 60 && mouse_steer_rest(&m, 1, 40) == -60);
    assert(mouse_steer_step(&m, &s, 0, 1, 1, raw) == 1);
    s.gain[0] = 100; mouse_steer_to(&m, 1, 90, 100, 0);
    assert(mouse_steer_step(&m, &s, 0, 1, 1, raw) == 0 && raw[0] == -1 && !raw[1]);
    printf("ok mouse steer: %d runs, at most %d presents behind the mouse\n", checks + 9, worst);
    return 0;
}
