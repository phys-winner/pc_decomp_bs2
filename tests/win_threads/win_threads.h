/* What android/host/threads.c needs of Linux, for a test on Windows (force-included before it; tests/test_wait_lifetime.py).
 *  - condition variables with the clock of their attribute, over a wall clock the test can move (t_wall_jump_ns): a wait on the wall clock sees
 *    the jump, a wait on the monotonic clock does not, as the kernel does it. A wake-up may reach more waiters than it must, never fewer.
 *  - futexes on WaitOnAddress
 *  - an allocator that gives every block its own pages and never gives an address out twice: the first access after the free is a fault. */
#ifndef WIN_THREADS_H
#define WIN_THREADS_H
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S
#include <windows.h>
#undef INFINITE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* WaitOnAddress and its wake-up, by name: the import library is not in every toolchain */
typedef BOOL (WINAPI *t_wait_fn)(volatile void *, void *, SIZE_T, DWORD);
typedef void (WINAPI *t_wake_fn)(void *);
extern t_wait_fn t_wait_on; extern t_wake_fn t_wake_all;
#define WaitOnAddress t_wait_on
#define WakeByAddressAll t_wake_all

static inline uint64_t t_mono_ns(void)
{
    static LARGE_INTEGER f; LARGE_INTEGER n;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (uint64_t)(n.QuadPart / f.QuadPart) * 1000000000ull + (uint64_t)(n.QuadPart % f.QuadPart) * 1000000000ull / (uint64_t)f.QuadPart;
}
extern int64_t t_wall_jump_ns;
#define T_WALL_BASE_NS 1700000000000000000ull
static inline uint64_t t_wall_ns(void) { return t_mono_ns() + T_WALL_BASE_NS + (uint64_t)__atomic_load_n(&t_wall_jump_ns, __ATOMIC_SEQ_CST); }
static inline int t_clock_gettime(int clock, struct timespec *t)
{
    uint64_t n = clock == CLOCK_REALTIME ? t_wall_ns() : t_mono_ns();
    t->tv_sec = (time_t)(n / 1000000000ull); t->tv_nsec = (long)(n % 1000000000ull);
    return 0;
}
#define clock_gettime t_clock_gettime

typedef struct { volatile LONG turn; int clock; } t_cond_t;          /* clock 0 = wall, as PTHREAD_COND_INITIALIZER */
typedef struct { int clock; } t_condattr_t;
#undef PTHREAD_COND_INITIALIZER
#define PTHREAD_COND_INITIALIZER { 0, 0 }
#define pthread_cond_t t_cond_t
#define pthread_condattr_t t_condattr_t
#define pthread_condattr_init(a) ((a)->clock = 0, 0)
#define pthread_condattr_destroy(a) ((void)(a), 0)
#define pthread_condattr_setclock(a, c) ((a)->clock = (c) == CLOCK_MONOTONIC, 0)
static inline int t_cond_init(t_cond_t *c, const t_condattr_t *a) { c->turn = 0; c->clock = a ? a->clock : 0; return 0; }
#define pthread_cond_init t_cond_init
#define pthread_cond_destroy(c) ((void)(c), 0)
static inline int t_cond_wake(t_cond_t *c) { InterlockedIncrement(&c->turn); WakeByAddressAll((void *)&c->turn); return 0; }
#define pthread_cond_signal t_cond_wake
#define pthread_cond_broadcast t_cond_wake
static inline int t_cond_wait(t_cond_t *c, pthread_mutex_t *m)
{
    LONG turn = c->turn;
    pthread_mutex_unlock(m);
    while (c->turn == turn) WaitOnAddress(&c->turn, &turn, sizeof turn, 0xFFFFFFFFu);
    pthread_mutex_lock(m);
    return 0;
}
#define pthread_cond_wait t_cond_wait
static inline int t_cond_timedwait(t_cond_t *c, pthread_mutex_t *m, const struct timespec *until)
{
    LONG turn = c->turn;
    const uint64_t end = (uint64_t)until->tv_sec > 18000000000ull ? UINT64_MAX : (uint64_t)until->tv_sec * 1000000000ull + (uint64_t)until->tv_nsec;
    int late = 0;
    pthread_mutex_unlock(m);
    while (c->turn == turn) {
        uint64_t now = c->clock ? t_mono_ns() : t_wall_ns();
        if (now >= end) { late = 1; break; }
        uint64_t ms = (end - now + 999999u) / 1000000u;
        WaitOnAddress(&c->turn, &turn, sizeof turn, ms > 3u ? 3u : (DWORD)ms);        /* short, to see a jump of the wall clock */
    }
    pthread_mutex_lock(m);
    return late ? ETIMEDOUT : 0;
}
#define pthread_cond_timedwait t_cond_timedwait

/* sleeps of less than a timer tick (15 ms) */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 2
#endif
static inline int t_nanosleep(const struct timespec *t, struct timespec *left)
{
    (void)left;
    HANDLE h = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due; due.QuadPart = -((LONGLONG)t->tv_sec * 10000000 + (t->tv_nsec + 99) / 100);
    if (!h || !SetWaitableTimer(h, &due, 0, NULL, NULL, FALSE)) Sleep((DWORD)(t->tv_sec * 1000 + t->tv_nsec / 1000000 + 1));
    else WaitForSingleObject(h, 0xFFFFFFFFu);
    if (h) CloseHandle(h);
    return 0;
}
#define nanosleep t_nanosleep

/* --- futex, ids, affinity */
#define SYS_futex 98
#define SYS_tgkill 131
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE_FLAG 128
static inline long t_syscall(long number, ...)
{
    va_list a; va_start(a, number);
    long result = 0;
    if (number == SYS_futex) {
        void *at = va_arg(a, void *); int op = va_arg(a, int) & 127;
        if (op == FUTEX_WAIT) {
            int value = va_arg(a, int); const struct timespec *t = va_arg(a, const struct timespec *);
            WaitOnAddress(at, &value, sizeof value, t ? (DWORD)(t->tv_sec * 1000 + (t->tv_nsec + 999999) / 1000000) : 0xFFFFFFFFu);
        } else WakeByAddressAll(at);
    }
    va_end(a);
    return result;
}
#define syscall t_syscall
#define gettid() ((int)GetCurrentThreadId())
typedef struct { uint64_t b[16]; } cpu_set_t;
#define CPU_SETSIZE 1024
#define CPU_ZERO(s) memset((s), 0, sizeof(cpu_set_t))
#define CPU_SET(i, s) ((void)((s)->b[(i) / 64] |= 1ull << ((i) % 64)))
#define CPU_CLR(i, s) ((void)((s)->b[(i) / 64] &= ~(1ull << ((i) % 64))))
#define CPU_ISSET(i, s) ((int)((s)->b[(i) / 64] >> ((i) % 64) & 1u))
#define CPU_EQUAL(a, c) (!memcmp((a), (c), sizeof(cpu_set_t)))
static inline int CPU_COUNT(const cpu_set_t *s) { int n = 0; for (int i = 0; i < 16; ++i) n += __builtin_popcountll(s->b[i]); return n; }
static inline int sched_getaffinity(int pid, size_t n, cpu_set_t *s) { (void)pid; (void)n; CPU_ZERO(s); s->b[0] = 15; return 0; }
static inline int sched_setaffinity(int pid, size_t n, const cpu_set_t *s) { (void)pid; (void)n; (void)s; return 0; }
#define sched_getcpu() 0
#define _SC_NPROCESSORS_CONF 1
#define _SC_NPROCESSORS_ONLN 2
#define _SC_PAGESIZE 3
#define sysconf(n) ((n) == _SC_PAGESIZE ? 4096L : 4L)
static inline int t_getattr(pthread_t t, pthread_attr_t *a) { (void)t; (void)a; return ENOSYS; }
#define pthread_getattr_np t_getattr
typedef struct { const char *dli_fname, *dli_sname; void *dli_fbase, *dli_saddr; } Dl_info;
#define dladdr(a, i) ((void)(a), (void)(i), 0)
typedef struct { int si_signo; } siginfo_t;
typedef struct { int dummy; } ucontext_t;
struct sigaction { void (*sa_sigaction)(int, siginfo_t *, void *); int sa_mask, sa_flags; };
#define SA_SIGINFO 4
#define SA_RESTART 0x10000000
#define SIGRTMIN 34
#define sigemptyset(s) (*(s) = 0)
#define sigaction(n, a, o) (-1)

/* --- blocks on their own pages */
void *t_calloc(size_t n, size_t size);
void t_free(void *p);
static inline char *t_strdup(const char *s) { size_t n = strlen(s) + 1; char *p = t_calloc(1, n); memcpy(p, s, n); return p; }
#define calloc t_calloc
#define malloc(n) t_calloc(1, (n))
#define strdup t_strdup
#define free t_free
#endif
#endif
