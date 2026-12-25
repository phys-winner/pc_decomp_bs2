/* Real event_op, wait_core, void_wait, readiness/consumption and notification
 * code is included from threads.c by the Python driver. Stubs: guest machine
 * (pthread mutex instead of registers/FIFO/audio loans), handle lookup/access,
 * thread identity, logging, timer clock, BS1 diagnostics and WinAPI arguments.
 * The real pthread condition variables and wait_lock close registration races.
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { VOID_OBJ_NONE, VOID_OBJ_EVENT, VOID_OBJ_THREAD, VOID_OBJ_PROCESS,
       VOID_OBJ_TIMER, VOID_OBJ_SEMAPHORE, VOID_OBJ_MUTEX };
#include "object.inc"
enum { ERROR_INVALID_PARAMETER_ = 87, ERROR_INVALID_HANDLE_ = 6,
       ERROR_ACCESS_DENIED_ = 5, MACHINE_OBJECT_WAIT, MACHINE_SET_PULSE };
#define INFINITE_ UINT32_MAX
#define WAIT_TIMEOUT_ 258u
#define WAIT_OBJECT_0_ 0u
#define WAIT_FAILED_ UINT32_MAX
#define BS2_BS1_MATCH(a,b) 0
#define VLOG(...) ((void)0)
#define WINAPI_EXPORT(lib,name,n) static uint32_t name(void)
#define ARG(i) api_arg
static uint32_t api_arg, g_cur_func;
typedef struct { uint32_t id, start; int first_wait, depth; pthread_cond_t object_cond; } void_thread;
static __thread void_thread *t_self;
static __thread int owned;
static __thread uint32_t last_error;
static pthread_mutex_t machine = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;
static int contenders, force_contention = -1, force_yield_noop, logs;
static uint64_t yield_calls, clock_override;
static char last_log[256];
static void_object objects[16];
static uint32_t rights[16];
static uint64_t now_ns(void) {
    if (clock_override) return clock_override;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void void_log(const char *fmt, ...) {
    if (strncmp(fmt, "[machine-tune]", 14)) return;
    va_list ap; va_start(ap, fmt); vsnprintf(last_log, sizeof last_log, fmt, ap); va_end(ap);
    ++logs;
}
static void void_set_last_error(uint32_t e) { last_error = e; }
static void_thread *void_thread_self(void) { assert(t_self); return t_self; }
static uint32_t void_thread_id(void) { return void_thread_self()->id; }
static int legacy_wake(void) { return 0; }
static int wait_release_first(void) { return 0; }
/* The references are counted only: the objects of this test are static (their lifetime: tests/test_wait_lifetime.py). */
static int references;
static void_object *handle_retain(uint32_t h, int kind, uint32_t access, uint32_t *error) {
    void_object *o = h && h < 16 && objects[h].kind && (!kind || objects[h].kind == kind) ? &objects[h] : NULL;
    *error = ERROR_INVALID_HANDLE_;
    if (o && o->kind == VOID_OBJ_EVENT && (rights[h] & access) != access) { o = NULL; *error = ERROR_ACCESS_DENIED_; }
    if (o) __atomic_add_fetch(&references, 1, __ATOMIC_RELAXED);
    return o;
}
static void void_object_release(void_object *o) { assert(o); __atomic_sub_fetch(&references, 1, __ATOMIC_RELAXED); }
static void acquire(void) {
    __atomic_add_fetch(&contenders, 1, __ATOMIC_RELAXED);
    assert(!pthread_mutex_lock(&machine));
    __atomic_sub_fetch(&contenders, 1, __ATOMIC_RELAXED); owned = 1;
}
static void release(void) { assert(owned); owned = 0; assert(!pthread_mutex_unlock(&machine)); }
static void void_blocking_begin_reason(int reason) { (void)reason; release(); }
static void void_blocking_end(void) { acquire(); }
static int void_machine_is_owned(void) { return owned; }
static int machine_contended(void) {
    return force_contention >= 0 ? force_contention : __atomic_load_n(&contenders, __ATOMIC_RELAXED) > 0;
}
static int yield_reason(int reason) {
    (void)reason;
    if (!machine_contended() || force_yield_noop) return 0;
    ++yield_calls; release(); sched_yield(); acquire(); return 1;
}
static void void_fatal(const char *message) { fputs(message, stderr); abort(); }
#include "events.inc"

static uint32_t observable[256];
static int observations;
static void check(uint32_t got, uint32_t expected) {
    assert(got == expected); assert(observations < 256); observable[observations++] = got;
}
static void init_event(int h, int manual, int initial) {
    memset(&objects[h], 0, sizeof objects[h]);
    objects[h].kind = VOID_OBJ_EVENT; objects[h].manual_reset = manual;
    objects[h].signaled = initial; rights[h] = UINT32_MAX;
}
static uint32_t op(int h, int operation) {
    api_arg = (uint32_t)h;
    return operation == 1 ? SetEvent() : operation == 0 ? ResetEvent() : PulseEvent();
}
static uint32_t wait_one(int h, uint32_t timeout) {
    uint32_t handle = (uint32_t)h; return void_wait(1, &handle, 0, timeout);
}
typedef struct {
    pthread_t thread; void_thread guest; uint32_t hs[2], result, timeout;
    int count, all, ring, next, iterations;
} worker;
static void *run(void *arg) {
    worker *w = arg; t_self = &w->guest;
    cond_init_monotonic(&t_self->object_cond); acquire();
    if (w->ring) {
        for (int i = 0; i < w->iterations; ++i) {
            assert(void_wait(1, w->hs, 0, 10000) == 0);
            assert(event_op((uint32_t)w->next, 1, 1));
        }
        w->result = (uint32_t)w->iterations;
    } else w->result = void_wait(w->count, w->hs, w->all, w->timeout);
    release(); assert(!pthread_cond_destroy(&t_self->object_cond)); return NULL;
}
static void start(worker *w, int h, int count, int all) {
    memset(w, 0, sizeof *w); w->guest.id = (uint32_t)h + 10;
    w->hs[0] = (uint32_t)h; w->hs[1] = (uint32_t)h + 1;
    w->count = count; w->all = all; w->timeout = 80;
    assert(!pthread_create(&w->thread, NULL, run, w));
}
static void registered(int count) {
    uint64_t deadline = now_ns() + 2000000000ull;
    for (;;) {
        pthread_mutex_lock(&wait_lock); int n = 0;
        for (object_waiter *w = object_waiters; w; w = w->next) ++n;
        pthread_mutex_unlock(&wait_lock);
        if (n == count) return;
        assert(now_ns() < deadline); release(); sched_yield(); acquire();
    }
}
static void join(worker *w) { release(); assert(!pthread_join(w->thread, NULL)); acquire(); }
static void semantics(void) {
    for (int manual = 0; manual <= 1; ++manual) {
        init_event(1, manual, 0);
        check(op(1, 1), 1); check(wait_one(1, 0), 0);
        check(wait_one(1, 0), manual ? 0 : WAIT_TIMEOUT_);
        check(op(1, 0), 1); check(op(1, 0), 1); check(wait_one(1, 2), WAIT_TIMEOUT_);
        check(op(1, 2), 1); check(wait_one(1, 0), WAIT_TIMEOUT_);
        check(op(1, 1), 1); check(op(1, 1), 1); check(wait_one(1, 0), 0);
        check(wait_one(1, 0), manual ? 0 : WAIT_TIMEOUT_); check(op(1, 0), 1);
        for (int pulse = 0; pulse <= 1; ++pulse) {
            for (int n = 1; n <= 3; n += 2) {
                init_event(1, manual, 0); worker w[3];
                for (int i = 0; i < n; ++i) start(&w[i], 1, 1, 0);
                registered(n); check(op(1, 0), 1); /* already-clear Reset with waiters */
                check(op(1, pulse ? 2 : 1), 1);
                int successes = 0;
                for (int i = 0; i < n; ++i) {
                    join(&w[i]); assert(w[i].result == 0 || w[i].result == WAIT_TIMEOUT_);
                    successes += w[i].result == 0;
                }
                check((uint32_t)successes, manual ? (uint32_t)n : 1);
                check(wait_one(1, 0), manual && !pulse ? 0 : WAIT_TIMEOUT_);
                check(op(1, 0), 1);
            }
        }
        uint32_t hs[] = {1, 2}; init_event(1, manual, 0); init_event(2, manual, 0);
        check(op(2, 1), 1); check(void_wait(2, hs, 0, 0), 1);
        check(op(2, 0), 1); check(op(1, 1), 1);
        check(void_wait(2, hs, 1, 0), WAIT_TIMEOUT_);
        check(op(2, 1), 1); check(void_wait(2, hs, 1, 0), 0);
        check(op(1, 0), 1); check(op(2, 0), 1);
        worker w; start(&w, 1, 2, 1); registered(1);
        check(op(1, 1), 1); registered(1); check(op(2, 1), 1);
        join(&w); check(w.result, 0);
        check(op(1, 0), 1); check(op(2, 0), 1);
        start(&w, 1, 2, 0); registered(1); check(op(2, 2), 1);
        join(&w); check(w.result, 1);
        start(&w, 1, 2, 1); registered(1); check(op(1, 2), 1);
        check(op(2, 1), 1); join(&w); check(w.result, 0);
        check(op(2, 0), 1); check(void_wait(2, hs, 1, 2), WAIT_TIMEOUT_);
    }
    check(event_op(15, 1, 1), 0); check(last_error, ERROR_INVALID_HANDLE_);
    rights[1] = 0; check(op(1, 1), 0); check(last_error, ERROR_ACCESS_DENIED_);
    rights[1] = UINT32_MAX;
    /* Exercise the extracted helpers unused by the event-only cases. */
    void_wait_broadcast(); void_object_signal(&objects[1]);
    pthread_mutex_lock(&wait_lock); wake_predicate_waiters_locked(); pthread_mutex_unlock(&wait_lock);
}
static void diagnostics(int tune) {
    memset(&event_tune_stats, 0, sizeof event_tune_stats);
    yield_calls = 0; logs = 0; clock_override = 1000000000ull;
    force_contention = 1; init_event(1, 0, 0);
    assert(op(1, 1)); assert(op(1, 0)); assert(op(1, 2));
    assert(void_event_op(1, 1)); /* host-internal: never hand off */
    assert(op(1, 0)); assert(op(1, 0));
    assert(!logs); clock_override += 9999999999ull;
    assert(op(1, 0)); assert(!logs);
    ++clock_override; assert(op(1, 0));
    if (tune) {
        assert(logs == 1); assert(event_tune_stats.set == 2);
        assert(event_tune_stats.reset == 5 && event_tune_stats.pulse == 1);
        assert(event_tune_stats.skipped == 2 && !event_tune_stats.yields && !event_tune_stats.woken);
        assert(!strcmp(last_log, "[machine-tune] events set=2 reset=5 pulse=1 yield=0 skipped=2 woken=0"));
        puts(last_log);
    } else { assert(!logs && !event_tune_stats.set); assert(yield_calls == 2); }
    clock_override = 0;
    worker w; start(&w, 1, 1, 0); registered(1);
    force_yield_noop = 1; assert(op(1, 1)); force_yield_noop = 0;
    join(&w); assert(w.result == 0);
    if (tune) assert(!event_tune_stats.yields && event_tune_stats.woken == 1);
    assert(op(1, 0)); start(&w, 1, 1, 0); registered(1);
    assert(op(1, 1)); join(&w); assert(w.result == 0);
    if (tune) assert(event_tune_stats.yields == 1 && event_tune_stats.woken == 2);
    force_contention = 0; assert(op(1, 2)); /* no contention: not skipped */
    if (tune) assert(event_tune_stats.skipped == 2);
    force_contention = -1;
}
static void stress(void) {
    worker w[4];
    for (int i = 0; i < 4; ++i) init_event(i + 1, 0, i == 0);
    for (int i = 0; i < 4; ++i) {
        memset(&w[i], 0, sizeof w[i]); w[i].guest.id = (uint32_t)i + 2;
        w[i].hs[0] = (uint32_t)i + 1; w[i].next = (i + 1) % 4 + 1;
        w[i].ring = 1; w[i].iterations = 25000;
        assert(!pthread_create(&w[i].thread, NULL, run, &w[i]));
    }
    for (int i = 0; i < 4; ++i) { join(&w[i]); check(w[i].result, 25000); }
    assert(!object_waiters); check(wait_one(1, 0), 0);
    for (int i = 1; i < 4; ++i) check(wait_one(i + 1, 0), WAIT_TIMEOUT_);
}
int main(int argc, char **argv) {
    assert(argc == 2); int tune = atoi(argv[1]);
    assert(!setenv("BIOSHOCK_MACHINE_TUNE", argv[1], 1));
    assert(void_machine_tune() == tune);
    void_thread main_thread = {.id = 1}; t_self = &main_thread;
    cond_init_monotonic(&t_self->object_cond); acquire();
    semantics(); diagnostics(tune); stress(); release(); assert(!references);
    printf("PASS tune=%d: semantics, diagnostics, 4 threads/100000 ring hops (200000 event/wait ops)\n", tune);
    printf("OBSERVABLE");
    for (int i = 0; i < observations; ++i) printf(" %u", observable[i]);
    putchar('\n'); return 0;
}
