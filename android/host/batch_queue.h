/*
 * A queue of jobs that are cut into batches: helper threads and the thread that needs a job's result take batches from the same counter, so
 * that thread never waits for a helper that has not started, only for batches that are being computed.
 *
 * One consumer: bq_reserve, bq_publish and bq_wait are called by one thread at a time (here: under the guest machine lock). Helpers only run
 * bq_helper. No locks; a sleeping helper waits on the futex word `published`.
 *
 * A job is named by its ticket (1, 2, 3 ...); ticket t uses slot t % BQ_SLOTS. Claiming is one compare-and-swap on a word that holds ticket,
 * number of batches and next batch, so a helper with an old view can never take a batch of the job that reuses the slot, and the job's own
 * data do not change while one of its batches is open.
 */
#ifndef BATCH_QUEUE_H
#define BATCH_QUEUE_H
#include <stdatomic.h>
#include <stdint.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/futex.h>

#define BQ_SLOTS 64u
#define BQ_SPIN_NS 50000u                        /* a helper looks for the next job this long before it sleeps */

typedef struct {
    _Alignas(64) _Atomic uint64_t open;          /* ticket << 32 | batches << 16 | next batch */
    _Alignas(64) _Atomic uint32_t done;          /* finished batches */
    uint32_t batches;                            /* consumer only */
} bq_slot;

typedef struct {
    bq_slot slot[BQ_SLOTS];
    void (*run)(uint32_t slot, uint32_t batch);
    _Alignas(64) _Atomic uint32_t published;     /* newest ticket; the futex word */
    _Atomic uint32_t sleeping;
} batch_queue;

static inline void bq_relax(void)
{
#if defined __aarch64__
    __asm__ volatile("isb");
#elif defined __x86_64__
    __builtin_ia32_pause();
#endif
}

static inline uint64_t bq_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }

/* Computes batches of a job until none is left to take; returns how many. */
static inline uint32_t bq_work(batch_queue *q, uint32_t ticket)
{
    bq_slot *s = &q->slot[ticket % BQ_SLOTS];
    uint32_t count = 0;
    uint64_t v = atomic_load_explicit(&s->open, memory_order_acquire);
    while ((uint32_t)(v >> 32) == ticket && (uint16_t)v < (uint16_t)(v >> 16)) {
        if (!atomic_compare_exchange_weak_explicit(&s->open, &v, v + 1u, memory_order_acquire, memory_order_acquire)) continue;
        q->run(ticket % BQ_SLOTS, (uint16_t)v);
        atomic_fetch_add_explicit(&s->done, 1u, memory_order_release);
        ++count;
        v = atomic_load_explicit(&s->open, memory_order_acquire);
    }
    return count;
}

/* Consumer: the job is finished when this returns. *helped: batches this thread computed; the result: rounds spent waiting for a helper. */
static inline uint32_t bq_wait(batch_queue *q, uint32_t ticket, uint32_t *helped)
{
    const uint32_t newest = atomic_load_explicit(&q->published, memory_order_relaxed);
    if (newest - ticket >= BQ_SLOTS) return 0;                                  /* its slot was reused: it was finished before that */
    bq_slot *s = &q->slot[ticket % BQ_SLOTS];
    *helped += bq_work(q, ticket);
    uint32_t rounds = 0;
    while (atomic_load_explicit(&s->done, memory_order_acquire) != s->batches) {
        if (++rounds > 400u) sched_yield(); else bq_relax();
    }
    return rounds;
}

/* Consumer: the slot of the next job, free to be filled (the job that used it is finished). */
static inline uint32_t bq_reserve(batch_queue *q, uint32_t *ticket, uint32_t *helped)
{
    const uint32_t next = atomic_load_explicit(&q->published, memory_order_relaxed) + 1u;
    if (next > BQ_SLOTS) bq_wait(q, next - BQ_SLOTS, helped);
    *ticket = next;
    return next % BQ_SLOTS;
}

/* Consumer: hands the filled job to the helpers. */
static inline void bq_publish(batch_queue *q, uint32_t ticket, uint32_t batches)
{
    bq_slot *s = &q->slot[ticket % BQ_SLOTS];
    s->batches = batches;
    atomic_store_explicit(&s->done, 0u, memory_order_relaxed);
    atomic_store_explicit(&s->open, (uint64_t)ticket << 32 | (uint64_t)batches << 16, memory_order_release);
    atomic_store_explicit(&q->published, ticket, memory_order_seq_cst);
    if (atomic_load_explicit(&q->sleeping, memory_order_seq_cst)) syscall(SYS_futex, &q->published, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

/* A helper thread's loop; returns when *stop is set (tests) and the queue was published once more. */
static inline void bq_helper(batch_queue *q, const _Atomic int *stop)
{
    uint32_t seen = 0;
    for (;;) {
        uint32_t end = atomic_load_explicit(&q->published, memory_order_acquire);
        if (stop && atomic_load_explicit(stop, memory_order_acquire)) return;
        if (seen == end) {
            const uint64_t until = bq_now() + BQ_SPIN_NS;
            do {
                for (int i = 0; i < 32; ++i) bq_relax();
                end = atomic_load_explicit(&q->published, memory_order_acquire);
            } while (seen == end && bq_now() < until);
            if (seen == end) {
                atomic_fetch_add_explicit(&q->sleeping, 1u, memory_order_seq_cst);
                syscall(SYS_futex, &q->published, FUTEX_WAIT_PRIVATE, end, NULL, NULL, 0);
                atomic_fetch_sub_explicit(&q->sleeping, 1u, memory_order_seq_cst);
                continue;
            }
        }
        if (end - seen > BQ_SLOTS) seen = end - BQ_SLOTS;
        while (seen != end) bq_work(q, ++seen);
    }
}
#endif
