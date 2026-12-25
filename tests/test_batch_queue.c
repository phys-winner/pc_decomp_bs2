/* android/host/batch_queue.h: random jobs, helpers with random stalls, waits in any order; every batch runs exactly once, after its job's data
 * were written and before the wait for it returns.
 *
 *   clang -std=gnu11 -O1 -g -fsanitize=thread -Iandroid/host -o /tmp/bq tests/test_batch_queue.c -lpthread && /tmp/bq [jobs] [seed] [helpers] */
#include "batch_queue.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BATCHES 60u
static batch_queue q;
static struct { uint32_t key, batches; uint32_t out[MAX_BATCHES]; uint32_t runs[MAX_BATCHES]; } job[BQ_SLOTS];
static _Atomic int stop;
static uint32_t state = 1;
static uint32_t rnd(uint32_t n) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state % n; }
static __thread uint32_t noise;
static uint32_t mix(uint32_t key, uint32_t b) { uint32_t h = key * 2654435761u + b * 40503u; return h ^ h >> 15; }

static void run(uint32_t slot, uint32_t batch)
{
    noise = noise * 1103515245u + 12345u + batch;
    const uint32_t kind = noise >> 24;
    if (kind < 3) usleep(kind * 40); else if (kind < 40) for (volatile int i = 0; i < 300; ++i) { }
    if (batch >= job[slot].batches) { printf("batch %u of %u\n", batch, job[slot].batches); exit(1); }
    ++job[slot].runs[batch];                                                    /* not atomic on purpose: TSan sees two threads in one batch */
    job[slot].out[batch] = mix(job[slot].key, batch);
}
static void *helper(void *arg) { noise = (uint32_t)(uintptr_t)arg; bq_helper(&q, &stop); return NULL; }

static uint64_t batches_all, helped_all, checked;
static void complete(uint32_t ticket)
{
    const uint32_t s = ticket % BQ_SLOTS;
    for (uint32_t b = 0; b < job[s].batches; ++b)
        if (job[s].runs[b] != 1 || job[s].out[b] != mix(ticket * 7u, b)) { printf("ticket %u batch %u: %u runs, %08X\n", ticket, b, job[s].runs[b], job[s].out[b]); exit(1); }
    ++checked;
}
static void check(uint32_t ticket)
{
    uint32_t helped = 0;
    const uint32_t newest = atomic_load(&q.published);
    bq_wait(&q, ticket, &helped);
    helped_all += helped;
    if (newest - ticket >= BQ_SLOTS) return;
    complete(ticket);
}

int main(int argc, char **argv)
{
    const uint32_t jobs = argc > 1 ? (uint32_t)atoi(argv[1]) : 20000; state = argc > 2 ? (uint32_t)atoi(argv[2]) * 7919u + 1u : 1u;
    const int helpers = argc > 3 ? atoi(argv[3]) : 2;
    pthread_t t[8];
    q.run = run;
    for (int i = 0; i < helpers; ++i) pthread_create(&t[i], NULL, helper, (void *)(uintptr_t)(i * 77 + 5));
    for (uint32_t n = 0; n < jobs; ++n) {
        uint32_t ticket, helped = 0;
        const uint32_t next = atomic_load(&q.published) + 1u;
        const int left = next > BQ_SLOTS && rnd(2);                              /* bq_reserve has to wait for the slot's last job by itself */
        if (next > BQ_SLOTS && !left) check(next - BQ_SLOTS);
        const uint32_t s = bq_reserve(&q, &ticket, &helped);
        if (ticket != n + 1 || (helped && !left)) { printf("reserve %u %u\n", ticket, helped); return 1; }
        helped_all += helped;
        if (left) complete(ticket - BQ_SLOTS);
        job[s].key = ticket * 7u;
        job[s].batches = 1 + rnd(MAX_BATCHES);
        memset(job[s].runs, 0, sizeof job[s].runs); memset(job[s].out, 0, sizeof job[s].out);
        batches_all += job[s].batches;
        bq_publish(&q, ticket, job[s].batches);
        if (n / 300 & 1) continue;                                               /* nobody asks: the slots run out */
        while (!rnd(3)) check(ticket - rnd(ticket < 80 ? ticket : 80));
        if (!rnd(40)) for (uint32_t k = ticket < BQ_SLOTS ? ticket : BQ_SLOTS; k--; ) check(ticket - k);   /* the scene's end */
        if (!rnd(60)) usleep(rnd(200));                                          /* long enough for the helpers to sleep */
    }
    atomic_store(&stop, 1);
    uint32_t ticket, helped = 0;
    bq_reserve(&q, &ticket, &helped); job[ticket % BQ_SLOTS].key = 0; job[ticket % BQ_SLOTS].batches = 0; bq_publish(&q, ticket, 0);
    syscall(SYS_futex, &q.published, FUTEX_WAKE_PRIVATE, 8, NULL, NULL, 0);
    for (int i = 0; i < helpers; ++i) pthread_join(t[i], NULL);
    printf("%u jobs, %llu batches, %llu by the waiting thread, %llu checks: all once, all in time\n", jobs, (unsigned long long)batches_all, (unsigned long long)helped_all, (unsigned long long)checked);
    return 0;
}
