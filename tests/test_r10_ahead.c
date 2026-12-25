/* The hints of render10/r10_ahead.c against a simple model: random frames whose draws come, go and change places.
 * Every line fetched must be one that the model says the next draw touched in the frame before, complete and in order; the log stays inside its
 * arrays whatever a second thread writes.  Usage: test_r10_ahead seed frames mode */
#include <stdint.h>
static void fetched(uint64_t at);
#define R10_AHEAD_FETCH(p) fetched((uint64_t)(p))
#include "../android/render10/r10_ahead.c"
#include <stdio.h>
#include <pthread.h>
#include <stdarg.h>

void void_log(const char *format, ...) { va_list a; va_start(a, format); vprintf(format, a); va_end(a); printf("\n"); }

static uint64_t state;
static uint32_t rnd(uint32_t n) { state = state * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(state >> 33) % n; }
static uint32_t errors;
#define EXPECT(c, ...) do { if (!(c) && errors++ < 20) { printf("ERROR frame %u draw %u: ", frame, at_draw); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint32_t frame, at_draw;

enum { MOST = 5000, NOTES = 400 };
typedef struct mdraw { uint32_t key, n; uint64_t line[NOTES]; } mdraw;     /* line: addresses as noted, after the model's own filter */
static mdraw *frames_[2];
static uint32_t count_[2], got_n;
static uint64_t got[NOTES * 4];
static void fetched(uint64_t at) { if (got_n < NOTES * 4) got[got_n] = at; ++got_n; }

static uint64_t address(uint32_t object, uint32_t part)
{
    const uint32_t h = object * 2654435761u;
    if (h >> 31) return VOID_GUEST_BASE | ((h & 0x7FFFFFC0u) + part * 64u);                    /* guest memory */
    return 0x5A4000000000ull | ((uint64_t)0x31u << 32 | (h & 0x7FFFFFC0u)) + part * 64u;                      /* a host object */
}

static volatile int stop;
static void *other(void *arg) { (void)arg; uint32_t i = 0; while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) { r10_note((const void *)(uintptr_t)(VOID_GUEST_BASE | (++i * 64u))); __asm__ volatile("yield"); } return NULL; }

int main(int argc, char **argv)
{
    state = argc > 1 ? strtoull(argv[1], 0, 0) : 1;
    const uint32_t frames = argc > 2 ? (uint32_t)atoi(argv[2]) : 200, m = argc > 3 ? (uint32_t)atoi(argv[3]) : 1, disturbed = argc > 4;
    char v[8]; snprintf(v, sizeof v, "%u", m); setenv("BIOSHOCK_R10_AHEAD", v, 1);
    frames_[0] = calloc(MOST, sizeof(mdraw)); frames_[1] = calloc(MOST, sizeof(mdraw));
    static uint32_t list[MOST], next[MOST]; uint32_t n = 300, fresh = 1000, found = 0, total = 0, same = 0;
    for (uint32_t i = 0; i < n; ++i) list[i] = i + 1;
    r10_ahead_step(0, 0); host_high = 0x5A4000000000ull;        /* as if the library lay up there */
    if (high_bits((const void *)0xB400007A12345678ull) != 0x4000000000ull || high_bits((const void *)0xFFFFC1234567ull) != 0xFFC000000000ull) { printf("high bits\n"); ++errors; }
    pthread_t t; if (disturbed) pthread_create(&t, NULL, other, NULL);
    for (frame = 1; frame <= frames; ++frame) {
        /* the frame's draws: the last frame's with some new, some gone, some moved, now and then all different or very many */
        uint32_t k = 0; const uint32_t kind = rnd(20);
        for (uint32_t i = 0; i < n; ++i) {
            if (kind == 0 || !rnd(60)) for (uint32_t c = 1 + rnd(3); c && k < MOST; --c) next[k++] = ++fresh;
            if (kind && rnd(60) && k < MOST) next[k++] = list[i];
        }
        if (kind == 1) while (k < MOST) next[k++] = ++fresh;
        if (kind == 2) k = rnd(3);
        if (kind == 3 && k > 100) { uint32_t gone = 60 + rnd(8), at = rnd(k - gone); memmove(next + at, next + at + gone, (k - at - gone) * 4); k -= gone; }
        if (k > 1400 && kind > 1) k = 300;
        for (uint32_t c = rnd(4); c && k > 1; --c) { uint32_t a = rnd(k), b = rnd(k), x = next[a]; next[a] = next[b]; next[b] = x; }
        if (!k) next[k++] = ++fresh;
        memcpy(list, next, k * 4); n = k;
        mdraw *cur_ = frames_[frame & 1], *old = frames_[~frame & 1]; const uint32_t olds = frame > 1 ? count_[~frame & 1] : 0;
        static uint64_t recent[R10_AHEAD_RECENT]; memset(recent, 0, sizeof recent);
        uint32_t place = 0, used = 0;
        for (at_draw = 0; at_draw < n; ++at_draw) {
            mdraw *d = &cur_[at_draw < 4096 ? at_draw : 4096]; d->key = list[at_draw] % 5 ? list[at_draw] * 8u : (list[at_draw] - 1) * 8u;     /* some neighbours share a key */ d->n = 0;
            const uint32_t object = list[at_draw], notes = 5 + object % 60 + (object % 97 ? 0 : 300), before = at_draw ? notes / 2 : 0;
            for (uint32_t i = 0; i < notes; ++i) {
                if (i == before) {
                    got_n = 0;
                    r10_ahead_step(frame, d->key);
                    if (m && !disturbed) {
                        /* the model's own search: next expected, forward 64, backward 64 */
                        int64_t j = -1;
                        for (uint32_t q = place; q < olds && q < place + 64u && j < 0; ++q) if (old[q].key == d->key) j = q;
                        for (uint32_t q = place; q-- > 0 && q + 64u >= place && j < 0;) if (q < olds && old[q].key == d->key) j = q;
                        ++total;
                        uint32_t want = 0;
                        if (j >= 0) {
                            ++found; place = (uint32_t)j + 1;
                            for (uint32_t q = place; q < olds && q < place + (m == 3 ? 2u : 1u); ++q) for (uint32_t w = 0; w < old[q].n && want < 256u; ++w, ++want)
                                if (want < got_n && got[want] != old[q].line[w]) EXPECT(0, "line %u of old draw %u: %llx, noted %llx", w, q, (unsigned long long)got[want], (unsigned long long)old[q].line[w]);
                        }
                        EXPECT(got_n == want, "%u lines fetched, the model has %u", got_n, want);
                        same += want;
                    } else EXPECT(m || !got_n, "fetched although off");
                }
                const uint64_t a = address(rnd(4) || at_draw + 1 >= n ? object : object / 8, i);
                r10_note((const void *)(uintptr_t)(a + rnd(64)));
                uint64_t *r = &recent[a / 64 % R10_AHEAD_RECENT];
                /* notes in front of the first draw of a frame would belong to the frame before; the test makes none (before = 0) */
                if (used < R10_AHEAD_LINES && *r != a) { *r = a; ++used; if (d->n < NOTES) d->line[d->n++] = a; }
            }
            r10_ahead_drawn();
        }
        count_[frame & 1] = n < 4096 ? n : 4096;
        if (!disturbed) EXPECT(m ? r10_ahead_notes.used == used : !r10_ahead_notes.used, "%u notes, the model has %u", r10_ahead_notes.used, used);
        if (!disturbed && rnd(2)) {      /* the picture is complete: what comes now is not noted */
            r10_ahead_idle();
            for (uint32_t i = 0; i < 40; ++i) r10_note((const void *)(uintptr_t)(0x2000000000ull + 64ull * rnd(1u << 20)));
            EXPECT(m ? r10_ahead_notes.used == used : !r10_ahead_notes.used, "notes after the picture");
        }
        EXPECT(r10_ahead_notes.used <= R10_AHEAD_LINES && logs[0].draws <= AHEAD_DRAWS && logs[1].draws <= AHEAD_DRAWS, "outside");
        if (m == 2 && !disturbed && frame % 64 == 0) printf("frame %u: seen draws %llu found %llu lines %llu foretold %llu\n", frame, (unsigned long long)seen.draws, (unsigned long long)seen.found, (unsigned long long)seen.lines, (unsigned long long)seen.foretold);
    }
    if (disturbed) { stop = 1; pthread_join(t, NULL); }
    else if (m) {           /* ends that make no sense (another thread wrote while the logs were changed) */
        static const uint32_t ends[][2] = { { 100, 50 }, { R10_AHEAD_LINES + 5, R10_AHEAD_LINES + 9 }, { 5, R10_AHEAD_LINES + 1 }, { R10_AHEAD_LINES, R10_AHEAD_LINES }, { 7, ~0u }, { ~0u, 9 } };
        for (uint32_t i = 0; i < 6; ++i) {
            r10_ahead_step(++frame, 1); r10_ahead_drawn(); r10_ahead_step(frame, 2); r10_ahead_drawn();
            logs[now].end[0] = ends[i][0]; logs[now].end[1] = ends[i][1]; got_n = 0;
            r10_ahead_step(++frame, 1);
            EXPECT(!got_n, "%u lines fetched for impossible ends %u", got_n, i);
        }
    }
    printf("mode %u: %u of %u draws found again, %u lines fetched as the model says, errors %u\n", m, found, total, same, errors);
    return errors != 0;
}
