/* Waits of android/host/threads.c (compiled in unchanged) while other guest threads close the handles, and while the wall clock jumps.
 * Every object has its own pages and goes with them: a read after the free is a fault (exit 99), on Linux the sanitizers report it.
 * Usage: test_wait_lifetime case seed rounds. Cases: close many setclose race stress exit clock. Runner: tests/test_wait_lifetime.py */
#ifndef _WIN32
#define mlock libc_mlock      /* threads.c has an mlock of its own */
#include <sys/mman.h>
#undef mlock
#endif
#ifndef THREADS_C
#define THREADS_C "../android/host/threads.c"
#endif
#include THREADS_C
#include <stdio.h>
#undef calloc
#undef malloc
#undef free
#undef strdup

/* ---- blocks */
static int64_t live, made;
#ifdef _WIN32
#define SLOTS 4000000u
static char *pool; static uint32_t next_slot, blocks_freed;       /* 64 KiB of address space a block, never used again */
int64_t t_wall_jump_ns;
t_wait_fn t_wait_on; t_wake_fn t_wake_all;
void *t_calloc(size_t n, size_t size)
{
    size = (n * size + 15u) & ~(size_t)15u;
    uint32_t slot = __atomic_fetch_add(&next_slot, (uint32_t)((size + 0x1FFFFu) >> 16), __ATOMIC_SEQ_CST);
    if (slot + 64u > SLOTS) { fprintf(stderr, "no slots\n"); exit(4); }
    size_t bytes = (size + 4095u) & ~(size_t)4095u;
    char *page = VirtualAlloc(pool + ((size_t)slot << 16), bytes, MEM_COMMIT, PAGE_READWRITE);
    if (!page) { fprintf(stderr, "no memory\n"); exit(4); }
    __atomic_add_fetch(&live, 1, __ATOMIC_SEQ_CST); __atomic_add_fetch(&made, 1, __ATOMIC_SEQ_CST);
    return page + bytes - size;                                    /* up to the end: a read behind it is a fault too */
}
void t_free(void *p)
{
    if (!p) return;
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(p, &m, sizeof m) || m.State != MEM_COMMIT) { fprintf(stderr, "FAULT: freed twice\n"); fflush(stderr); _exit(98); }
    VirtualFree(m.BaseAddress, m.RegionSize, MEM_DECOMMIT);
    __atomic_sub_fetch(&live, 1, __ATOMIC_SEQ_CST); __atomic_add_fetch(&blocks_freed, 1, __ATOMIC_SEQ_CST);
}
static int is_freed(const void *p) { MEMORY_BASIC_INFORMATION m; return VirtualQuery(p, &m, sizeof m) && m.State != MEM_COMMIT; }
static LONG WINAPI fault(EXCEPTION_POINTERS *e)
{
    const char *at = (const char *)e->ExceptionRecord->ExceptionInformation[1];
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "FAULT: guest thread %u %s %s\n", t_self ? t_self->id : 0, e->ExceptionRecord->ExceptionInformation[0] ? "writes" : "reads",
            at >= pool && at < pool + ((size_t)SLOTS << 16) ? "an object after its free" : "a wild address");
    fflush(stderr);
    _exit(at >= pool && at < pool + ((size_t)SLOTS << 16) ? 99 : 97);
}
static void platform_init(void)
{
    HMODULE base = GetModuleHandleA("kernelbase.dll");
    t_wait_on = (t_wait_fn)(void *)GetProcAddress(base, "WaitOnAddress");
    t_wake_all = (t_wake_fn)(void *)GetProcAddress(base, "WakeByAddressAll");
    UINT (WINAPI *period)(UINT) = (void *)GetProcAddress(LoadLibraryA("winmm.dll"), "timeBeginPeriod");
    if (!t_wait_on || !t_wake_all || !period) { fprintf(stderr, "no WaitOnAddress\n"); exit(4); }
    period(1);
    pool = VirtualAlloc(NULL, (size_t)SLOTS << 16, MEM_RESERVE, PAGE_NOACCESS);
    if (!pool || !VirtualAlloc((void *)VOID_GUEST_BASE, 1u << 28, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no address space\n"); exit(4); }
    AddVectoredExceptionHandler(1, fault);
}
#else
static int64_t t_wall_jump_ns;
static int is_freed(const void *p) { (void)p; return 1; }          /* the sanitizer looks */
static void platform_init(void)
{
    if (mmap((void *)VOID_GUEST_BASE, 1u << 28, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0) == MAP_FAILED) exit(4);
}
#endif

/* ---- the rest of the host */
#include "test_wait_lifetime_host.h"
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); fflush(stderr); _exit(1); } } while (0)
static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static uint32_t call(void (*entry)(void), int n, ...)
{
    uint32_t a[8], esp = g_esp; va_list v;
    va_start(v, n); for (int i = 0; i < n; ++i) a[i] = va_arg(v, uint32_t); va_end(v);
    while (n) PUSH32(g_esp, a[--n]);
    PUSH32(g_esp, 0xC0DEu);
    entry();
    CHECK(g_esp == esp, "stack %08X after a call, was %08X", g_esp, esp);
    return g_eax;
}
#define event(manual, set) call(CreateEventA_entry, 4, 0u, (uint32_t)(manual), (uint32_t)(set), 0u)
#define set(h) call(SetEvent_entry, 1, (uint32_t)(h))
#define pulse(h) call(PulseEvent_entry, 1, (uint32_t)(h))
#define close_(h) call(CloseHandle_entry, 1, (uint32_t)(h))
#define nap(ms) call(Sleep_entry, 1, (uint32_t)(ms))
#define wait1(h, ms) call(WaitForSingleObject_entry, 2, (uint32_t)(h), (uint32_t)(ms))
static uint32_t dup_(uint32_t h) { g_esp -= 16; uint32_t at = g_esp; CHECK(call(DuplicateHandle_entry, 7, ~0u, h, ~0u, at, 0u, 0u, 2u), "dup"); h = MEM32(at); g_esp += 16; return h; }
static uint32_t waitn(int n, const uint32_t *hs, int all, uint32_t ms)
{
    uint32_t esp = g_esp; g_esp -= 256; uint32_t at = g_esp;
    for (int i = 0; i < n; ++i) MEM32(at + 4u * i) = hs[i];
    uint32_t r = call(WaitForMultipleObjects_entry, 4, (uint32_t)n, at, (uint32_t)all, ms);
    g_esp = esp; return r;
}
static uint32_t timer(int manual) { return call(CreateWaitableTimerA_entry, 3, 0u, (uint32_t)manual, 0u); }
static void timer_in(uint32_t h, uint32_t ms)
{
    g_esp -= 16; uint32_t at = g_esp; int64_t due = -(int64_t)ms * 10000; memcpy(GPTR(at), &due, 8);
    CHECK(call(SetWaitableTimer_entry, 6, h, at, 0u, 0u, 0u, 0u), "timer"); g_esp += 16;
}
typedef uint32_t (*guest_fn)(uint32_t);
static guest_fn fns[64]; static uint32_t fn_count;
static void guest_entry(void)                                      /* every lifted function of the test: fn index in the high half */
{
    uint32_t p = MEM32(g_esp + 4u), r = fns[g_cur_func & 63u](p);
    g_eax = r; g_esp += 8;
}
recomp_func_t void_resolve(uint32_t va) { g_cur_func = va; return guest_entry; }
static uint32_t thread(guest_fn f, uint32_t p)
{
    uint32_t i = 0; while (i < fn_count && fns[i] != f) ++i;
    if (i == fn_count) fns[fn_count++] = f;
    uint32_t h = call(CreateThread_entry, 6, 0u, 0u, 0x5000u + i, p, 0u, 0u);
    CHECK(h, "no thread"); return h;
}
static uint32_t result_of(uint32_t t) { g_esp -= 16; uint32_t at = g_esp; call(GetExitCodeThread_entry, 2, t, at); uint32_t r = MEM32(at); g_esp += 16; return r; }
static uint32_t join(uint32_t t) { CHECK(wait1(t, 20000) == 0, "a thread does not end"); uint32_t r = result_of(t); close_(t); return r; }

static void_object *object_of(uint32_t h) { return void_handle_get(h, VOID_OBJ_NONE); }
static uint32_t missed;
static int ended(uint32_t t) { return t && object_of(t)->signaled; }
/* until n threads sleep on o; o itself is not read. 0: thread t has already ended, its wait was over before this one looked */
static int waiting(const void_object *o, int n, uint32_t t)
{
    for (int k = 0; k < 20000; ++k) {
        int seen = 0;
        pthread_mutex_lock(&wait_lock);
        for (object_waiter *w = object_waiters; w; w = w->next) for (int i = 0; i < w->count; ++i) if (w->objects[i] == o) { ++seen; break; }
        pthread_mutex_unlock(&wait_lock);
        if (seen >= n) return 1;
        if (ended(t)) { ++missed; return 0; }
        nap(1);
    }
    int parked = 0; for (object_waiter *w = object_waiters; w; w = w->next) ++parked;
    CHECK(0, "%d threads do not wait (%d wait for something, thread %08X, tickets %llu / %llu)", n, parked, t,
          (unsigned long long)ticket_next, (unsigned long long)ticket_serving);
    return 0;
}
static int refs_of(void_object *o) { pthread_mutex_lock(&handle_lock); int n = o->refs; pthread_mutex_unlock(&handle_lock); return n; }

/* ---- close: the handle goes while one thread waits, for every kind of object, every way to wait and every way out */
enum { EV_AUTO, EV_MANUAL, SEM, MUTEX, TIMER, THREAD, KINDS };
enum { ONE, ANY, ALL, MSGWAIT, WAYS };
enum { TIMEOUT, SIGNAL, PULSE, ENDS };
static struct { uint32_t h, other; int way; uint32_t ms; } job;
static int no_message(void *a) { (void)a; return 0; }
static uint32_t close_waiter(uint32_t p)
{
    (void)p; uint32_t two[2] = { job.other, job.h };
    switch (job.way) {
    case ONE: return wait1(job.h, job.ms);
    case ANY: return waitn(2, two, 0, job.ms);
    case ALL: return waitn(2, two, 1, job.ms);
    default: return void_wait_extra_cond(2, two, job.ms, no_message, NULL);
    }
}
static uint32_t thread_gate;
static uint32_t gated(uint32_t p) { wait1(thread_gate, 20000); return p; }
static uint32_t make(int kind)
{
    switch (kind) {
    case EV_AUTO: return event(0, 0);
    case EV_MANUAL: return event(1, 0);
    case SEM: return call(CreateSemaphoreA_entry, 4, 0u, 0u, 5u, 0u);
    case MUTEX: return call(CreateMutexA_entry, 3, 0u, 1u, 0u);
    case TIMER: return timer(0);
    default: thread_gate = event(1, 0); return thread(gated, 7);
    }
}
static void fire(int kind, uint32_t h)
{
    if (kind <= EV_MANUAL) set(h);
    else if (kind == SEM) call(ReleaseSemaphore_entry, 3, h, 1u, 0u);
    else if (kind == MUTEX) call(ReleaseMutex_entry, 1, h);
    else if (kind == TIMER) timer_in(h, 3);
    else set(thread_gate);
}
static uint32_t case_close(uint32_t rounds)
{
    uint32_t n = 0;
    for (uint32_t r = 0; r < rounds; ++r)
        for (int kind = 0; kind < KINDS; ++kind) for (int way = 0; way < WAYS; ++way) for (int end = 0; end < ENDS; ++end) {
            if (end == PULSE && kind > EV_MANUAL) continue;
            job.h = make(kind); job.other = event(1, way == ALL); job.way = way; job.ms = end == TIMEOUT ? 40u : 15000u;
            if (t_verbose) fprintf(stderr, "kind %d way %d end %d %.1f ms\n", kind, way, end, now_ns() / 1e6);
            void_object *o = object_of(job.h), *other = object_of(job.other);
            uint32_t second = end == TIMEOUT ? 0 : dup_(job.h), t = thread(close_waiter, 0);
            if (!waiting(o, 1, end == TIMEOUT ? t : 0)) { CHECK(join(t) == 258u && missed < 50u, "missed"); close_(job.h); close_(job.other); if (kind == THREAD) { set(thread_gate); close_(thread_gate); } --end; continue; }
            CHECK(close_(job.h) == 1, "close"); if (way != ALL || end == TIMEOUT) CHECK(close_(job.other) == 1, "close");
            CHECK(call(CloseHandle_entry, 1, job.h) == 0 && t_self->last_error == ERROR_INVALID_HANDLE_, "a closed handle still works");
            if (end == SIGNAL) fire(kind, second); else if (end == PULSE) pulse(second);
            if (second) close_(second);                              /* the last handle, before the waiter can run */
            if (kind == THREAD && end == TIMEOUT) { wait1(t, 20000); set(thread_gate); }
            uint32_t got = join(t), want = end == TIMEOUT ? 258u : way == ONE || way == ALL ? 0u : 1u;
            CHECK(got == want, "kind %d way %d end %d: result %u, expected %u", kind, way, end, got, want);
            if (way == ALL && end != TIMEOUT) close_(job.other);
            for (int k = 0; k < 2000 && !(is_freed(o) && is_freed(other)); ++k) nap(1);
            CHECK(is_freed(o) && is_freed(other), "kind %d way %d end %d: an object stays", kind, way, end);
            if (kind == THREAD) close_(thread_gate);
            ++n;
        }
    if (missed) printf("%u waits were over too early for the test and repeated; ", missed);
    return n;
}

/* ---- many: threads on one event; SetEvent, then CloseHandle in the same turn */
enum { MANY = 24 };
static uint32_t shared;
static uint32_t many_waiter(uint32_t p) { (void)p; return wait1(shared, 15000); }
static uint32_t case_many(uint32_t rounds)
{
    uint32_t n = 0;
    for (uint32_t r = 0; r < rounds; ++r) {
        uint32_t t[MANY]; int manual = r & 1;
        shared = event(manual, 0); void_object *o = object_of(shared); uint32_t second = dup_(shared);
        for (int i = 0; i < MANY; ++i) t[i] = thread(many_waiter, 0);
        waiting(o, MANY, 0);
        close_(shared);
        if (manual) set(second); else for (int i = 0; i < MANY; ++i) { set(second); for (int k = 0; k < 20000 && o->signaled; ++k) nap(0); }
        close_(second);
        for (int i = 0; i < MANY; ++i) CHECK(join(t[i]) == 0, "waiter %d", i);
        CHECK(is_freed(o), "the event stays");
        n += MANY;
    }
    return n;
}

/* ---- setclose: the pattern of a finished request: the worker sets the event, the owner wakes and closes it, while others still look at it */
static uint32_t sc_h; static uint32_t sc_seen;
static uint32_t sc_waiter(uint32_t p) { uint32_t r = wait1(sc_h, p); __atomic_add_fetch(&sc_seen, 1, __ATOMIC_SEQ_CST); return r; }
static uint32_t case_setclose(uint32_t rounds)
{
    for (uint32_t r = 0; r < rounds; ++r) {
        uint32_t t[4]; sc_h = event(1, 0); void_object *o = object_of(sc_h);
        for (int i = 0; i < 4; ++i) t[i] = thread(sc_waiter, i & 1 ? 15000u : 0xFFFFFFFFu);
        waiting(o, 4, 0);
        set(sc_h); close_(sc_h);
        for (int i = 0; i < 4; ++i) CHECK(join(t[i]) == 0, "a waiter lost the event");
        CHECK(is_freed(o), "the event stays");
    }
    return sc_seen;
}

/* ---- race: signals against timeouts of the same length; nothing is lost, nothing counted twice */
static uint32_t race_h, race_sem, race_stop, race_got, race_sem_got, race_late;
static uint32_t race_auto_waiter(uint32_t p)
{
    uint32_t s = p;
    while (!race_stop) { uint32_t r = wait1(race_h, rnd(&s) % 4u); if (r == 0) ++race_got; else { CHECK(r == 258u, "result %u", r); ++race_late; } }
    return 0;
}
static uint32_t race_sem_waiter(uint32_t p)
{
    uint32_t s = p, two[2] = { race_sem, 0 }; two[1] = event(1, 0);
    while (!race_stop) {
        uint32_t r = waitn(2, two, 0, rnd(&s) % 4u);
        if (r == 0) ++race_sem_got; else { CHECK(r == 258u, "result %u", r); ++race_late; }
    }
    close_(two[1]);
    return 0;
}
static uint32_t case_race(uint32_t rounds, uint32_t seed)
{
    uint32_t s = seed * 99u, t[8], sets = 0, posts = 0;
    race_h = event(0, 0); race_sem = call(CreateSemaphoreA_entry, 4, 0u, 0u, 1000000u, 0u);
    for (int i = 0; i < 8; ++i) t[i] = thread(i & 1 ? race_sem_waiter : race_auto_waiter, seed * 1000u + (uint32_t)i);
    void_object *e = object_of(race_h), *sem = object_of(race_sem);
    for (uint32_t r = 0; r < rounds; ++r) {
        if (!e->signaled) { set(race_h); ++sets; }                  /* with the machine: only a wait that ends off the machine can take it */
        uint32_t k = rnd(&s) % 3u; if (k) { call(ReleaseSemaphore_entry, 3, race_sem, k, 0u); posts += k; }
        nap(rnd(&s) % 3u);
    }
    nap(30); race_stop = 1;
    for (int i = 0; i < 8; ++i) join(t[i]);
    CHECK(race_got + (uint32_t)e->signaled == sets, "%u sets, %u waits, %d left", sets, race_got, e->signaled);
    CHECK(race_sem_got + (uint32_t)sem->count == posts, "%u posts, %u waits, %d left", posts, race_sem_got, sem->count);
    close_(race_h); close_(race_sem);
    printf("%u sets, %u posts, %u timeouts; ", sets, posts, race_late);
    return race_got + race_sem_got;
}

/* ---- exit: a thread ends, by return and by ExitThread, while others wait for it and the handles are gone */
static uint32_t short_life(uint32_t p) { if (p & 2u) nap(p % 3u); if (p & 1u) call(ExitThread_entry, 1, p); return p; }
static uint32_t exit_t; static uint32_t exit_waiter(uint32_t p) { (void)p; return wait1(exit_t, 15000); }
static uint32_t case_exit(uint32_t rounds)
{
    for (uint32_t r = 0; r < rounds; ++r) {
        uint32_t w[3]; thread_gate = event(1, 0); exit_t = thread(gated, 5);
        void_object *o = object_of(exit_t);
        for (int i = 0; i < 3; ++i) w[i] = thread(exit_waiter, 0);
        waiting(o, 3, 0);
        if (r & 1u) { close_(exit_t); set(thread_gate); } else { set(thread_gate); close_(exit_t); }
        for (int i = 0; i < 3; ++i) CHECK(join(w[i]) == 0, "a waiter of the thread");
        for (int k = 0; k < 2000 && !is_freed(o); ++k) nap(1);
        CHECK(is_freed(o), "the thread's object stays");
        close_(thread_gate); thread_gate = 0;
        uint32_t t = thread(short_life, r | 1u); CHECK(join(t) == (r | 1u), "exit code");
    }
    return rounds * 3u;
}

/* ---- stress: random work on shared handles, closed at any moment; two host threads set events without the machine */
enum { WORKERS = 8, SLOT_N = 12 };
static uint32_t slot[SLOT_N], stress_stop, stress_rounds, waits_done, closes_done, sets_host;
static uint32_t stress_worker(uint32_t p)
{
    uint32_t s = p;
    for (uint32_t r = 0; r < stress_rounds; ++r) {
        uint32_t i = rnd(&s) % SLOT_N, h = slot[i];
        switch (rnd(&s) % 12u) {
        case 0: case 1: {
            uint32_t k = rnd(&s) % 5u, n = make(k == 3u ? MUTEX : (int)k);     /* no threads here */
            if (k == TIMER) timer_in(n, rnd(&s) % 4u);
            uint32_t old = slot[i]; slot[i] = n; if (old) { close_(old); ++closes_done; }
            break; }
        case 2: if (h) { slot[i] = 0; close_(h); ++closes_done; } break;
        case 3: if (h) { uint32_t d = rnd(&s) & 1u ? h : 0; if (d && object_of(d)) { d = dup_(d); nap(rnd(&s) % 2u); set(d); close_(d); } } break;
        case 4: if (h) { if (rnd(&s) & 1u) set(h); else pulse(h); } break;
        case 5: if (h) { call(ReleaseSemaphore_entry, 3, h, 1u, 0u); call(ReleaseMutex_entry, 1, h); call(ResetEvent_entry, 1, h); } break;
        case 6: nap(rnd(&s) % 2u); break;
        default: {
            uint32_t hs[4]; int n = 0; uint32_t want = 1u + rnd(&s) % 4u;
            for (uint32_t k = 0; k < SLOT_N && (uint32_t)n < want; ++k) { uint32_t x = slot[(i + k) % SLOT_N]; if (x) hs[n++] = x; }
            if (!n) break;
            uint32_t ms = rnd(&s) % 4u, r1 = rnd(&s) % 4u ? waitn(n, hs, (int)(rnd(&s) % 4u == 0), ms) : void_wait_extra_cond(n, hs, ms, no_message, NULL);
            CHECK(r1 == 258u || r1 < (uint32_t)n, "result %08X of %d", r1, n);
            ++waits_done;
            for (int k = 0; k < n; ++k) if (r1 == (uint32_t)k) call(ReleaseMutex_entry, 1, hs[k]);
            break; }
        }
    }
    return 0;
}
static void *host_setter(void *a)
{
    uint32_t s = (uint32_t)(uintptr_t)a;
    while (!__atomic_load_n(&stress_stop, __ATOMIC_ACQUIRE)) {
        uint32_t h = __atomic_load_n(&slot[rnd(&s) % SLOT_N], __ATOMIC_RELAXED);
        if (h) { void_event_op(h, (int)(rnd(&s) % 3u)); __atomic_add_fetch(&sets_host, 1, __ATOMIC_RELAXED); }
        if (!(rnd(&s) & 7u)) sched_yield();
    }
    return NULL;
}
static uint32_t case_stress(uint32_t rounds, uint32_t seed)
{
    int64_t before = live; uint32_t t[WORKERS]; pthread_t host[2]; stress_rounds = rounds;
    for (int i = 0; i < 2; ++i) pthread_create(&host[i], NULL, host_setter, (void *)(uintptr_t)(seed * 31u + (uint32_t)i));
    for (int i = 0; i < WORKERS; ++i) t[i] = thread(stress_worker, seed * 1000u + (uint32_t)i);
    for (int i = 0; i < WORKERS; ++i) join(t[i]);
    __atomic_store_n(&stress_stop, 1, __ATOMIC_RELEASE);
    void_blocking_begin(); for (int i = 0; i < 2; ++i) pthread_join(host[i], NULL); void_blocking_end();
    for (int i = 0; i < SLOT_N; ++i) if (slot[i]) close_(slot[i]);
#ifdef _WIN32
    /* the thread records (void_thread) stay by design: one block a thread, two host threads included */
    for (int k = 0; k < 2000 && live - before > WORKERS + 4; ++k) nap(1);
    printf("%lld blocks made, %lld left of %d threads; ", (long long)made, (long long)(live - before), WORKERS + 2);
    CHECK(live - before <= WORKERS + 4, "objects stay");
#endif
    printf("%u closes, %u host events; ", closes_done, sets_host);
    return waits_done;
}

/* ---- clock: the wall clock jumps in the middle of a wait */
static double ms_since(uint64_t t) { return (now_ns() - t) / 1e6; }
static int64_t jump_by; static uint64_t jump_limit;
static void *jumper(void *a) { (void)a; struct timespec d = { 0, 15000000 }; nanosleep(&d, NULL); __atomic_store_n(&t_wall_jump_ns, jump_by, __ATOMIC_SEQ_CST); return NULL; }
static const char *clock_what; static int clock_bad;
static void *watchdog(void *a) { (void)a; struct timespec d = { 4, 0 }; nanosleep(&d, NULL); fprintf(stderr, "HANG in %s\n", clock_what); fflush(stderr); _exit(96); return NULL; }
static void clock_result(uint64_t start, double want, double slack)
{
    double t = ms_since(start);
    int bad = t < want - 1.0 || t > want + slack;
    printf("\n    %-34s jump %+5.0f s: %7.1f ms, expected %5.0f%s", clock_what, (double)jump_by / 1e9, t, want, bad ? "  WRONG" : "");
    fflush(stdout); clock_bad |= bad;
}
#include "test_wait_lifetime_clock.h"

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : ""; uint32_t seed = argc > 2 ? (uint32_t)atoi(argv[2]) : 1, rounds = argc > 3 ? (uint32_t)atoi(argv[3]) : 1, n = 0;
    t_verbose = getenv("WAIT_TEST_VERBOSE") != NULL;
    platform_init(); host_init(); void_machine_enter();
    if (!strcmp(name, "close")) n = case_close(rounds);
    else if (!strcmp(name, "many")) n = case_many(rounds);
    else if (!strcmp(name, "setclose")) n = case_setclose(rounds);
    else if (!strcmp(name, "race")) n = case_race(rounds, seed);
    else if (!strcmp(name, "stress")) n = case_stress(rounds, seed);
    else if (!strcmp(name, "exit")) n = case_exit(rounds);
    else if (!strcmp(name, "clock")) n = case_clock(rounds);
    else return 2;
    CHECK(!object_waiters, "a waiter stays on the list");
    void_machine_leave();
    printf("%s: %u waits\n", name, n); fflush(stdout);
    _exit(clock_bad ? 1 : 0);
}
