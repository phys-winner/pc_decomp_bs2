/* Guest threads, the machine lock, handles and Win32 synchronization.
 *
 * One host pthread per guest thread. Only the thread holding the machine runs
 * lifted code or touches the global register file; a host call that blocks
 * releases the machine around the wait (void_blocking_begin/end), and lifted
 * loops hand it over periodically (recomp_yield_hook), as native32 did on
 * Windows. The lock is a FIFO ticket lock so a yield really passes the
 * machine to a waiting thread instead of re-acquiring it immediately. */
#define _GNU_SOURCE
#include "core_fight.h"
#include "host.h"
#include <dlfcn.h>
#include <errno.h>
#include <linux/futex.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/ucontext.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define TLS_SLOTS 1088
#define STATIC_TLS_MODULES 64
#define GUEST_STACK_DEFAULT (1u << 20)
#define HOST_STACK_SIZE (32u << 20)

struct void_thread {
    void_regs regs;
    int depth;
    uint32_t id;
    pid_t native_tid;
    uint32_t tib, peb;
    uint32_t stack_lo, stack_hi;
    uint32_t last_error;
    uint32_t tls[TLS_SLOTS];
    uint32_t static_tls;
    void_object *object;
    uint32_t start, param;
    uint32_t exit_code;
    uint32_t affinity_mask, virtual_cpu;
    int suspended;
    int guest_owned;                 /* created by CreateThread */
    int first_wait;
    int parked_reason; uint64_t parked_at;   /* since when the thread is away from the machine, 0 = it is not */
    int acquiring;                           /* its wait is over, it stands in the queue for the machine */
    uint32_t trace_index;
    uint32_t trace[256];
    jmp_buf exit_jb;
    int exit_armed;
    pthread_t pt;
    struct void_thread *next_thread;   /* every guest thread, for TLS slot resets */
    /* Private wake-ups: a machine release, an object signal or a critical-section
     * release wakes only the thread it concerns (see wake_policy below). */
    pthread_cond_t machine_cond, object_cond, cs_cond_self;
};

static struct void_thread *all_threads;
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t cpu_model_once = PTHREAD_ONCE_INIT;
static uint32_t guest_cpu_count, guest_system_mask, guest_process_mask;

static void cpu_model_init(void)
{
    long count = sysconf(_SC_NPROCESSORS_CONF);
    if (count < 1) count = 1;
    if (count > 32) count = 32;
    guest_cpu_count = (uint32_t)count;
    guest_system_mask = (uint32_t)((1ull << count) - 1);
    guest_process_mask = guest_system_mask;
}

/* Guest virtual CPU eligibility is separate from pin_guest_thread's Android
 * strong-core placement. Virtual CPUs are multiplexed by the machine lock. */
uint32_t void_guest_cpu_count(void) { pthread_once(&cpu_model_once, cpu_model_init); return guest_cpu_count; }
uint32_t void_guest_cpu_system_mask(void) { pthread_once(&cpu_model_once, cpu_model_init); return guest_system_mask; }

static void select_virtual_cpu(void_thread *thread)
{
    if (!(thread->affinity_mask & (1u << thread->virtual_cpu)))
        thread->virtual_cpu = (uint32_t)__builtin_ctz(thread->affinity_mask);
}

static __thread void_thread *t_self;
static pthread_mutex_t mlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mcond, wait_cond;     /* conds_init */
/* Every condition with a timed wait counts on the monotonic clock, as Win32 timeouts do. On the wall clock a wait ends at once or sleeps for
 * the length of the jump when the network or the owner sets the time. */
static void cond_init_monotonic(pthread_cond_t *cond)
{
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) || pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) || pthread_cond_init(cond, &attr))
        void_fatal("wake condition initialization failed");
    pthread_condattr_destroy(&attr);
}
__attribute__((constructor)) static void conds_init(void)
{
    cond_init_monotonic(&mcond);
    cond_init_monotonic(&wait_cond);
}
static struct timespec monotonic_at(uint64_t ns)
{
    return (struct timespec){ (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
}
static uint64_t ticket_next, ticket_serving;

/* Wake policy. Every guest thread that is not running sleeps in exactly one of
 * three places: waiting for its machine ticket, in a Win32 object wait, or for
 * a critical section. Historically each of them was one shared condition that
 * every release/signal broadcast, so a single SetEvent or machine hand-over
 * woke every sleeping guest thread just to let it re-check and sleep again:
 * on the RMX3851 that was ~20k context switches/s on the guest core and the
 * machine holder spent 73% of its time preempted (work/perf_optimization_295.md).
 * Now a waiter registers with its own condition and only the thread whose
 * ticket, object or critical section changed is woken. The predicates, FIFO
 * ticket order and every Win32 result are unchanged; BIOSHOCK_LEGACY_WAKE=1
 * restores the shared broadcasts for A/B measurements. */
static int wake_legacy = -1;
static int legacy_wake(void)
{
    int value = __atomic_load_n(&wake_legacy, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_LEGACY_WAKE");
        value = env && *env == '1';
        __atomic_store_n(&wake_legacy, value, __ATOMIC_RELAXED);
    }
    return value;
}

static int machine_tune_flag = -1;
int void_machine_tune(void)
{
    int value = __atomic_load_n(&machine_tune_flag, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_MACHINE_TUNE");
        value = env ? (int)(strtoul(env, NULL, 0) & 7u) : 0;
        __atomic_store_n(&machine_tune_flag, value, __ATOMIC_RELAXED);
    }
    return value;
}

static int wait_release_first_flag = -1;
static int wait_release_first(void)
{
    int value = __atomic_load_n(&wait_release_first_flag, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_WAIT_RELEASE_FIRST");
        value = env && *env == '1';
        __atomic_store_n(&wait_release_first_flag, value, __ATOMIC_RELAXED);
    }
    return value;
}

/* How the machine changes hands. All guest threads share the prime core, so every hand-over is a context switch there, and
 * a condition signalled with mlock held costs two more: the woken thread preempts the signaller, finds mlock taken, sleeps
 * again, and has to be woken a second time. Now each waiter sleeps on a word of its own. The releasing thread marks it as
 * served and takes it off the list under mlock, unlocks, and only then wakes it; the woken thread owns the machine and needs
 * mlock no more. Ticket order, the urgent producer's turn and the loans are as before.
 * BIOSHOCK_MACHINE_HANDOVER: 1 or absent this, 0 the conditions as before (BIOSHOCK_LEGACY_WAKE=1 has them too). */
static int handover_flag = -1;
static int handover_direct(void)
{
    int value = __atomic_load_n(&handover_flag, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_MACHINE_HANDOVER");
        int fresh = !(env && *env == '0') && !legacy_wake(), none = -1;
        /* every waiter must use the same way: the first thread decides */
        value = __atomic_compare_exchange_n(&handover_flag, &none, fresh, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) ? fresh : none;
    }
    return value;
}
enum { WAITER_ASLEEP, WAITER_LOOK, WAITER_SERVED };      /* LOOK: a loan is offered (urgent waiter only) */
typedef struct machine_waiter {
    struct machine_waiter *next;
    uint64_t ticket;
    pthread_cond_t *cond;
    uint32_t state;                       /* futex of the direct hand-over; written under mlock */
} machine_waiter;
static machine_waiter *machine_waiters;   /* guarded by mlock */
static uint32_t *machine_wake;            /* mlock: whom the thread that holds mlock has to wake after unlocking */

/* The word may be gone by now (its thread was awake already): the kernel then finds nobody, nothing is read or written. */
static void machine_futex_wake(uint32_t *word) { if (word) syscall(SYS_futex, word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0); }
static void machine_unlock_and_wake(void)
{
    uint32_t *word = machine_wake;
    machine_wake = NULL;
    pthread_mutex_unlock(&mlock);
    machine_futex_wake(word);
}

/* mlock held: hand the machine to whichever thread holds ticket_serving. */
static void machine_wake_turn_locked(void)
{
    if (legacy_wake()) { pthread_cond_broadcast(&mcond); return; }
    if (handover_direct()) {
        for (machine_waiter **link = &machine_waiters; *link; link = &(*link)->next) {
            machine_waiter *waiter = *link;
            if (waiter->ticket != ticket_serving) continue;
            *link = waiter->next;
            machine_wake = &waiter->state;
            __atomic_store_n(&waiter->state, WAITER_SERVED, __ATOMIC_RELEASE);   /* its thread may run on and drop `waiter` */
            return;
        }
        return;
    }
    for (machine_waiter *waiter = machine_waiters; waiter; waiter = waiter->next) {
        if (waiter->ticket == ticket_serving) { pthread_cond_signal(waiter->cond); return; }
    }
}

/* FMOD feeder threads (entry 10E4B2C6) waiting for the machine; see void_machine_offer_audio. */
static int audio_waiting;

/* The audio producer (audio_native.c: FMOD's output thread) renders while a
 * low-latency AAudio callback waits for PCM, so its waits for the machine are
 * urgent (transferred from The Sims 2, wiki note 25). The holder offers the
 * machine at its next loop back-edge instead of up to RECOMP_YIELD_EVERY
 * back-edges later: the waiter sets the shared back-edge counter to the
 * threshold, and repeats it every URGENT_POKE_NS until served. An overdue
 * producer can take one turn before the normal queue. The producer keeps the
 * machine for URGENT_SLICE_NS itself
 * while others wait. A wait longer than URGENT_REPORT_NS is logged with the
 * holder's guest function and its last indirect call (an import or method that
 * keeps the machine has no back-edge to poke). BIOSHOCK_AUDIO_URGENT=0 turns
 * this off. */
#define URGENT_POKE_NS 250000L
#define URGENT_REPORT_NS 20000000ull
#define URGENT_REPORTS 60
#define URGENT_SLICE_NS 2000000ull
static __thread int t_urgent;
static __thread uint64_t t_held_since;
static unsigned urgent_reports;
static uint32_t machine_holder;
static machine_waiter *urgent_waiter;
static uint64_t urgent_since;
static int served_urgent_first;
static int urgent_flag = -1;
static int urgent_enabled(void)
{
    int value = __atomic_load_n(&urgent_flag, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_AUDIO_URGENT");
        value = !(env && *env == '0');
        __atomic_store_n(&urgent_flag, value, __ATOMIC_RELAXED);
    }
    return value;
}
void void_machine_urgent(int urgent) { t_urgent = urgent && urgent_enabled(); }
static uint64_t now_ns(void);
static int machine_stats_on(void);
static void handoff_release(int reason);
static void handoff_resume(void);

/* Loans. A host call that waits for the GPU (a fence, the next swap-chain
 * image, a buffer swap) keeps the machine: the renderer's state is half
 * updated and several guest threads call Direct3D. It lends the machine to the
 * urgent producer alone (void_machine_lend_begin/end): the producer, waiting
 * anywhere in the queue, takes the offer and leaves its ticket parked (the
 * queue skips a parked ticket when it reaches it, or the producer takes it
 * back when it waits again before that); its release ends the loan, and the
 * lender takes the machine back when its wait is over. The producer never
 * touches the lender's GL context. There are two urgent threads (FMOD's feeder
 * and its mixer, wasapi.c), but one parked ticket: while one is parked nobody
 * else borrows, or the queue would reach the forgotten ticket and stand still
 * for ever. A borrower that would yield or block (a
 * critical section the lender holds, say) returns the loan first. A returned
 * loan is offered again for as long as the lender waits. */
enum { LOAN_NONE, LOAN_OFFERED, LOAN_TAKEN };
static int loan_state;                   /* mlock */
static uint64_t parked_ticket;           /* the borrower's ticket + 1; mlock */
static uint32_t loan_lender, machine_loans;
static __thread int t_borrowing, t_lending;

/* mlock held: sleep until `ticket` is served. Spurious wake-ups re-check. */
static int machine_wait_turn_locked(uint64_t ticket)
{
    int borrowed = 0;
    pthread_cond_t local;
    cond_init_monotonic(&local);
    machine_waiter self = { machine_waiters, ticket,
                            legacy_wake() ? &mcond : t_self ? &t_self->machine_cond : &local };
    machine_waiters = &self;
    int audio = t_self && BS2_BS1_MATCH(t_self->start, 0x10E4B2C6u) && ticket != ticket_serving;
    if (audio) __atomic_add_fetch(&audio_waiting, 1, __ATOMIC_RELAXED);
    if (!t_urgent) {
        while (self.ticket != ticket_serving) pthread_cond_wait(self.cond, &mlock);
    } else if (ticket != ticket_serving) {
        uint64_t start = now_ns();
        uint32_t ahead = (uint32_t)(ticket - ticket_serving), held_by = 0, held_in = 0, held_call = 0, held_from = 0;
        int sampled = 0;
        while (self.ticket != ticket_serving) {
            if (!urgent_waiter) { urgent_waiter = &self; urgent_since = start; }
            if (loan_state == LOAN_OFFERED && !parked_ticket) {
                loan_state = LOAN_TAKEN;
                parked_ticket = self.ticket + 1u;
                ++machine_loans;
                borrowed = 1;
                break;
            }
            __atomic_store_n(&g_backedges, RECOMP_YIELD_EVERY, __ATOMIC_RELAXED);
            if (!sampled && now_ns() - start >= URGENT_REPORT_NS) {
                sampled = 1;
                uint32_t last = (__atomic_load_n(&g_icall_trace_idx, __ATOMIC_RELAXED) - 1u) & (ICALL_TRACE_SIZE - 1u);
                held_by = machine_holder;
                held_in = __atomic_load_n(&g_cur_func, __ATOMIC_RELAXED);
                held_call = __atomic_load_n(&g_icall_trace[last], __ATOMIC_RELAXED);
                held_from = __atomic_load_n(&g_icall_from[last], __ATOMIC_RELAXED);
            }
            const struct timespec until = monotonic_at(now_ns() + URGENT_POKE_NS);
            pthread_cond_timedwait(self.cond, &mlock, &until);
        }
        if (urgent_waiter == &self) urgent_waiter = NULL;
        if (sampled && urgent_reports < URGENT_REPORTS) {
            ++urgent_reports;
            const char *name = void_thunk_name(held_call);
            void_log("[machine] urgent wait %.1f ms behind %u thread(s): thread %u held the machine in %08X; "
                     "last indirect call %08X (%s) from %08X; %u loans so far%s", (now_ns() - start) / 1e6, ahead,
                     held_by, held_in, held_call, name ? name : "guest", held_from, machine_loans,
                     borrowed ? "; ended on a loan" : "");
        }
    }
    if (audio) __atomic_sub_fetch(&audio_waiting, 1, __ATOMIC_RELAXED);
    for (machine_waiter **link = &machine_waiters; *link; link = &(*link)->next)
        if (*link == &self) { *link = self.next; break; }
    pthread_cond_destroy(&local);
    return borrowed;
}

/* The same for the direct hand-over. mlock held at the call and free at the return; 1 = on a loan. */
static int machine_wait_served(uint64_t ticket)
{
    if (ticket == ticket_serving) { machine_unlock_and_wake(); return 0; }
    machine_waiter self = { machine_waiters, ticket, NULL, WAITER_ASLEEP };
    machine_waiters = &self;
    const int audio = t_self && BS2_BS1_MATCH(t_self->start, 0x10E4B2C6u);
    int borrowed = 0;
    if (audio) __atomic_add_fetch(&audio_waiting, 1, __ATOMIC_RELAXED);
    if (!t_urgent) {
        machine_unlock_and_wake();
        while (__atomic_load_n(&self.state, __ATOMIC_ACQUIRE) != WAITER_SERVED)
            syscall(SYS_futex, &self.state, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, WAITER_ASLEEP, NULL, NULL, 0);
    } else {
        const uint64_t start = now_ns();
        const uint32_t ahead = (uint32_t)(ticket - ticket_serving);
        uint32_t held_by = 0, held_in = 0, held_call = 0, held_from = 0;
        int sampled = 0;
        while (self.state != WAITER_SERVED) {
            if (!urgent_waiter) { urgent_waiter = &self; urgent_since = start; }
            if (loan_state == LOAN_OFFERED && !parked_ticket) {
                loan_state = LOAN_TAKEN;
                parked_ticket = self.ticket + 1u;
                ++machine_loans;
                borrowed = 1;
                for (machine_waiter **link = &machine_waiters; *link; link = &(*link)->next)
                    if (*link == &self) { *link = self.next; break; }
                break;
            }
            self.state = WAITER_ASLEEP;
            __atomic_store_n(&g_backedges, RECOMP_YIELD_EVERY, __ATOMIC_RELAXED);
            if (!sampled && now_ns() - start >= URGENT_REPORT_NS) {
                sampled = 1;
                uint32_t last = (__atomic_load_n(&g_icall_trace_idx, __ATOMIC_RELAXED) - 1u) & (ICALL_TRACE_SIZE - 1u);
                held_by = machine_holder;
                held_in = __atomic_load_n(&g_cur_func, __ATOMIC_RELAXED);
                held_call = __atomic_load_n(&g_icall_trace[last], __ATOMIC_RELAXED);
                held_from = __atomic_load_n(&g_icall_from[last], __ATOMIC_RELAXED);
            }
            machine_unlock_and_wake();
            struct timespec poke = { 0, URGENT_POKE_NS };
            syscall(SYS_futex, &self.state, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, WAITER_ASLEEP, &poke, NULL, 0);
            pthread_mutex_lock(&mlock);
        }
        if (urgent_waiter == &self) urgent_waiter = NULL;
        const int report = sampled && urgent_reports < URGENT_REPORTS;
        const uint32_t loans = machine_loans;
        if (report) ++urgent_reports;
        machine_unlock_and_wake();
        if (report) {
            const char *name = void_thunk_name(held_call);
            void_log("[machine] urgent wait %.1f ms behind %u thread(s): thread %u held the machine in %08X; "
                     "last indirect call %08X (%s) from %08X; %u loans so far%s", (now_ns() - start) / 1e6, ahead,
                     held_by, held_in, held_call, name ? name : "guest", held_from, loans,
                     borrowed ? "; ended on a loan" : "");
        }
    }
    if (audio) __atomic_sub_fetch(&audio_waiting, 1, __ATOMIC_RELAXED);
    return borrowed;
}

/* One 2 ms audio deadline may cut in front of the FIFO. The next handoff
 * serves the original head, and all other waiters keep their relative order. */
static void machine_prioritize_audio_locked(void)
{
    if (served_urgent_first) { served_urgent_first = 0; return; }
    if (!urgent_waiter || urgent_waiter->ticket <= ticket_serving || now_ns() - urgent_since < URGENT_SLICE_NS) return;
    for (machine_waiter *waiter = machine_waiters; waiter; waiter = waiter->next) {
        if (waiter->ticket >= ticket_serving && waiter->ticket < urgent_waiter->ticket) ++waiter->ticket;
    }
    if (parked_ticket > ticket_serving && parked_ticket <= urgent_waiter->ticket) ++parked_ticket;   /* it stands in this part of the queue too */
    urgent_waiter->ticket = ticket_serving;
    served_urgent_first = 1;
}

/* mlock held: the next ticket's turn; a parked ticket is passed over. */
static void serve_next_locked(void)
{
    ++ticket_serving;
    if (parked_ticket && ticket_serving == parked_ticket - 1u) { parked_ticket = 0; ++ticket_serving; }
    machine_prioritize_audio_locked();
    machine_wake_turn_locked();
}
static uint32_t next_thread_id = 0x104;
static uint32_t peb_va;
static uint8_t tls_used[TLS_SLOTS];
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;

/* PE static TLS uses fs:2C; TlsAlloc uses the independent TEB+E10 slots. */
typedef struct {
    uint32_t base, raw, raw_size, total_size, alignment, callbacks;
    int attached;
} static_tls_module;
static static_tls_module static_tls_modules[STATIC_TLS_MODULES];
static uint32_t static_tls_count;
/* shortcut: mapped modules and thread storage stay resident, matching this host; add reclamation with module unloading. */

static void tls_thread_slot(void_thread *t, uint32_t index)
{
    const static_tls_module *m = &static_tls_modules[index];
    uint32_t allocation = void_galloc(m->total_size + m->alignment - 1);
    if (!allocation) void_fatal("static TLS allocation failed");
    uint32_t block = (allocation + m->alignment - 1) & ~(m->alignment - 1);
    memset(GPTR(block), 0, m->total_size);
    if (m->raw_size) memcpy(GPTR(block), GPTR(m->raw), m->raw_size);
    MEM32(t->static_tls + 4 * index) = block;
}

static void tls_thread_init(void_thread *t)
{
    t->static_tls = void_galloc(4 * STATIC_TLS_MODULES);
    if (!t->static_tls) void_fatal("static TLS vector allocation failed");
    MEM32(t->tib + 0x2C) = t->static_tls;
    for (uint32_t i = 0; i < static_tls_count; ++i) tls_thread_slot(t, i);
}

int void_tls_register(uint32_t base, uint32_t directory)
{
    if (!directory) return 1;
    if (!void_vm_readable(directory, 24)) return 0;
    uint32_t raw = MEM32(directory), end = MEM32(directory + 4);
    uint32_t index = MEM32(directory + 8), callbacks = MEM32(directory + 12);
    uint32_t zero_fill = MEM32(directory + 16), align_code = (MEM32(directory + 20) >> 20) & 15;
    uint64_t total = (uint64_t)end - raw + zero_fill;
    if (end < raw || total > UINT32_MAX - 8191u || align_code > 14 ||
        (end != raw && !void_vm_readable(raw, end - raw)) || !void_vm_writable(index, 4)) return 0;
    if (callbacks) {
        uint32_t n;
        for (n = 0; n < 1024; ++n) {
            uint64_t slot = (uint64_t)callbacks + 4 * n;
            if (slot + 4 > 0x100000000ull || !void_vm_readable((uint32_t)slot, 4)) return 0;
            if (!MEM32((uint32_t)slot)) break;
        }
        if (n == 1024) return 0;
    }
    pthread_mutex_lock(&threads_lock);
    for (uint32_t i = 0; i < static_tls_count; ++i) {
        if (static_tls_modules[i].base == base) { MEM32(index) = i; pthread_mutex_unlock(&threads_lock); return 1; }
    }
    if (static_tls_count == STATIC_TLS_MODULES) { pthread_mutex_unlock(&threads_lock); return 0; }
    uint32_t slot = static_tls_count++;
    static_tls_modules[slot] = (static_tls_module){ base, raw, end - raw,
        total ? (uint32_t)total : 1, align_code ? 1u << (align_code - 1) : 16, callbacks, 0 };
    MEM32(index) = slot;
    for (void_thread *t = all_threads; t; t = t->next_thread) tls_thread_slot(t, slot);
    pthread_mutex_unlock(&threads_lock);
    return 1;
}

void void_tls_callbacks(uint32_t base, uint32_t reason)
{
    for (uint32_t i = 0; i < static_tls_count; ++i) {
        static_tls_module *m = &static_tls_modules[i];
        if (m->base != base) continue;
        if (reason == 1) m->attached = 1;
        else if (reason == 0) m->attached = 0;
        uint32_t args[3] = { base, reason, 0 };
        if (m->callbacks) {
            for (uint32_t n = 0; n < 1024; ++n) {
                uint64_t slot = (uint64_t)m->callbacks + 4 * n;
                if (slot + 4 > 0x100000000ull || !void_vm_readable((uint32_t)slot, 4))
                    void_fatal("invalid static TLS callback list for %08X", base);
                uint32_t callback = MEM32((uint32_t)slot);
                if (!callback) return;
                void_call_guest(callback, 3, args, 1);
            }
            void_fatal("unterminated static TLS callback list for %08X", base);
        }
        return;
    }
}

static void tls_thread_callbacks(uint32_t reason)
{
    for (uint32_t n = 0; n < static_tls_count; ++n) {
        uint32_t i = reason == 3 ? static_tls_count - 1 - n : n;
        if (static_tls_modules[i].attached) void_tls_callbacks(static_tls_modules[i].base, reason);
    }
}

/* ---------------------------------------------------------- machine lock */
/* Time this thread spent waiting for the machine (frame statistics). */
static __thread uint64_t t_lock_wait_ns;
static __thread int t_machine_owned;
uint64_t void_lock_wait_ns(void) { return t_lock_wait_ns; }
int void_machine_is_owned(void) { return t_self && t_self->depth > 0 && t_machine_owned; }

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void pin_guest_thread(void);
static void pin_guest_thread_epoch(void);
extern void d3d_gl_thread_acquire(void) __attribute__((weak));
extern void d3d_gl_thread_release(void) __attribute__((weak));

/* QA diagnostic, BIOSHOCK_MACHINE_STATS=1: per-thread machine ownership over
 * 5-second windows (holding time, acquisitions, waits, yields) and a check
 * that a yield point is reached only by the holder. Off: one load per call. */
static int machine_stats = -1;
static __thread uint64_t t_hold_start;
typedef struct { uint32_t id, start; pid_t tid; uint64_t hold_ns, wait_ns, acquires, yields, max_hold_ns, max_wait_ns; uint64_t transfers[MACHINE_REASON_COUNT], latency_ns[MACHINE_REASON_COUNT]; } machine_stat;
static machine_stat machine_stat_rows[64];
static unsigned machine_stat_used;
static uint64_t machine_stat_window, machine_foreign_yields;
static int machine_stats_on(void)
{
    int value = __atomic_load_n(&machine_stats, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_MACHINE_STATS");
        value = env && *env == '1';
        __atomic_store_n(&machine_stats, value, __ATOMIC_RELAXED);
    }
    return value;
}
/* mlock held: attribute a transfer to the releasing thread, only when a
 * different owner resumes. Idle releases followed by the same owner do not count. */
static machine_stat *handoff_source;
static uint64_t handoff_released;
static int handoff_reason;
static void handoff_release(int reason)
{
    handoff_source = NULL;
    uint32_t id = t_self ? t_self->id : 0;
    for (unsigned i = 0; i < machine_stat_used; ++i)
        if (machine_stat_rows[i].id == id) { handoff_source = &machine_stat_rows[i]; break; }
    handoff_reason = reason;
    handoff_released = now_ns();
}
static void handoff_resume(void)
{
    if (handoff_source && handoff_source->id != (t_self ? t_self->id : 0)) {
        ++handoff_source->transfers[handoff_reason];
        handoff_source->latency_ns[handoff_reason] += now_ns() - handoff_released;
    }
    handoff_source = NULL;
}
static const char *handoff_names[MACHINE_REASON_COUNT] = {
    "backedge", "peek_spin", "sleep0", "set_pulse", "reset", "semaphore",
    "object_wait", "critical_section", "present_wait", "audio_loan", "other"
};
/* mlock held. */
static void machine_stat_add(uint64_t hold, uint64_t wait, int acquire, int yield)
{
    uint32_t id = t_self ? t_self->id : 0;
    unsigned i = 0;
    while (i < machine_stat_used && machine_stat_rows[i].id != id) ++i;
    if (i == machine_stat_used) {
        if (i == 64) return;
        machine_stat_rows[machine_stat_used++] = (machine_stat){ id, t_self ? t_self->start : 0, (pid_t)gettid(), 0, 0, 0, 0, 0, 0 };
    }
    machine_stat_rows[i].hold_ns += hold;
    machine_stat_rows[i].wait_ns += wait;
    machine_stat_rows[i].acquires += (uint64_t)acquire;
    machine_stat_rows[i].yields += (uint64_t)yield;
    if (hold > machine_stat_rows[i].max_hold_ns) machine_stat_rows[i].max_hold_ns = hold;
    if (wait > machine_stat_rows[i].max_wait_ns) machine_stat_rows[i].max_wait_ns = wait;
    uint64_t now = now_ns();
    if (!machine_stat_window) machine_stat_window = now;
    if (now - machine_stat_window < 5000000000ull) return;
    double seconds = (double)(now - machine_stat_window) / 1e9;
    for (unsigned k = 0; k < machine_stat_used; ++k) {
        machine_stat *row = &machine_stat_rows[k];
        if (row->acquires || row->hold_ns)
            void_log("[machine-stats] id=%u start=%08X tid=%d hold=%.1f%% wait=%.1f%% acquires=%.0f/s yields=%.0f/s max_hold=%.1fms max_wait=%.1fms",
                row->id, row->start, row->tid, 100.0 * (double)row->hold_ns / 1e9 / seconds, 100.0 * (double)row->wait_ns / 1e9 / seconds,
                (double)row->acquires / seconds, (double)row->yields / seconds,
                (double)row->max_hold_ns / 1e6, (double)row->max_wait_ns / 1e6);
        char line[1024];
        int used = snprintf(line, sizeof line, "[machine-stats] handoff tid=%d name=%08X", row->tid, row->start);
        for (int r = 0; r < MACHINE_REASON_COUNT; ++r) {
            used += snprintf(line + used, sizeof line - (size_t)used, " %s=%llu/%llu", handoff_names[r],
                (unsigned long long)row->transfers[r], (unsigned long long)(row->latency_ns[r] / 1000));
            row->transfers[r] = row->latency_ns[r] = 0;
        }
        void_log("%s", line);
        row->hold_ns = row->wait_ns = row->acquires = row->yields = row->max_hold_ns = row->max_wait_ns = 0;
    }
    void_log("[machine-stats] window=%.2fs foreign_yields=%llu", seconds, (unsigned long long)machine_foreign_yields);
    machine_foreign_yields = 0;
    machine_stat_window = now;
}

/* QA (BIOSHOCK_HOLD_SAMPLER=1): a machine hold longer than 40 ms while other
 * guest threads wait is logged every 10 ms (at most 12 lines per hold) with
 * the holder's current lifted function, to find work that never reaches a
 * yield point. Off: one relaxed load per acquisition.
 * BIOSHOCK_HOLD_SAMPLER=2 takes the holder's native call stack instead, every
 * 40 ms of a hold (at most 4 per hold): a signal makes the holder walk its own
 * frame records (lifted functions keep them), and the sampler logs library
 * offsets ([hold-bt]) that the unstripped library names. g_cur_func is only
 * refreshed when a thread loads its registers, so the =1 lines name where the
 * holder last took the machine, not where it is.
 * Without the variable (players' sessions) the same backtrace is taken once for
 * a hold of 100 ms or more while others wait, at most 10 at a time and one more
 * every 20 s: the "[machine] urgent wait ... held the machine in X" lines of
 * players' logs (100-230 ms frames on a Snapdragon 888) named only where the
 * holder last took the machine. BIOSHOCK_HOLD_SAMPLER=0 turns it off. */
static int hold_sampler_flag = -1;
static uint64_t machine_hold_since;
static void_thread *hold_thread;
static int hold_sampler_on(void)
{
    int value = __atomic_load_n(&hold_sampler_flag, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *env = getenv("BIOSHOCK_HOLD_SAMPLER");
        value = (void_machine_tune() & 4) ? 0 : !env || !*env ? 3 : (*env == '1' || *env == '2') ? *env - '0' : 0;
        __atomic_store_n(&hold_sampler_flag, value, __ATOMIC_RELAXED);
    }
    return value;
}
static int machine_contended(void);
#define HOLD_BT_FRAMES 48
static uintptr_t hold_bt[HOLD_BT_FRAMES];
static int hold_bt_count;
/* A request number per signal: the handler answers the request it saw, the sampler reads only its own answer and
 * sends no new signal while one is outstanding (a late handler of an abandoned request must not overlap the next).
 * Each thread walks its own stack between its interrupted sp and its own stack top (t_stack_top, set when it takes
 * the machine), so a signal that lands on another thread than intended (a reused tid) stays inside that thread's
 * stack. Grok's review, 2026-11-25. */
static unsigned hold_bt_request, hold_bt_answered;
static __thread uintptr_t t_stack_top;
static void hold_bt_handler(int sig, siginfo_t *info, void *context)
{
    (void)sig; (void)info;
    int n = 0;
    unsigned request = __atomic_load_n(&hold_bt_request, __ATOMIC_ACQUIRE);
#if defined(__aarch64__)
    const ucontext_t *uc = context;
    uintptr_t low = (uintptr_t)uc->uc_mcontext.sp, top = t_stack_top;
    uintptr_t fp = (uintptr_t)uc->uc_mcontext.regs[29];
    hold_bt[n++] = (uintptr_t)uc->uc_mcontext.pc;
    hold_bt[n++] = (uintptr_t)uc->uc_mcontext.regs[30];
    while (n < HOLD_BT_FRAMES && fp >= low && fp + 16 <= top && !(fp & 7)) {
        const uintptr_t *record = (const uintptr_t *)fp;
        if (!record[1]) break;
        hold_bt[n++] = record[1];
        if (record[0] <= fp) break;
        fp = record[0];
    }
#else
    (void)context;
#endif
    hold_bt_count = n;
    __atomic_store_n(&hold_bt_answered, request, __ATOMIC_RELEASE);
}
static void hold_backtrace(void_thread *t, uint32_t holder, double held_ms)
{
    unsigned request = __atomic_load_n(&hold_bt_request, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&hold_bt_answered, __ATOMIC_ACQUIRE) != request) return;   /* an earlier signal is still out */
    if (!t || !t->native_tid || t->id != holder) return;
    __atomic_store_n(&hold_bt_request, ++request, __ATOMIC_RELEASE);
    if (syscall(SYS_tgkill, getpid(), t->native_tid, SIGRTMIN + 5)) {
        __atomic_store_n(&hold_bt_answered, request, __ATOMIC_RELEASE);   /* nothing was sent */
        return;
    }
    for (int i = 0; i < 200 && __atomic_load_n(&hold_bt_answered, __ATOMIC_ACQUIRE) != request; ++i) {
        struct timespec delay = { 0, 100000 };
        nanosleep(&delay, NULL);
    }
    if (__atomic_load_n(&hold_bt_answered, __ATOMIC_ACQUIRE) != request) return;
    char line[1600];
    int used = snprintf(line, sizeof line, "[hold-bt] holder=%u held=%.0fms waiting=%llu:", holder, held_ms,
        (unsigned long long)(__atomic_load_n(&ticket_next, __ATOMIC_RELAXED) - __atomic_load_n(&ticket_serving, __ATOMIC_RELAXED) - 1));
    Dl_info self;
    uintptr_t base = dladdr((void *)hold_backtrace, &self) ? (uintptr_t)self.dli_fbase : 0;
    for (int i = 0; i < hold_bt_count && used < (int)sizeof line - 48; ++i) {
        Dl_info info;
        uintptr_t pc = hold_bt[i];
        if (base && dladdr((void *)pc, &info) && (uintptr_t)info.dli_fbase == base)
            used += snprintf(line + used, sizeof line - (size_t)used, " %lx", (unsigned long)(pc - base));
        else if (dladdr((void *)pc, &info) && info.dli_fname) {
            const char *name = strrchr(info.dli_fname, '/');
            used += snprintf(line + used, sizeof line - (size_t)used, " %s+%lx", name ? name + 1 : info.dli_fname,
                             (unsigned long)(pc - (uintptr_t)info.dli_fbase));
        } else used += snprintf(line + used, sizeof line - (size_t)used, " ?%lx", (unsigned long)pc);
    }
    void_log("%s", line);
}
static void *hold_sampler(void *unused)
{
    (void)unused;
    uint64_t current = 0;
    unsigned lines = 0;
    int mode = hold_sampler_on();
    uint64_t threshold = mode == 3 ? 100000000ull : 40000000ull, refill = now_ns();
    unsigned tokens = 10;
    if (mode >= 2) {
        struct sigaction action;
        memset(&action, 0, sizeof action);
        action.sa_sigaction = hold_bt_handler;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&action.sa_mask);
        if (sigaction(SIGRTMIN + 5, &action, NULL)) mode = mode == 3 ? 0 : 1;
    }
    for (;;) {
        struct timespec delay = { 0, mode == 3 ? 25000000 : 10000000 };
        nanosleep(&delay, NULL);
        if (mode == 0) return NULL;
        uint64_t since = __atomic_load_n(&machine_hold_since, __ATOMIC_ACQUIRE);
        uint32_t holder = __atomic_load_n(&machine_holder, __ATOMIC_RELAXED);
        if (!since || !holder || !machine_contended()) continue;
        uint64_t held = now_ns() - since;
        if (held < threshold) continue;
        if (since != current) { current = since; lines = 0; }
        if (mode == 3) {
            uint64_t now = now_ns();
            if (now - refill >= 20000000000ull) { if (tokens < 10) ++tokens; refill = now; }
            if (!lines && tokens) {
                --tokens;
                lines = 1;
                hold_backtrace(__atomic_load_n(&hold_thread, __ATOMIC_ACQUIRE), holder, (double)held / 1e6);
            }
        } else if (mode == 2) {
            if (lines < 4 && held >= 40000000ull * (lines + 1)) {
                ++lines;
                hold_backtrace(__atomic_load_n(&hold_thread, __ATOMIC_ACQUIRE), holder, (double)held / 1e6);
            }
        } else if (lines++ < 12)
            void_log("[hold] holder=%u held=%.0fms func=%08X waiting=%llu", holder, (double)held / 1e6,
                __atomic_load_n(&g_cur_func, __ATOMIC_RELAXED),
                (unsigned long long)(__atomic_load_n(&ticket_next, __ATOMIC_RELAXED) - __atomic_load_n(&ticket_serving, __ATOMIC_RELAXED) - 1));
    }
    return NULL;
}
static void hold_sampler_launch(void)
{
    pthread_t thread;
    if (!pthread_create(&thread, NULL, hold_sampler, NULL)) pthread_detach(thread);
}
static void hold_mark(int held)
{
    if (!hold_sampler_on()) return;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, hold_sampler_launch);
    if (held && !t_stack_top) {
        pthread_attr_t attr;
        void *stack = NULL;
        size_t size = 0;
        if (!pthread_getattr_np(pthread_self(), &attr)) {
            if (!pthread_attr_getstack(&attr, &stack, &size)) t_stack_top = (uintptr_t)stack + size;
            pthread_attr_destroy(&attr);
        }
    }
    if (!held) {   /* released: no stale start time or thread for the sampler to pair with the next holder */
        __atomic_store_n(&machine_hold_since, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&hold_thread, NULL, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&hold_thread, t_self, __ATOMIC_RELEASE);
    __atomic_store_n(&machine_hold_since, now_ns(), __ATOMIC_RELEASE);
}

static void machine_acquire(void)
{
    pthread_mutex_lock(&mlock);
    uint64_t ticket;
    if (t_urgent && parked_ticket) { ticket = parked_ticket - 1u; parked_ticket = 0; }   /* still ahead of serving */
    else ticket = ticket_next++;
    uint64_t waited = 0;
    int borrowed = 0;
    const int direct = handover_direct();
    if (ticket != ticket_serving) {
        uint64_t start = now_ns();
        borrowed = direct ? machine_wait_served(ticket) : machine_wait_turn_locked(ticket);
        uint64_t elapsed = now_ns() - start;
        waited = elapsed;
        t_lock_wait_ns += elapsed;
#ifdef RECOMP_TRACE
        if (elapsed > 200000000u)
            void_log("[machine-wait] tid=%u caller=%08X ticket=%llu serving=%llu holder=%u wait_ms=%llu",
                void_thread_id(), g_cur_func, (unsigned long long)ticket, (unsigned long long)ticket_serving,
                machine_holder, (unsigned long long)(elapsed / 1000000u));
#endif
    } else if (direct) machine_unlock_and_wake();
    /* Direct: mlock is free here, but only the owner of the machine writes these. */
    __atomic_store_n(&machine_holder, void_thread_id(), __ATOMIC_RELAXED);
    t_held_since = now_ns();
    hold_mark(1);
    if (machine_stats_on()) {
        if (direct) pthread_mutex_lock(&mlock);
        handoff_resume(); machine_stat_add(0, waited, 1, 0); t_hold_start = now_ns();
        if (direct) pthread_mutex_unlock(&mlock);
    }
    if (!direct) pthread_mutex_unlock(&mlock);
    t_machine_owned = 1;
    if (borrowed) { t_borrowing = 1; pin_guest_thread_epoch(); return; }   /* the lender's GL context stays */
    /* Android may reset affinity when the app changes lifecycle state. */
    pin_guest_thread();
    if (d3d_gl_thread_acquire) d3d_gl_thread_acquire();
}

static void machine_release(int reason)
{
    if (t_borrowing) {
        t_borrowing = 0;
        t_machine_owned = 0;
        pthread_mutex_lock(&mlock);
        if (machine_stats_on()) handoff_release(MACHINE_AUDIO_LOAN);
        machine_holder = loan_lender;
        loan_state = LOAN_OFFERED;              /* the lender still waits: the next render may borrow again */
        pthread_cond_broadcast(&mcond);
        pthread_mutex_unlock(&mlock);
        return;
    }
    if (d3d_gl_thread_release) d3d_gl_thread_release();
#ifdef RECOMP_TRACE
    if (t_self) {
        t_self->trace_index = g_enter_idx;
        for (uint32_t i = 0; i < 256; ++i)
            t_self->trace[i] = g_enter_trace[(g_enter_idx - 256 + i) & 1023];
    }
#endif
    t_machine_owned = 0;
    hold_mark(0);
    pthread_mutex_lock(&mlock);
    if (machine_stats_on()) { machine_stat_add(now_ns() - t_hold_start, 0, 0, 0); handoff_release(reason); }
    machine_holder = 0;
    serve_next_locked();
    machine_unlock_and_wake();
}

#ifdef RECOMP_TRACE
#define DEBUG_SAMPLE_COUNT 256
typedef struct __attribute__((aligned(8))) { uint32_t tid, func; } debug_sample;
static debug_sample debug_samples[DEBUG_SAMPLE_COUNT];
static uint32_t debug_sample_index;

static void *debug_sample_worker(void *unused)
{
    (void)unused;
    for (;;) {
        struct timespec delay = { 0, 20000000 };
        nanosleep(&delay, NULL);
        uint32_t slot = __atomic_fetch_add(&debug_sample_index, 1, __ATOMIC_RELAXED) & (DEBUG_SAMPLE_COUNT - 1);
        debug_sample sample = { __atomic_load_n(&machine_holder, __ATOMIC_RELAXED), __atomic_load_n(&g_cur_func, __ATOMIC_RELAXED) };
        __atomic_store(&debug_samples[slot], &sample, __ATOMIC_RELEASE);
    }
    return NULL;
}

static void debug_sample_launch(void)
{
    pthread_t thread;
    if (!pthread_create(&thread, NULL, debug_sample_worker, NULL)) pthread_detach(thread);
}

static void debug_sample_dump(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, debug_sample_launch);
    uint32_t end = __atomic_load_n(&debug_sample_index, __ATOMIC_ACQUIRE);
    uint32_t begin = end > DEBUG_SAMPLE_COUNT ? end - DEBUG_SAMPLE_COUNT : 0;
    uint32_t total = 0;
    struct { uint32_t tid, func, count; } top[6] = { { 0, 0, 0 } };
    for (uint32_t i = begin; i < end; ++i) {
        debug_sample sample;
        __atomic_load(&debug_samples[i & (DEBUG_SAMPLE_COUNT - 1)], &sample, __ATOMIC_ACQUIRE);
        if (!sample.tid) continue;
        ++total;
        uint32_t previous;
        for (previous = begin; previous < i; ++previous) {
            debug_sample old;
            __atomic_load(&debug_samples[previous & (DEBUG_SAMPLE_COUNT - 1)], &old, __ATOMIC_ACQUIRE);
            if (old.tid == sample.tid && old.func == sample.func) break;
        }
        if (previous != i) continue;
        uint32_t count = 1;
        for (uint32_t j = i + 1; j < end; ++j) {
            debug_sample next;
            __atomic_load(&debug_samples[j & (DEBUG_SAMPLE_COUNT - 1)], &next, __ATOMIC_ACQUIRE);
            if (next.tid == sample.tid && next.func == sample.func) ++count;
        }
        for (unsigned rank = 0; rank < 6; ++rank) {
            if (count <= top[rank].count) continue;
            for (unsigned move = 5; move > rank; --move) top[move] = top[move - 1];
            top[rank] = (typeof(top[0])) { sample.tid, sample.func, count };
            break;
        }
    }
    for (unsigned rank = 0; rank < 6 && top[rank].count; ++rank)
        void_log("[thread-hot] tid=%u guest=%08X samples=%u/%u window_ms=%u",
            top[rank].tid, top[rank].func, top[rank].count, total, (end - begin) * 20);
}
#endif

void void_debug_thread_snapshot(void)
{
#ifdef RECOMP_CALL_DIAG
    pthread_mutex_lock(&threads_lock);
    void_log("[thread-snapshot] begin");
    for (void_thread *t = all_threads; t; t = t->next_thread) {
        const char *current_name = void_thunk_name(t->regs.cur);
        uint32_t guest = machine_holder == t->id ? g_cur_func : 0;
        void_log("[thread-state] id=%u host_tid=%d start=%08X param=%08X depth=%d suspended=%d cur=%08X%s%s guest=%08X esp=%08X ebp=%08X trace_index=%u",
            t->id, t->native_tid, t->start, t->param, t->depth,
            t->suspended, t->regs.cur, current_name ? ":" : "", current_name ? current_name : "", guest,
            t->regs.esp, t->regs.ebp, t->trace_index);
        char line[1024];
        int used = snprintf(line, sizeof line, "[thread-trace] id=%u", t->id);
        for (uint32_t i = 192; i < 256 && used < (int)sizeof line - 12; ++i)
            used += snprintf(line + used, sizeof line - (size_t)used, " %08X", t->trace[i]);
        void_log("%s", line);
        uint32_t frame = t->regs.ebp;
        for (unsigned depth = 0; depth < 24 && frame >= t->stack_lo && frame + 8 <= t->stack_hi && !(frame & 3); ++depth) {
            uint32_t next = MEM32(frame), ret = MEM32(frame + 4);
            const char *name = void_thunk_name(ret);
            void_log("[thread-frame] id=%u depth=%u ebp=%08X next=%08X return=%08X%s%s",
                t->id, depth, frame, next, ret, name ? ":" : "", name ? name : "");
            if (next <= frame || next >= t->stack_hi) break;
            frame = next;
        }
    }
    void_log("[thread-snapshot] end");
    pthread_mutex_unlock(&threads_lock);
#ifdef RECOMP_TRACE
    debug_sample_dump();
#endif
#endif
}

static int machine_contended(void)
{
    /* Racy read is fine: a missed waiter is picked up at the next edge. */
    return __atomic_load_n(&ticket_next, __ATOMIC_RELAXED) - __atomic_load_n(&ticket_serving, __ATOMIC_RELAXED) > 1;
}

static uint32_t make_peb(void)
{
    if (peb_va) return peb_va;
    peb_va = void_galloc(0x1000);
    MEM8(peb_va + 2) = 0;                          /* BeingDebugged */
    MEM32(peb_va + 8) = void_module_exe_base();    /* ImageBaseAddress */
    MEM32(peb_va + 0x18) = void_process_heap();    /* ProcessHeap */
    MEM32(peb_va + 0x64) = void_guest_cpu_count();  /* NumberOfProcessors */
    MEM32(peb_va + 0xA4) = 5;                      /* OSMajorVersion */
    MEM32(peb_va + 0xA8) = 1;                      /* OSMinorVersion */
    MEM16(peb_va + 0xAC) = 2600;                   /* OSBuildNumber */
    MEM32(peb_va + 0xB0) = 2;                      /* OSPlatformId: VER_PLATFORM_WIN32_NT */
    return peb_va;
}

static void_thread *thread_new(uint32_t guest_stack)
{
    void_thread *t = (void_thread *)calloc(1, sizeof *t);
    if (!t) void_fatal("thread allocation failed");
    cond_init_monotonic(&t->machine_cond);
    cond_init_monotonic(&t->object_cond);
    cond_init_monotonic(&t->cs_cond_self);
    if (!guest_stack) guest_stack = GUEST_STACK_DEFAULT;
    guest_stack = (guest_stack + 0xFFFFu) & ~0xFFFFu;
    uint32_t lo = void_vm_alloc(0, guest_stack, 0x3000u, 0x04u);
    uint32_t tib = void_vm_alloc(0, 0x1000, 0x3000u, 0x04u);
    if (!lo || !tib) void_fatal("guest stack/TIB allocation failed");
    pthread_mutex_lock(&mlock);
    t->id = next_thread_id;
    next_thread_id += 4;
    pthread_mutex_unlock(&mlock);
    t->stack_lo = lo;
    t->stack_hi = lo + guest_stack;
    t->tib = tib;
    MEM32(tib + 0x00) = 0xFFFFFFFFu;        /* ExceptionList: end of chain */
    MEM32(tib + 0x04) = t->stack_hi;        /* StackBase */
    MEM32(tib + 0x08) = t->stack_lo;        /* StackLimit */
    MEM32(tib + 0x18) = tib;                /* Self */
    MEM32(tib + 0x20) = 0x100;              /* ClientId.UniqueProcess */
    MEM32(tib + 0x24) = t->id;              /* ClientId.UniqueThread */
    MEM32(tib + 0x30) = make_peb();         /* ProcessEnvironmentBlock */
    /* The bridge-style headroom native32 kept above the first frame. */
    t->regs.esp = t->stack_hi - 0x100;
    t->regs.fs = tib;
    t->regs.fpu_cw = 0x027F;
    t->regs.fpu_tw = 0xffff;
    t->regs.fp_round_mask = t->regs.fp_store_mask = ~0ull;   /* fp_cw_masks(0x027F) */
    t->regs.fpu_cmp = 1;
    t->regs.mxcsr = 0x1F80;
    pthread_mutex_lock(&threads_lock);
    pthread_once(&cpu_model_once, cpu_model_init);
    t->affinity_mask = guest_process_mask;
    select_virtual_cpu(t);
    tls_thread_init(t);
    t->next_thread = all_threads;
    all_threads = t;
    pthread_mutex_unlock(&threads_lock);
    return t;
}

/* TlsAlloc and TlsFree zero the slot in every thread, as Windows does: a
 * module that frees its index and one that allocates it next must not see a
 * stale value (the MSVC CRT keeps a function pointer in its slot). */
static void tls_clear_everywhere(uint32_t index)
{
    pthread_mutex_lock(&threads_lock);
    for (void_thread *t = all_threads; t; t = t->next_thread) {
        t->tls[index] = 0;
        if (index < 64) MEM32(t->tib + 0xE10 + 4 * index) = 0;
    }
    pthread_mutex_unlock(&threads_lock);
}

void_thread *void_thread_self(void)
{
    if (!t_self) {
        /* A host thread entering the guest for the first time (the launcher
         * thread, a timer or audio callback) becomes a guest thread. */
        t_self = thread_new(GUEST_STACK_DEFAULT);
        t_self->object = void_object_new(VOID_OBJ_THREAD, 0);
        t_self->object->data = t_self;
        t_self->pt = pthread_self();
        t_self->native_tid = gettid();
        pin_guest_thread();
    }
    return t_self;
}

/* The host thread ids of the guest threads alive now (the ADPF hint session of adpf.c covers every thread
 * that can hold the machine); returns how many were written. */
int void_guest_thread_ids(int32_t *out, int max)
{
    int n = 0;
    pid_t self = getpid();
    pthread_mutex_lock(&threads_lock);
    for (void_thread *t = all_threads; t && n < max; t = t->next_thread)
        if (t->native_tid > 0 && syscall(SYS_tgkill, self, t->native_tid, 0) == 0) out[n++] = (int32_t)t->native_tid;
    pthread_mutex_unlock(&threads_lock);
    return n;
}

static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;
static void suspend_checkpoint(void);

void void_machine_enter(void)
{
    void_thread *t = void_thread_self();
    if (t->depth++ == 0) {
        machine_acquire();
        select_virtual_cpu(t);
        void_regs_load(&t->regs);
    }
    suspend_checkpoint();
}

uint32_t void_guest_cpu_id(void)
{
    void_thread *thread = void_thread_self();
    select_virtual_cpu(thread);
    return thread->virtual_cpu;
}

void void_machine_leave(void)
{
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("machine leave without a claim");
    if (--t->depth == 0) {
        void_regs_save(&t->regs);
        machine_release(MACHINE_OTHER);
    }
}

static int wait_trace_on(void);
static __thread uint64_t t_block_start;
static __thread int t_block_reason;
void void_blocking_begin_reason(int reason)
{
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("blocking call outside the guest machine");
    if (BS2_BS1_MATCH(t->start, 0x10E4B2C6u) && !t->first_wait) {
        pthread_mutex_lock(&wait_lock);
        t->first_wait = 1;
        pthread_cond_broadcast(&wait_cond);
        pthread_mutex_unlock(&wait_lock);
    }
    void_regs_save(&t->regs);
    t->parked_reason = reason; __atomic_store_n(&t->parked_at, now_ns(), __ATOMIC_RELEASE);
    if (__builtin_expect(wait_trace_on(), 0)) { t_block_start = now_ns(); t_block_reason = reason; }
    machine_release(reason);
}

void void_blocking_begin(void) { void_blocking_begin_reason(MACHINE_OTHER); }

/* QA (BIOSHOCK_WAIT_TRACE=<ms>): waits of that length or more, on any guest thread, are kept for the current frame with
 * the native call stack; a frame of 25 ms or more logs them ("[frame]" and "[wait]" lines, library offsets). */
#define WAIT_RING 16
#define WAIT_BT 14
static struct wait_note { uint32_t tid; int reason; uint64_t block, queue; uintptr_t bt[WAIT_BT]; } wait_ring[WAIT_RING];
static unsigned wait_ring_count;
static int wait_trace_ms = -1;
static int wait_trace_on(void)
{
    int v = __atomic_load_n(&wait_trace_ms, __ATOMIC_RELAXED);
    if (v < 0) { const char *e = getenv("BIOSHOCK_WAIT_TRACE"); v = e ? atoi(e) : 0; if (v < 0) v = 0; __atomic_store_n(&wait_trace_ms, v, __ATOMIC_RELAXED); }
    return v;
}
static void wait_note_add(uint64_t block, uint64_t queue)
{
    unsigned i = __atomic_fetch_add(&wait_ring_count, 1, __ATOMIC_RELAXED);
    if (i >= WAIT_RING) return;
    struct wait_note *n = &wait_ring[i];
    memset(n, 0, sizeof *n);
    n->tid = void_thread_id(); n->reason = t_block_reason; n->block = block; n->queue = queue;
    uintptr_t fp = (uintptr_t)__builtin_frame_address(0), top = t_stack_top;
    for (int k = 0; k < WAIT_BT && fp + 16 <= top && !(fp & 7); ++k) {
        const uintptr_t *record = (const uintptr_t *)fp;
        n->bt[k] = record[1];
        if (record[0] <= fp) break;
        fp = record[0];
    }
}
/* The same mode sums every wait, short ones too, by thread and call stack; once a second the large sums and the CPU time of
 * every guest thread are logged ("[waits]"), so a thread that loops over short sleeps shows up as well. */
#define WAIT_SUMS 96
static struct wait_sum { uint32_t tid; int reason; unsigned count; uint64_t block, queue; uintptr_t bt[8]; } wait_sums[WAIT_SUMS];
static pthread_mutex_t wait_sums_lock = PTHREAD_MUTEX_INITIALIZER;
static void wait_sum_add(uint64_t block, uint64_t queue)
{
    uintptr_t bt[8] = { 0 }, fp = (uintptr_t)__builtin_frame_address(0), top = t_stack_top;
    for (int k = 0; k < 8 && fp + 16 <= top && !(fp & 7); ++k) {
        const uintptr_t *record = (const uintptr_t *)fp;
        bt[k] = record[1];
        if (record[0] <= fp) break;
        fp = record[0];
    }
    uint32_t tid = void_thread_id();
    pthread_mutex_lock(&wait_sums_lock);
    for (int i = 0; i < WAIT_SUMS; ++i) {
        struct wait_sum *w = &wait_sums[i];
        if (w->count && (w->tid != tid || w->reason != t_block_reason || memcmp(w->bt, bt, sizeof bt))) continue;
        if (!w->count) { w->tid = tid; w->reason = t_block_reason; memcpy(w->bt, bt, sizeof bt); }
        ++w->count; w->block += block; w->queue += queue;
        break;
    }
    pthread_mutex_unlock(&wait_sums_lock);
}
static void wait_sums_log(uintptr_t base)
{
    static struct wait_sum copy[WAIT_SUMS];
    pthread_mutex_lock(&wait_sums_lock);
    memcpy(copy, wait_sums, sizeof copy); memset(wait_sums, 0, sizeof wait_sums);
    pthread_mutex_unlock(&wait_sums_lock);
    for (int i = 0; i < WAIT_SUMS && copy[i].count; ++i) {
        const struct wait_sum *w = &copy[i];
        if (w->block + w->queue < 50000000ull) continue;
        char line[200]; int used = 0;
        for (int k = 0; k < 8 && w->bt[k]; ++k) used += snprintf(line + used, sizeof line - (size_t)used, " %llx", (unsigned long long)(w->bt[k] - base));
        line[used] = 0;
        void_log("[waits] thread %u %s x%u: block %.0f, queue %.0f;%s", w->tid, handoff_names[w->reason], w->count, w->block / 1e6, w->queue / 1e6, line);
    }
    static struct { uint32_t id; uint64_t cpu; } seen[64];
    char line[400]; int used = 0;
    pthread_mutex_lock(&threads_lock);
    for (struct void_thread *t = all_threads; t; t = t->next_thread) {
        struct timespec c;   /* the kernel's clock id of a thread; a finished thread only fails with EINVAL */
        if (!t->native_tid || clock_gettime((clockid_t)((~(unsigned)t->native_tid << 3) | 6u), &c)) continue;
        uint64_t cpu = (uint64_t)c.tv_sec * 1000000000ull + (uint64_t)c.tv_nsec;
        int k = 0;
        while (k < 63 && seen[k].id && seen[k].id != t->id) ++k;
        if (seen[k].id == t->id && cpu - seen[k].cpu > 10000000ull && used < (int)sizeof line - 24)
            used += snprintf(line + used, sizeof line - (size_t)used, " %u:%.0f", t->id, (cpu - seen[k].cpu) / 1e6);
        seen[k].id = t->id; seen[k].cpu = cpu;
    }
    pthread_mutex_unlock(&threads_lock);
    line[used] = 0;
    void_log("[waits] cpu ms by thread:%s", line);
}
/* After every Present, on the presenting thread, which owns the machine. */
void void_wait_trace_frame(uint32_t frame)
{
    if (!wait_trace_on()) return;
    static uint64_t last, last_cpu, last_queue, second; static unsigned logged;   /* at most 40 frames a second */
    struct timespec c; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c);
    uint64_t now = now_ns(), cpu = (uint64_t)c.tv_sec * 1000000000ull + (uint64_t)c.tv_nsec, queue = t_lock_wait_ns;
    uint64_t wall = last ? now - last : 0;
    unsigned count = __atomic_load_n(&wait_ring_count, __ATOMIC_RELAXED);
    if (now - second >= 1000000000ull) {
        second = now; logged = 0;
        Dl_info own; wait_sums_log(dladdr((void *)void_wait_trace_frame, &own) ? (uintptr_t)own.dli_fbase : 0);
    }
    if (wall >= 25000000ull && logged < 40) {
        ++logged;
        Dl_info self; uintptr_t base = dladdr((void *)void_wait_trace_frame, &self) ? (uintptr_t)self.dli_fbase : 0;
        void_log("[frame] %u: %.1f ms, present thread %u: cpu %.1f, machine queue %.1f; long waits %u", frame, wall / 1e6,
                 void_thread_id(), (cpu - last_cpu) / 1e6, (queue - last_queue) / 1e6, count);
        for (unsigned i = 0; i < count && i < WAIT_RING; ++i) {
            char line[400]; int used = 0; const struct wait_note *n = &wait_ring[i];
            for (int k = 0; k < WAIT_BT && n->bt[k]; ++k)
                used += snprintf(line + used, sizeof line - (size_t)used, " %llx", (unsigned long long)(n->bt[k] - base));
            line[used] = 0;
            void_log("[wait] thread %u %s: block %.1f, then queue %.1f;%s", n->tid, handoff_names[n->reason], n->block / 1e6, n->queue / 1e6, line);
        }
    }
    last = now; last_cpu = cpu; last_queue = queue;
    __atomic_store_n(&wait_ring_count, 0, __ATOMIC_RELAXED);
}

void void_blocking_end(void)
{
    void_thread *t = t_self;
    int trace = wait_trace_on();
    uint64_t woke = trace ? now_ns() : 0;
    __atomic_store_n(&t->acquiring, 1, __ATOMIC_RELAXED);
    machine_acquire();
    __atomic_store_n(&t->acquiring, 0, __ATOMIC_RELAXED);
    if (__builtin_expect(trace, 0) && t_block_start) {
        uint64_t limit = (uint64_t)trace * 1000000ull, end = now_ns();
        if (end - t_block_start >= limit) wait_note_add(woke - t_block_start, end - woke);
        wait_sum_add(woke - t_block_start, end - woke);
        t_block_start = 0;
    }
    __atomic_store_n(&t->parked_at, 0, __ATOMIC_RELEASE);
    void_regs_load(&t->regs);
}

static void suspend_checkpoint(void)
{
    void_thread *t = t_self;
    if (!t || !t->suspended) return;
    int owned = t_machine_owned;
    if (owned) {
        void_regs_save(&t->regs);
        machine_release(MACHINE_OTHER);
    }
    pthread_mutex_lock(&wait_lock);
    while (t->suspended) pthread_cond_wait(&wait_cond, &wait_lock);
    pthread_mutex_unlock(&wait_lock);
    if (owned) {
        machine_acquire();
        void_regs_load(&t->regs);
    }
}

/* The game's Bink thread (runnable 10BF4B10: the background movies of the map and of the menus) decodes with the machine
 * held, and RECOMP_YIELD_EVERY loop steps of a decoder are about 7 ms. On the map every frame has several hand-overs
 * between the game and the render thread, so one of them often had to wait that long and the frame took 30-58 ms. This
 * thread offers the machine after a shorter run of loop steps. BIOSHOCK_BINK_SLICE=<steps> (QA), 0 = the usual length. */
static __thread uint32_t t_yield_steps;
void void_bs2_bink_thread_start(void)
{
    const char *v = getenv("BIOSHOCK_BINK_SLICE");
    unsigned long steps = v ? strtoul(v, NULL, 0) : 4096;
    t_yield_steps = steps < RECOMP_YIELD_EVERY ? (uint32_t)steps : 0;
    void_log("[bink-slice] thread %u: %u loop steps (0 = the usual %u)", void_thread_id(), t_yield_steps, (unsigned)RECOMP_YIELD_EVERY);
    if (t_yield_steps) g_backedges = RECOMP_YIELD_EVERY - t_yield_steps;
}
/* The same thread asks BinkWait "is the next frame due?" in a loop without a pause (10BF4B40-10BF4C51), and it does so for
 * nearly the whole life of a movie. In the cutscene of the 15:45 save it held the machine 30 % of the time and queued for
 * it the rest, so the game and the render thread waited for it at every hand-over. Nap while the answer is "not yet".
 * BIOSHOCK_BINK_NAP=<microseconds> (QA), 0 = the original busy loop. */
void void_bs2_bink_idle(void)
{
    static int nap = -1; /* accessed only under the machine lock */
    if (!void_machine_is_owned()) return;
    if (nap < 0) {
        const char *v = getenv("BIOSHOCK_BINK_NAP");
        long us = v ? strtol(v, NULL, 0) : 1000;
        nap = us < 0 ? 0 : us > 20000 ? 20000 : (int)us;
        void_log("[bink-nap] waiting for the next movie frame: %d us", nap);
    }
    if (!nap) return;
    struct timespec delay = { 0, nap * 1000L };
    void_blocking_begin();
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
    void_blocking_end();
}
/* The Flash library turns shapes into triangles with ONE set of global variables and no lock (gameswf's tesselate: list
 * 119B88FC / 119B8900, path 119B8908, flags 119B88E0). In a load the main thread draws the letters of a new movie's fonts
 * with it (sub_10DA3A20) while the loading screen's thread builds its pictures. When the machine changed hands in between,
 * the second thread emptied the list of the first: SIGSEGV at guest 0x338 = element 29 of a list at 0 (weak phone,
 * 2026-12-24). sub_10D9DF50 is the only way in, so its first thread owns the variables until it leaves. Inside it only the
 * allocator is called, so the owner never waits for the one that waits here; still no wait is longer than 2 s.
 * All variables are accessed only under the machine lock. BIOSHOCK_TESS_LOCK=0 (QA) = as the original, 2 = the owner gives the
 * machine away for 1 ms inside, so that the threads do meet (test of the wait). */
static uint32_t tess_owner, tess_depth;
static int tess_lock = -1;
void void_bs2_tess_begin(void)
{
    if (tess_lock < 0) {
        const char *v = getenv("BIOSHOCK_TESS_LOCK");
        tess_lock = v ? atoi(v) : 1;
        void_log("[tess-lock] one thread at a time in the Flash tessellator: %s", tess_lock == 2 ? "on, test with naps" : tess_lock ? "on" : "off");
    }
    if (!tess_lock || !void_machine_is_owned()) return;
    const uint32_t me = void_thread_id();
    if (tess_owner && tess_owner != me) {
        static unsigned meetings;
        const uint32_t other = tess_owner;
        const uint64_t start = now_ns();
        while (tess_owner && now_ns() - start < 2000000000ull) {
            struct timespec delay = { 0, 100000 };
            void_blocking_begin();
            nanosleep(&delay, NULL);
            void_blocking_end();
        }
        if (++meetings <= 20 || tess_owner)
            void_log("[tess-lock] meeting %u: thread %u waited %.1f ms for thread %u%s", meetings, me,
                     (double)(now_ns() - start) / 1e6, other, tess_owner ? ", which did not leave" : "");
        if (tess_owner) tess_depth = 0;
    }
    tess_owner = me;
    ++tess_depth;
    if (tess_lock == 2) {
        struct timespec delay = { 0, 1000000 };
        void_blocking_begin();
        nanosleep(&delay, NULL);
        void_blocking_end();
    }
}
void void_bs2_tess_end(void)
{
    if (!tess_lock || !tess_owner || tess_owner != void_thread_id()) return;
    if (!--tess_depth) tess_owner = 0;
}
/* The movie tick (sub_10BF4C90) runs on the render thread and sleeps 5 ms whenever the Bink thread has no new frame, although it
 * then only keeps the old picture: up to 5 ms of every rendered frame between two movie frames. Do not wait there; where the
 * game really waits for the frame (loop, wait = 1) ask every 1 ms. BIOSHOCK_BINK_TICK=0 (QA) = the original sleeps. */
float void_bs2_bink_tick_sleep(float seconds, int wait)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("BIOSHOCK_BINK_TICK");
        on = !v || atoi(v) != 0;
        void_log("[bink-tick] no new movie frame: %s (the game sleeps %.1f ms)", on ? "keep the old picture at once" : "original sleep", seconds * 1000.0f);
    }
    return !on ? seconds : wait ? 0.001f : 0.0f;
}
static inline void yield_steps_reload(void)
{
    if (__builtin_expect(t_yield_steps != 0, 0) && g_backedges < RECOMP_YIELD_EVERY - t_yield_steps)
        g_backedges = RECOMP_YIELD_EVERY - t_yield_steps;
}

static int yield_reason(int reason)
{
    suspend_checkpoint();
    if (__builtin_expect(machine_stats_on(), 0) && t_self &&
        __atomic_load_n(&machine_holder, __ATOMIC_RELAXED) != t_self->id)
        __atomic_add_fetch(&machine_foreign_yields, 1, __ATOMIC_RELAXED);
    if (!machine_contended()) return 0;
    if (t_urgent && now_ns() - t_held_since < URGENT_SLICE_NS) return 0;
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("yield outside the guest machine");
    if (t_borrowing) {
        /* A loan is not a turn of the queue: return it, then wait for the parked ticket. */
        void_regs_save(&t->regs);
        machine_release(reason);
        machine_acquire();
        void_regs_load(&t->regs);
        return 1;
    }
    void_regs_save(&t->regs);
    pthread_mutex_lock(&mlock);
    /* Reserve our return before another thread can run. Releasing first lets
     * the next owner mistake a preempted yielding thread for no contender. */
    uint64_t ticket = ticket_next++;
    uint64_t start = now_ns();
    int stats = machine_stats_on();
    if (stats) machine_stat_add(start - t_hold_start, 0, 0, 1);
    if (d3d_gl_thread_release) d3d_gl_thread_release();
    t_machine_owned = 0;
    hold_mark(0);
    machine_holder = 0;
    if (stats) handoff_release(reason);
    serve_next_locked();
    const int direct = handover_direct();
    int borrowed = direct ? machine_wait_served(ticket) : machine_wait_turn_locked(ticket);
    if (stats) {
        if (direct) pthread_mutex_lock(&mlock);
        handoff_resume(); uint64_t resumed = now_ns(); machine_stat_add(0, resumed - start, 1, 0); t_hold_start = resumed;
        if (direct) pthread_mutex_unlock(&mlock);
    }
    __atomic_store_n(&machine_holder, t->id, __ATOMIC_RELAXED);
    t_held_since = now_ns();
    hold_mark(1);
    t_machine_owned = 1;
    t_lock_wait_ns += now_ns() - start;
    if (!direct) pthread_mutex_unlock(&mlock);
    if (borrowed) { t_borrowing = 1; void_regs_load(&t->regs); return 1; }
    pin_guest_thread();
    if (d3d_gl_thread_acquire) d3d_gl_thread_acquire();
    void_regs_load(&t->regs);
    return 1;
}

/* Set around a comparison (bioshock_offlock.c): nobody else may run between a copy and the original it is held against. */
__thread int void_no_loop_yield;
static void yield_hook(void) { if (void_no_loop_yield) return; yield_reason(MACHINE_BACKEDGE); yield_steps_reload(); }

/* Installed only for FMOD mode 2. TLS survives a machine handoff and counts
 * back-edge hook entries separately from actual queue/loan handoffs. */
static __thread uint64_t fmod_diag_yields, fmod_diag_handoffs;
static void fmod_diag_yield_hook(void)
{
    ++fmod_diag_yields;
    fmod_diag_handoffs += (unsigned)yield_reason(MACHINE_BACKEDGE);
}
void void_fmod_yield_diag_enable(void) { recomp_yield_hook = fmod_diag_yield_hook; }
void void_fmod_yield_diag_counts(uint64_t *yields, uint64_t *handoffs)
{ *yields = fmod_diag_yields; *handoffs = fmod_diag_handoffs; }

/* RECOMP_SPIN_WAIT back edges: the awaited guest thread needs the machine.
 * Hand it over when a thread waits for it; otherwise let a runnable thread on
 * this core run -- a woken worker shares the prime core and must first reach
 * its ticket, which it cannot do while this thread spins there. */
static void spin_hook(void)
{
    if (machine_contended()) yield_reason(MACHINE_PEEK_SPIN);
    else sched_yield();
}

/* Only PeekMessage polls are throttled; explicit guest spin/yield hooks stay intact. */
void void_machine_peek_poll(int dequeued)
{
    if (!recomp_spin_hook) return;
    if (!(void_machine_tune() & 1)) { recomp_spin_hook(); return; }
    if (dequeued) return;
    if (machine_contended()) { yield_reason(MACHINE_PEEK_SPIN); return; }
    static __thread uint64_t last_yield;
    uint64_t now = now_ns();
    if (now - last_yield >= 1000000ull) { last_yield = now; sched_yield(); }
}

/* A native call boundary that may block (DXVK can wait for the GPU while the
 * machine is held) hands the machine over first when an FMOD feeder waits:
 * its 93 ms output ring replays old PCM behind long main-thread holds. Other
 * waiters keep the loop/blocking hand-over, so ordinary calls cost one load. */
void void_machine_offer_audio(void)
{
    if (!__atomic_load_n(&audio_waiting, __ATOMIC_RELAXED)) return;
    void_thread *t = t_self;
    if (!t || t->depth <= 0 || !t_machine_owned) return;
    yield_reason(MACHINE_AUDIO_LOAN);
}

/* See "Loans" above. Call around a native wait that touches no guest state. */
void void_machine_lend_begin(void)
{
    void_thread *t = t_self;
    if (!urgent_enabled() || !t || t->depth <= 0 || !t_machine_owned || t_lending || t_borrowing) return;
    void_regs_save(&t->regs);
    pthread_mutex_lock(&mlock);
    if (machine_stats_on()) handoff_release(MACHINE_AUDIO_LOAN);
    loan_state = LOAN_OFFERED;
    loan_lender = t->id;
    if (urgent_waiter) {
        if (legacy_wake()) pthread_cond_broadcast(&mcond);
        else if (!handover_direct()) pthread_cond_signal(urgent_waiter->cond);
        else if (urgent_waiter->state == WAITER_ASLEEP) { urgent_waiter->state = WAITER_LOOK; machine_wake = &urgent_waiter->state; }
    }
    machine_unlock_and_wake();
    t_lending = 1;
}

void void_machine_lend_end(void)
{
    if (!t_lending) return;
    t_lending = 0;
    void_thread *t = t_self;
    pthread_mutex_lock(&mlock);
    while (loan_state == LOAN_TAKEN) pthread_cond_wait(&mcond, &mlock);
    if (machine_stats_on()) handoff_resume();
    loan_state = LOAN_NONE;
    machine_holder = t->id;
    pthread_mutex_unlock(&mlock);
    void_regs_load(&t->regs);
}

uint32_t void_thread_id(void) { return void_thread_self()->id; }
uint32_t void_get_last_error(void) { return void_thread_self()->last_error; }
void void_set_last_error(uint32_t e) { void_thread_self()->last_error = e; MEM32(void_thread_self()->tib + 0x34) = e; }

/* ---------------------------------------------------- guest call helpers */
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops)
{
    recomp_func_t fn = void_resolve(va);
    uint32_t entry_esp = g_esp, caller = g_cur_func;
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    for (int i = nargs; i > 0; --i) PUSH32(g_esp, args[i - 1]);
    PUSH32(g_esp, RECOMP_RETADDR);
    fn();
    uint32_t expected = stdcall_pops ? entry_esp : entry_esp - 4u * (uint32_t)nargs;
    /* A thread root has no guest caller; old FMOD workers return with plain RET. */
    int thread_cdecl = stdcall_pops == 2 && nargs == 1 && g_esp == entry_esp - 4u;
    if (g_esp != expected && !thread_cdecl) {
        void_log("[void] guest call %08X: ESP %08X, expected %08X (args %d, %s)", va, g_esp, expected, nargs,
            stdcall_pops ? "stdcall" : "cdecl");
        void_lift_trap(va, "guest callback stack imbalance");
    }
    g_esp = entry_esp;
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_cur_func = caller;
    return g_eax;
}

uint32_t void_call_guest_this(uint32_t va, uint32_t this_ptr, int nargs, const uint32_t *args)
{
    g_ecx = this_ptr;
    return void_call_guest(va, nargs, args, 1);
}

/* --------------------------------------------------------------- handles */
#define MAX_HANDLES 65536
static void_object *handles[MAX_HANDLES];
static uint32_t handle_access[MAX_HANDLES]; /* Named event opens may restrict rights. */
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t handle_hint;

void_object *void_object_new(int kind, size_t extra)
{
    void_object *o = (void_object *)calloc(1, sizeof *o + extra);
    if (!o) void_fatal("object allocation failed");
    o->kind = kind;
    o->refs = 1;
    if (extra) o->data = (void *)(o + 1);
    return o;
}

static int object_release(void_object *o)
{
    if (!o) return 0;
    pthread_mutex_lock(&handle_lock);
    int last = --o->refs == 0;
    pthread_mutex_unlock(&handle_lock);
    if (!last) return 0;
    int error = o->finish ? o->finish(o) : 0;
    if (o->destroy) o->destroy(o);
    free(o);
    return error;
}

void void_object_release(void_object *o) { (void)object_release(o); }

uint32_t void_handle_new(void_object *o)
{
    pthread_mutex_lock(&handle_lock);
    for (uint32_t n = 0; n < MAX_HANDLES; ++n) {
        uint32_t i = (handle_hint + n) % MAX_HANDLES;
        if (!i) continue;
        if (!handles[i]) {
            handles[i] = o;
            handle_access[i] = UINT32_MAX;
            handle_hint = i + 1;
            pthread_mutex_unlock(&handle_lock);
            return 0x1000u + 4u * i;
        }
    }
    pthread_mutex_unlock(&handle_lock);
    void_fatal("handle table full");
}

static uint32_t handle_index(uint32_t h)
{
    if (h < 0x1000u || (h & 3u)) return 0;
    uint32_t i = (h - 0x1000u) / 4u;
    return i < MAX_HANDLES ? i : 0;
}

void_object *void_handle_get(uint32_t h, int kind)
{
    if (h == 0xFFFFFFFEu) {           /* GetCurrentThread pseudo-handle */
        void_object *o = void_thread_self()->object;
        return (kind == VOID_OBJ_NONE || kind == VOID_OBJ_THREAD) ? o : NULL;
    }
    uint32_t i = handle_index(h);
    pthread_mutex_lock(&handle_lock);
    void_object *o = i ? handles[i] : NULL;
    pthread_mutex_unlock(&handle_lock);
    if (o && kind != VOID_OBJ_NONE && o->kind != kind) return NULL;
    return o;
}

/* The object behind a handle with a reference on it, taken in the lock section of the lookup. For everything that goes
 * on without the machine: a CloseHandle by another guest thread then only takes the handle away, as in Windows, and the
 * object is freed when the last user gives its reference back (object_release). `access`: the rights an event's handle
 * must carry. NULL: *error is the Win32 error. */
static void_object *handle_retain(uint32_t h, int kind, uint32_t access, uint32_t *error)
{
    void_object *self = h == 0xFFFFFFFEu ? void_thread_self()->object : NULL;   /* GetCurrentThread pseudo-handle */
    uint32_t i = handle_index(h);
    *error = ERROR_INVALID_HANDLE_;
    pthread_mutex_lock(&handle_lock);
    void_object *o = self ? self : i ? handles[i] : NULL;
    if (o && kind != VOID_OBJ_NONE && o->kind != kind) o = NULL;
    if (o && i && o->kind == VOID_OBJ_EVENT && (handle_access[i] & access) != access) {
        o = NULL;
        *error = ERROR_ACCESS_DENIED_;
    }
    if (o) ++o->refs;
    pthread_mutex_unlock(&handle_lock);
    return o;
}

int void_handle_close(uint32_t h)
{
    uint32_t i = handle_index(h);
    pthread_mutex_lock(&handle_lock);
    void_object *o = i ? handles[i] : NULL;
    if (o) handles[i] = NULL;
    pthread_mutex_unlock(&handle_lock);
    if (!o) return 0;
    int error = object_release(o);
    return error ? -error : 1;
}

uint32_t void_handle_dup(uint32_t h)
{
    uint32_t error;
    void_object *o = handle_retain(h, VOID_OBJ_NONE, 0, &error);   /* the new handle's reference */
    if (!o) return 0;
    uint32_t duplicate = void_handle_new(o);
    pthread_mutex_lock(&handle_lock);
    handle_access[handle_index(duplicate)] = handle_access[handle_index(h)];
    pthread_mutex_unlock(&handle_lock);
    return duplicate;
}

/* ---------------------------------------------------------------- waiting */
/* Threads blocked in wait_core, each with the objects it waits for. wait_cond
 * itself remains for the few direct predicate waits (thread start/resume,
 * FMOD's first metered wait) and for the legacy A/B policy. */
typedef struct object_waiter {
    struct object_waiter *next;
    pthread_cond_t *cond;
    void_object *const *objects;
    int count;
    int extra;                 /* also wakes for message-queue changes */
} object_waiter;
static object_waiter *object_waiters;   /* guarded by wait_lock */

/* wait_lock held: `o` changed state; wake the threads that wait for it. */
static void wake_object_waiters_locked(const void_object *o)
{
    if (legacy_wake()) { pthread_cond_broadcast(&wait_cond); return; }
    for (object_waiter *waiter = object_waiters; waiter; waiter = waiter->next) {
        for (int i = 0; i < waiter->count; ++i) {
            if (waiter->objects[i] == o) { pthread_cond_signal(waiter->cond); break; }
        }
    }
}

/* wait_lock held: a direct predicate changed (thread start/exit/resume). */
static void wake_predicate_waiters_locked(void)
{
    pthread_cond_broadcast(&wait_cond);
}

/* Timers share the wait lock. Waiters sleep until the earliest due timer;
 * no host timer thread or guest-memory access is needed during expiration. */
typedef struct { uint64_t due, period; int armed; } waitable_timer;
static void timer_update(void_object *o)
{
    waitable_timer *t = o->data;
    uint64_t now = now_ns();
    if (!t || !t->armed || o->signaled || now < t->due) return;
    o->signaled = 1;
    if (!t->period) t->armed = 0;
    else {
        uint64_t steps = (now - t->due) / t->period + 1;
        t->due = steps > (UINT64_MAX - t->due) / t->period ? UINT64_MAX : t->due + steps * t->period;
    }
}

static int object_ready(void_object *o, uint32_t tid)
{
    switch (o->kind) {
    case VOID_OBJ_TIMER:
        timer_update(o);
        return o->signaled;
    case VOID_OBJ_EVENT: case VOID_OBJ_THREAD: case VOID_OBJ_PROCESS:
        return o->signaled;
    case VOID_OBJ_SEMAPHORE:
        return o->count > 0;
    case VOID_OBJ_MUTEX:
        return o->owner == 0 || o->owner == tid;
    default:
        return 1;                     /* files and others: always signaled */
    }
}

static void object_consume(void_object *o, uint32_t tid)
{
    switch (o->kind) {
    case VOID_OBJ_EVENT: case VOID_OBJ_TIMER:
        if (!o->manual_reset) {
            o->signaled = 0;
            if (o->pulse_claimed < o->pulse_generation) ++o->pulse_claimed;
        }
        break;
    case VOID_OBJ_SEMAPHORE:
        --o->count;
        break;
    case VOID_OBJ_MUTEX:
        o->owner = tid;
        ++o->recursion;
        break;
    default:
        break;
    }
}

void void_object_signal(void_object *o)
{
    pthread_mutex_lock(&wait_lock);
    o->signaled = 1;
    wake_object_waiters_locked(o);
    pthread_mutex_unlock(&wait_lock);
}

/* A posted message: only MsgWaitForMultipleObjects-style waits (with an extra
 * wake condition) can be satisfied by it. */
void void_wait_broadcast(void)
{
    pthread_mutex_lock(&wait_lock);
    if (legacy_wake()) pthread_cond_broadcast(&wait_cond);
    else for (object_waiter *waiter = object_waiters; waiter; waiter = waiter->next)
        if (waiter->extra) pthread_cond_signal(waiter->cond);
    pthread_mutex_unlock(&wait_lock);
}

/* Optional extra wake condition (MsgWaitForMultipleObjects: queued input). */
typedef int (*void_wait_extra)(void *);

/* The caller holds a reference on every object: the wait gives the machine away, and other guest threads close handles
 * in the meantime. */
static uint32_t wait_core(int count, void_object **objects, int wait_all, uint32_t timeout,
    void_wait_extra extra, void *extra_arg)
{
    uint32_t tid = void_thread_self()->id;
    const uint64_t deadline = timeout == INFINITE_ ? UINT64_MAX : now_ns() + timeout * 1000000ull;
    /* The machine is released only when the wait really has to sleep: a wait
     * satisfied at once returns as on Windows, without handing the machine to
     * the next ticket (which on the shared prime core preempted this thread
     * for that holder's whole slice: the RMX3851 main thread spent 56 % of its
     * time runnable outside the machine). FMOD's first wait keeps the old
     * order because CreateThread waits for it (first_wait); the QA flag
     * BIOSHOCK_WAIT_RELEASE_FIRST=1 restores the old order everywhere. */
    int blocking = timeout != 0, released = 0;
    void_thread *waiter_thread = void_thread_self();
    if (blocking && (wait_release_first() || (BS2_BS1_MATCH(waiter_thread->start, 0x10E4B2C6u) && !waiter_thread->first_wait))) {
        void_blocking_begin_reason(MACHINE_OBJECT_WAIT);
        released = 1;
    }
    pthread_mutex_lock(&wait_lock);
    object_waiter self = { object_waiters, legacy_wake() || !t_self ? &wait_cond : &t_self->object_cond,
                           objects, count, extra != NULL };
    object_waiters = &self;
    uint64_t pulses[64];
    for (int i = 0; i < count; ++i)
        pulses[i] = objects[i]->kind == VOID_OBJ_EVENT ? objects[i]->pulse_generation : 0;
    uint32_t result = WAIT_TIMEOUT_;
    for (;;) {
        if (wait_all) {
            int all = 1;
            for (int i = 0; i < count; ++i) {
                int pulsed = objects[i]->kind == VOID_OBJ_EVENT && objects[i]->pulse_generation != pulses[i] &&
                (objects[i]->manual_reset || objects[i]->pulse_claimed < objects[i]->pulse_generation);
                if (!pulsed && !object_ready(objects[i], tid)) { all = 0; break; }
            }
            if (all) {
                for (int i = 0; i < count; ++i) object_consume(objects[i], tid);
                result = WAIT_OBJECT_0_;
                break;
            }
        } else {
            int hit = -1;
            for (int i = 0; i < count; ++i) {
                int pulsed = objects[i]->kind == VOID_OBJ_EVENT && objects[i]->pulse_generation != pulses[i] &&
                (objects[i]->manual_reset || objects[i]->pulse_claimed < objects[i]->pulse_generation);
                if (pulsed || object_ready(objects[i], tid)) { hit = i; break; }
            }
            if (hit >= 0) {
                object_consume(objects[hit], tid);
                result = WAIT_OBJECT_0_ + (uint32_t)hit;
                break;
            }
        }
        if (extra && extra(extra_arg)) { result = WAIT_OBJECT_0_ + (uint32_t)count; break; }
        if (!timeout) break;
        if (!released) {
            /* About to sleep: release the machine first. void_blocking_begin may
             * itself take wait_lock, so drop it; the registration stays and the
             * conditions are checked again before sleeping. */
            pthread_mutex_unlock(&wait_lock);
            void_blocking_begin_reason(MACHINE_OBJECT_WAIT);
            released = 1;
            pthread_mutex_lock(&wait_lock);
            continue;
        }
        uint64_t wake_ns = deadline;
        int timer_wake = 0;
        for (int i = 0; i < count; ++i) if (objects[i]->kind == VOID_OBJ_TIMER && !objects[i]->signaled) {
            waitable_timer *timer = objects[i]->data;
            if (!timer || !timer->armed) continue;
            /* due counts on now_ns too. Not earlier than now: a wait for all sees a due timer behind an unset event again and
             * again, and must still come to its own deadline. */
            const uint64_t now = now_ns(), at = timer->due > now ? timer->due : now;
            if (at < wake_ns) { wake_ns = at; timer_wake = 1; }
        }
        const struct timespec wake = monotonic_at(wake_ns);
        int rc = timeout == INFINITE_ && !timer_wake ? pthread_cond_wait(self.cond, &wait_lock)
                                                    : pthread_cond_timedwait(self.cond, &wait_lock, &wake);
        if (rc == ETIMEDOUT && !timer_wake) {
            result = WAIT_TIMEOUT_;
            /* One last check: a signal may have raced the timeout. */
            timeout = 0;
        }
    }
    for (object_waiter **link = &object_waiters; *link; link = &(*link)->next)
        if (*link == &self) { *link = self.next; break; }
    pthread_mutex_unlock(&wait_lock);
    if (released) void_blocking_end();
    return result;
}

static void objects_release(void_object **objects, int count)
{
    for (int i = 0; i < count; ++i) void_object_release(objects[i]);
}

/* References on the objects of a wait: all of them, or none, the Win32 error and the index of the handle at fault. */
static int objects_retain(void_object **objects, const uint32_t *hs, int count, uint32_t *error)
{
    for (int i = 0; i < count; ++i)
        if (!(objects[i] = handle_retain(hs[i], VOID_OBJ_NONE, 0x100000u, error))) {     /* SYNCHRONIZE */
            objects_release(objects, i);
            return i;
        }
    return count;
}

static uint32_t unreal_wait_handles[32], unreal_wait_signals[32], unreal_wait_count;

uint32_t void_wait(int count, const uint32_t *hs, int wait_all, uint32_t timeout)
{
    void_object *objects[64];
    if (count <= 0 || count > 64) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    uint32_t caller = g_cur_func;
    int trace = t_self && BS2_BS1_MATCH(t_self->start, 0x180124D0u) ? 1 : BS2_BS1_MATCH(caller, 0x1800C140u) ? 2 : BS2_BS1_MATCH(caller, 0x10953D60u) ? 3 : 0;
    static unsigned trace_counts[4];
    if (trace && trace_counts[trace]++ < 40)
        void_log("[bink-wait] begin kind=%d tid=%u caller=%08X handle=%08X timeout=%u", trace, void_thread_id(), caller, hs[0], timeout);
    if (trace == 3) {
        uint32_t i = 0;
        while (i < unreal_wait_count && unreal_wait_handles[i] != hs[0]) ++i;
        if (i == unreal_wait_count && unreal_wait_count < 32) unreal_wait_handles[unreal_wait_count++] = hs[0];
        VLOG("[unreal-event] wait tid=%u handle=%08X slot=%u", void_thread_id(), hs[0], i);
    }
    uint32_t error;
    int held = objects_retain(objects, hs, count, &error);
    if (held < count) {
        if (error == ERROR_INVALID_HANDLE_) void_log("[void] wait on invalid handle %08X (caller %08X)", hs[held], g_cur_func);
        void_set_last_error(error);
        return WAIT_FAILED_;
    }
    if (BS2_BS1_MATCH(caller, 0x1800CA20u)) {
        static unsigned pause_waits;
        if (pause_waits++ < 40)
            void_log("[bink-pause] wait tid=%u handle=%08X kind=%d owner=%u recursion=%d signaled=%d",
                void_thread_id(), hs[0], objects[0]->kind, objects[0]->owner, objects[0]->recursion, objects[0]->signaled);
    }
    uint32_t result = wait_core(count, objects, wait_all, timeout, NULL, NULL);
    objects_release(objects, count);          /* with the machine again */
    if (trace && trace_counts[trace] <= 40)
        void_log("[bink-wait] end kind=%d tid=%u caller=%08X handle=%08X result=%08X", trace, void_thread_id(), caller, hs[0], result);
    return result;
}

uint32_t void_wait_extra_cond(int count, const uint32_t *hs, uint32_t timeout, int (*extra)(void *), void *arg)
{
    void_object *objects[64];
    if (count < 0 || count > 63) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    uint32_t error;
    if (objects_retain(objects, hs, count, &error) < count) { void_set_last_error(error); return WAIT_FAILED_; }
    uint32_t result = wait_core(count, objects, 0, timeout, extra, arg);
    objects_release(objects, count);
    return result;
}

/* ------------------------------------------------------------- kernel32 */
#define K32 "kernel32.dll"

WINAPI_EXPORT(K32, GetLastError, 0) { return void_get_last_error(); }
WINAPI_EXPORT(K32, SetLastError, 1) { void_set_last_error(ARG(0)); return 0; }
WINAPI_EXPORT(K32, GetCurrentThreadId, 0) { return void_thread_id(); }
WINAPI_EXPORT(K32, GetCurrentThread, 0) { return 0xFFFFFFFEu; }
WINAPI_EXPORT(K32, GetCurrentProcess, 0) { return 0xFFFFFFFFu; }
WINAPI_EXPORT(K32, GetCurrentProcessId, 0) { return 0x100u; }

WINAPI_EXPORT(K32, TlsAlloc, 0)
{
    pthread_mutex_lock(&tls_lock);
    for (uint32_t i = 0; i < TLS_SLOTS; ++i) {
        if (!tls_used[i]) {
            tls_used[i] = 1;
            pthread_mutex_unlock(&tls_lock);
            tls_clear_everywhere(i);
            return i;
        }
    }
    pthread_mutex_unlock(&tls_lock);
    return 0xFFFFFFFFu;              /* TLS_OUT_OF_INDEXES */
}

WINAPI_EXPORT(K32, TlsFree, 1)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS || !tls_used[i]) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    tls_clear_everywhere(i);
    tls_used[i] = 0;
    return 1;
}

WINAPI_EXPORT(K32, TlsGetValue, 1)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    void_set_last_error(0);
    return void_thread_self()->tls[i];
}

WINAPI_EXPORT(K32, TlsSetValue, 2)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    void_thread *t = void_thread_self();
    t->tls[i] = ARG(1);
    if (i < 64) MEM32(t->tib + 0xE10 + 4 * i) = ARG(1);
    return 1;
}

/* Critical sections live in guest memory; contention waits on a generation
 * counter so an unlock between the owner check and the wait is never lost.
 * cs_waiters counts threads parked on it: a waiter registers while it still
 * holds the machine and only then lets it go, and a release runs on the
 * machine too, so a release that sees no waiters skips the wake-up (the
 * game's CRT takes a few thousand uncontended sections a frame). */
static pthread_mutex_t cs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cs_cond = PTHREAD_COND_INITIALIZER;
static uint64_t cs_generation;
static uint32_t cs_waiters;
/* Waiters parked on the shared cs_cond (BIOSHOCK_LEGACY_WAKE=1 or a thread without guest state): a release
 * broadcasts it only for them. bionic's pthread_cond_broadcast always makes a futex system call, and while any
 * thread waited on any section every release of every section paid one (8 % of the game thread in level loads,
 * where the loading tick leaves its sections thousands of times a second). */
static uint32_t cs_legacy_waiters;   /* guarded by cs_lock */
/* Contended EnterCriticalSection waiters, each woken only by a release of its
 * own critical section (cs_cond/cs_generation remain for the legacy policy). */
typedef struct cs_waiter {
    struct cs_waiter *next;
    uint32_t cs;
    pthread_cond_t *cond;
    int released;        /* 2: cs_leave made this thread the owner */
    uint32_t tid;
} cs_waiter;
static cs_waiter *cs_waiter_list;   /* guarded by cs_lock */

static uint32_t cs_effective_spin(uint32_t spin)
{
    return sysconf(_SC_NPROCESSORS_CONF) > 1 ? spin : 0;
}

static void cs_init(uint32_t cs, uint32_t spin)
{
    MEM32(cs + 0) = 0xFFFFFFFFu;     /* DebugInfo: none, as Windows 8+ leaves it */
    MEM32(cs + 4) = 0xFFFFFFFFu;     /* LockCount: free */
    MEM32(cs + 8) = 0;               /* RecursionCount */
    MEM32(cs + 12) = 0;              /* OwningThread */
    MEM32(cs + 16) = 0;              /* LockSemaphore */
    MEM32(cs + 20) = cs_effective_spin(spin); /* SpinCount */
}

WINAPI_EXPORT(K32, InitializeCriticalSection, 1) { cs_init(ARG(0), 0); return 0; }
WINAPI_EXPORT(K32, InitializeCriticalSectionAndSpinCount, 2) { cs_init(ARG(0), ARG(1)); return 1; }
WINAPI_EXPORT(K32, SetCriticalSectionSpinCount, 2)
{
    uint32_t cs = ARG(0);
    if (!void_vm_writable(cs, 24)) void_lift_trap(cs, "invalid critical-section storage");
    uint32_t previous = MEM32(cs + 20);
    /* Only one guest runs at a time; cs_enter parks to let the owner progress. */
    MEM32(cs + 20) = cs_effective_spin(ARG(1));
    return previous;
}
WINAPI_EXPORT(K32, DeleteCriticalSection, 1) { MEM32(ARG(0) + 12) = 0; MEM32(ARG(0) + 8) = 0; return 0; }

static void cs_enter(uint32_t cs)
{
    uint32_t tid = void_thread_id();
    for (;;) {
        uint32_t owner = MEM32(cs + 12);
        if (!owner) {
            MEM32(cs + 12) = tid;
            MEM32(cs + 8) = 1;
            MEM32(cs + 4) = 0;
            return;
        }
        if (owner == tid) {
            MEM32(cs + 8) += 1;
            MEM32(cs + 4) += 1;
            return;
        }
        /* Registered while this thread still holds the machine, so the owner
         * cannot leave before the registration is visible. */
        pthread_mutex_lock(&cs_lock);
        uint64_t seen = cs_generation;
        cs_waiter self = { cs_waiter_list, cs, legacy_wake() || !t_self ? &cs_cond : &t_self->cs_cond_self, 0, tid };
        cs_waiter_list = &self;
        if (self.cond == &cs_cond) ++cs_legacy_waiters;
        __atomic_add_fetch(&cs_waiters, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&cs_lock);
        void_blocking_begin_reason(MACHINE_CRITICAL_SECTION);
        pthread_mutex_lock(&cs_lock);
        if (self.cond == &cs_cond) while (cs_generation == seen) pthread_cond_wait(&cs_cond, &cs_lock);
        else while (!self.released) pthread_cond_wait(self.cond, &cs_lock);
        for (cs_waiter **link = &cs_waiter_list; *link; link = &(*link)->next)
            if (*link == &self) { *link = self.next; break; }
        if (self.cond == &cs_cond) --cs_legacy_waiters;
        __atomic_sub_fetch(&cs_waiters, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&cs_lock);
        void_blocking_end();
        if (self.released == 2) return;   /* cs_leave handed the section to this thread */
    }
}

/* For the line about a sound gap (wasapi.c): what guest thread `id` waits for, and the owner of its critical section. */
void void_log_thread_wait(const char *tag, uint32_t id)
{
    static const char *const names[MACHINE_REASON_COUNT] = { "back-edge", "peek", "sleep 0", "SetEvent / PulseEvent", "ResetEvent",
        "semaphore", "object", "critical section", "present", "audio loan", "other (sleep, file, host call)" };
    for (int step = 0; step < 3 && id; ++step) {
        uint32_t cs = 0, owner = 0;
        pthread_mutex_lock(&cs_lock);
        for (cs_waiter *waiter = cs_waiter_list; waiter; waiter = waiter->next)
            if (waiter->tid == id) { cs = waiter->cs; owner = MEM32(cs + 12); }
        pthread_mutex_unlock(&cs_lock);
        pthread_mutex_lock(&threads_lock);
        void_thread *t = all_threads;
        while (t && t->id != id) t = t->next_thread;
        if (t) {
            uint64_t at = __atomic_load_n(&t->parked_at, __ATOMIC_ACQUIRE);
            int reason = t->parked_reason, queued = __atomic_load_n(&t->acquiring, __ATOMIC_RELAXED);
            const char *import = void_thunk_name(t->regs.cur);
            char stack[160]; int used = 0; stack[0] = 0;
            uint32_t esp = t->regs.esp;
            for (unsigned i = 0, found = 0; i < 160 && found < 10 && esp >= t->stack_lo && esp + 4 * i + 4 <= t->stack_hi; ++i) {
                uint32_t word = MEM32(esp + 4 * i);
                if (word < 0x10900000u || word >= 0x11400000u || !void_vm_readable(word - 6, 6)) continue;
                if (MEM8(word - 5) != 0xE8 && MEM8(word - 2) != 0xFF && MEM8(word - 3) != 0xFF && MEM8(word - 6) != 0xFF) continue;
                used += snprintf(stack + used, sizeof stack - (size_t)used, " %08X", word); ++found;
            }
            /* What the kernel says: S = asleep, R = runnable; a long run delay with R = no core for it. */
            char path[64], text[512], kernel[200] = ""; FILE *f; size_t n = 0;
            snprintf(path, sizeof path, "/proc/self/task/%d/stat", (int)t->native_tid);
            if ((f = fopen(path, "r"))) { n = fread(text, 1, sizeof text - 1, f); fclose(f); }
            text[n] = 0;
            char *at_state = strrchr(text, ')'); int cpu = -1; char state = '?';
            if (at_state && at_state[1]) {
                state = at_state[2]; char *field = at_state + 2;
                for (int i = 3; i < 39 && field; ++i) { field = strchr(field, ' '); if (field) ++field; }
                if (field) cpu = atoi(field);
            }
            n = 0; snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", (int)t->native_tid);
            if ((f = fopen(path, "r"))) { n = fread(text, 1, sizeof text - 1, f); fclose(f); }
            text[n] = 0; if (n && text[n - 1] == '\n') text[n - 1] = 0;
            snprintf(kernel, sizeof kernel, "%c on cpu %d, schedstat %s", state, cpu, text);
            char object[120] = "no object wait";
            pthread_mutex_lock(&wait_lock);
            for (object_waiter *waiter = object_waiters; waiter; waiter = waiter->next)
                if (waiter->cond == &t->object_cond && waiter->count > 0)
                    snprintf(object, sizeof object, "%d object(s), first: kind %d signaled %d pulses %llu", waiter->count, waiter->objects[0]->kind,
                             waiter->objects[0]->signaled, (unsigned long long)waiter->objects[0]->pulse_generation);
            pthread_mutex_unlock(&wait_lock);
            void_log("%s thread %u: kernel %s; %s", tag, id, kernel, object);
            void_log("%s thread %u (start %08X): %s for %.1f ms, reason %s, in %08X%s%s, section %08X of thread %u%s; stack%s", tag, id, t->start,
                     at ? "away" : "holds the machine or runs", at ? (now_ns() - at) / 1e6 : 0.0,
                     reason >= 0 && reason < MACHINE_REASON_COUNT ? names[reason] : "?", t->regs.cur, import ? " " : "", import ? import : "",
                     cs, owner, queued ? ", queued for the machine" : "", stack);
        }
        pthread_mutex_unlock(&threads_lock);
        id = owner;
    }
}

static void cs_leave(uint32_t cs)
{
    uint32_t tid = void_thread_id();
    if (MEM32(cs + 12) != tid) {
        void_log("[void] LeaveCriticalSection(%08X) by non-owner %u (owner %u, caller %08X)",
            cs, tid, MEM32(cs + 12), g_cur_func);
        return;
    }
    if (--MEM32(cs + 8) == 0) {
        MEM32(cs + 12) = 0;
        MEM32(cs + 4) = 0xFFFFFFFFu;
        if (__atomic_load_n(&cs_waiters, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&cs_lock);
            ++cs_generation;
            if (cs_legacy_waiters) pthread_cond_broadcast(&cs_cond);   /* legacy-policy waiters */
            /* The section goes straight to the thread that has waited longest. Waking every waiter and freeing it
             * let the releasing thread, which still holds the machine, take it back before any of them ran: the
             * game's loading tick (10AC9850, polled in a loop by 10ACA120) leaves and re-enters its section
             * thousands of times a second while the streaming thread waits for it, and a level change at high
             * texture detail took 5-6.5 minutes on the POCO with that thread re-parking ~50 % of its time
             * (2026-11-25). Windows threads on other cores get in between; one machine needs the hand-over. */
            cs_waiter *oldest = NULL;
            for (cs_waiter *waiter = cs_waiter_list; waiter; waiter = waiter->next)
                if (waiter->cs == cs && waiter->cond != &cs_cond && !waiter->released) oldest = waiter;
            if (oldest) {
                MEM32(cs + 12) = oldest->tid;
                MEM32(cs + 8) = 1;
                MEM32(cs + 4) = 0;
                oldest->released = 2;
                pthread_cond_signal(oldest->cond);
            }
            pthread_mutex_unlock(&cs_lock);
        }
    } else {
        MEM32(cs + 4) -= 1;
    }
}

WINAPI_EXPORT(K32, EnterCriticalSection, 1) { cs_enter(ARG(0)); return 0; }
WINAPI_EXPORT(K32, LeaveCriticalSection, 1) { cs_leave(ARG(0)); return 0; }
WINAPI_EXPORT(K32, TryEnterCriticalSection, 1)
{
    uint32_t cs = ARG(0), tid = void_thread_id(), owner = MEM32(cs + 12);
    if (owner && owner != tid) return 0;
    cs_enter(cs);
    return 1;
}

/* Interlocked operations run under the machine lock: plain arithmetic is
 * already atomic with respect to every other guest thread. */
WINAPI_EXPORT(K32, InterlockedIncrement, 1) { return ++MEM32(ARG(0)); }
WINAPI_EXPORT(K32, InterlockedDecrement, 1) { return --MEM32(ARG(0)); }
WINAPI_EXPORT(K32, InterlockedExchange, 2) { uint32_t old = MEM32(ARG(0)); MEM32(ARG(0)) = ARG(1); return old; }
WINAPI_EXPORT(K32, InterlockedExchangeAdd, 2) { uint32_t old = MEM32(ARG(0)); MEM32(ARG(0)) = old + ARG(1); return old; }
WINAPI_EXPORT(K32, InterlockedCompareExchange, 3)
{
    uint32_t old = MEM32(ARG(0));
    if (old == ARG(2)) MEM32(ARG(0)) = ARG(1);
    return old;
}

/* Events, mutexes, semaphores. Names are accepted and ignored except for
 * the single-instance mutex the launcher creates, which is process-local. */
uint32_t void_event_create(int manual, int initial)
{
    void_object *o = void_object_new(VOID_OBJ_EVENT, 0);
    o->manual_reset = manual;
    o->signaled = initial;
    return void_handle_new(o);
}

typedef struct named_event {
    char *name;
    void_object *object;
    struct named_event *next;
} named_event;
static named_event *named_events;
static pthread_mutex_t event_names_lock = PTHREAD_MUTEX_INITIALIZER;

static void named_event_destroy(void_object *object)
{
    named_event *entry = object->data;
    pthread_mutex_lock(&event_names_lock);
    named_event **link = &named_events;
    while (*link && *link != entry) link = &(*link)->next;
    if (*link) *link = entry->next;
    pthread_mutex_unlock(&event_names_lock);
    free(entry->name); free(entry);
}

static char *event_name(uint32_t address, int wide, uint32_t *error)
{
    *error = 0;
    if (!address) return NULL;
    unsigned width = wide ? 2 : 1;
    for (uint32_t i = 0; i <= 32767; ++i) {
        uint64_t at = (uint64_t)address + (uint64_t)i * width;
        if (at + width > 0x100000000ull || !void_vm_readable((uint32_t)at, width)) { *error = 998; return NULL; }
        if (wide ? !MEM16((uint32_t)at) : !MEM8((uint32_t)at)) {
            char *name = wide ? void_wstr_utf8(address) : void_astr_utf8(address);
            if (!name) { *error = ERROR_NOT_ENOUGH_MEMORY_; return NULL; }
            /* Local\\X and X identify the same virtual session object. */
            if (!strncmp(name, "Local\\", 6)) memmove(name, name + 6, strlen(name + 6) + 1);
            return name;
        }
    }
    *error = 206; return NULL;
}

static uint32_t event_named_api(int wide, int create)
{
    uint32_t previous_error = void_get_last_error();
    uint32_t error, access = create ? 0x1F0003u : ARG(0);
    char *name = event_name(ARG(create ? 3 : 2), wide, &error);
    if (error) { void_set_last_error(error); return 0; }
    if (!name || !*name) {
        int null_name = !name;
        free(name);
        if (!create) { void_set_last_error(null_name ? ERROR_INVALID_PARAMETER_ : ERROR_INVALID_HANDLE_); return 0; }
        uint32_t event = void_event_create(ARG(1) != 0, ARG(2) != 0);
        void_set_last_error(0); return event;
    }
    if (access == 0x02000000u || access == 0x10000000u) access = 0x1F0003u;
    if (access & ~0x1F0003u) { free(name); void_set_last_error(ERROR_ACCESS_DENIED_); return 0; }
    /* shortcut: This namespace contains events owned by this process only.
     * Cross-type collisions and external/global IPC are not modeled; add a
     * shared namespace only when an actual consumer requires those objects. */
    pthread_mutex_lock(&event_names_lock);
    void_object *object = NULL;
    for (named_event *entry = named_events; entry; entry = entry->next) {
        if (strcmp(entry->name, name)) continue;
        pthread_mutex_lock(&handle_lock);
        if (entry->object->refs > 0) { object = entry->object; ++object->refs; }
        pthread_mutex_unlock(&handle_lock);
        if (object) break;
    }
    uint32_t handle;
    if (object) {
        pthread_mutex_unlock(&event_names_lock);
        free(name); handle = void_handle_new(object);
        error = create ? 183u : previous_error; /* ERROR_ALREADY_EXISTS; Open preserves LastError. */
    } else if (!create) {
        pthread_mutex_unlock(&event_names_lock); free(name);
        void_set_last_error(ERROR_FILE_NOT_FOUND_); return 0;
    } else {
        handle = void_event_create(ARG(1) != 0, ARG(2) != 0);
        object = void_handle_get(handle, VOID_OBJ_EVENT);
        named_event *entry = calloc(1, sizeof *entry);
        if (!entry) void_fatal("named event allocation failed");
        entry->name = name; entry->object = object; entry->next = named_events;
        named_events = entry; object->data = entry; object->destroy = named_event_destroy;
        pthread_mutex_unlock(&event_names_lock); error = 0;
    }
    pthread_mutex_lock(&handle_lock);
    handle_access[handle_index(handle)] = access;
    pthread_mutex_unlock(&handle_lock);
    void_set_last_error(error); return handle;
}
WINAPI_EXPORT(K32, CreateEventA, 4) { return event_named_api(0, 1); }
WINAPI_EXPORT(K32, CreateEventW, 4) { return event_named_api(1, 1); }
WINAPI_EXPORT(K32, OpenEventA, 3) { return event_named_api(0, 0); }
WINAPI_EXPORT(K32, OpenEventW, 3) { return event_named_api(1, 0); }

/* Bit1-only cumulative diagnostics. Calls/notifications are guarded by wait_lock;
 * yields count completed machine handoffs, including a returned audio loan.
 * Woken counts notified registrations, not successful wait completions (an
 * auto-reset signal may notify N registrations but satisfy only one).
 * Invalid/access-denied calls return before accounting, as before. */
static struct {
    uint64_t set, reset, pulse, yields, skipped, woken, report_ns;
} event_tune_stats;

/* wait_lock held; activity-driven, at most one line per ten seconds. */
static void event_tune_report_locked(void)
{
    uint64_t now = now_ns();
    if (!event_tune_stats.report_ns) event_tune_stats.report_ns = now;
    if (now - event_tune_stats.report_ns < 10000000000ull) return;
    event_tune_stats.report_ns = now;
    void_log("[machine-tune] events set=%llu reset=%llu pulse=%llu yield=%llu skipped=%llu woken=%llu",
        (unsigned long long)event_tune_stats.set, (unsigned long long)event_tune_stats.reset,
        (unsigned long long)event_tune_stats.pulse, (unsigned long long)event_tune_stats.yields,
        (unsigned long long)event_tune_stats.skipped, (unsigned long long)event_tune_stats.woken);
}

static uint32_t event_op(uint32_t h, int op, int guest_handoff)
{
    uint32_t error;
    void_object *o = handle_retain(h, VOID_OBJ_EVENT, 2, &error);   /* EVENT_MODIFY_STATE */
    if (!o) { void_set_last_error(error); return 0; }
    for (uint32_t i = 0; i < unreal_wait_count; ++i) {
        if (unreal_wait_handles[i] == h && unreal_wait_signals[i]++ < 64)
            VLOG("[unreal-event] op=%d tid=%u handle=%08X slot=%u caller=%08X", op, void_thread_id(), h, i, g_cur_func);
    }
    pthread_mutex_lock(&wait_lock);
    int tune = void_machine_tune() & 2;
    int matched = 0;
    if (tune) {
        if (op == 1) ++event_tune_stats.set;
        else if (op == 0) ++event_tune_stats.reset;
        else ++event_tune_stats.pulse;
        if (op == 0 && !o->signaled) {
            event_tune_report_locked();
            pthread_mutex_unlock(&wait_lock);
            void_object_release(o);
            return 1;
        }
        for (object_waiter *w = object_waiters; w; w = w->next)
            for (int i = 0; i < w->count; ++i) if (w->objects[i] == o) { ++matched; break; }
        event_tune_stats.woken += (uint64_t)matched;
    }
    int wakes = op != 0 && (op != 1 || !o->signaled);
    if (op == 1) { o->signaled = 1; wake_object_waiters_locked(o); }
    else if (op == 0) {
        if (o->signaled) ++o->pulse_generation;
        o->signaled = 0;
        wake_object_waiters_locked(o);
    }
    else { o->signaled = 0; ++o->pulse_generation; wake_object_waiters_locked(o); }
    pthread_mutex_unlock(&wait_lock);
    void_object_release(o);
    /* A notified guest may run before the setter's next instruction. Keep
     * host-internal notifications inside their serialized host operation. */
    if (tune) {
        int eligible = guest_handoff && wakes && void_machine_is_owned() && machine_contended();
        int yielded = eligible && matched ? yield_reason(MACHINE_SET_PULSE) : 0;
        pthread_mutex_lock(&wait_lock);
        event_tune_stats.yields += (uint64_t)yielded;
        event_tune_stats.skipped += (uint64_t)(eligible && !matched);
        event_tune_report_locked();
        pthread_mutex_unlock(&wait_lock);
    } else if (guest_handoff && wakes && void_machine_is_owned() && machine_contended()) yield_reason(MACHINE_SET_PULSE);
    return 1;
}

uint32_t void_event_op(uint32_t h, int op) { return event_op(h, op, 0); }

WINAPI_EXPORT(K32, SetEvent, 1) { return event_op(ARG(0), 1, 1); }
WINAPI_EXPORT(K32, ResetEvent, 1) { return void_event_op(ARG(0), 0); }
WINAPI_EXPORT(K32, PulseEvent, 1) { return event_op(ARG(0), 2, 1); }

static uint32_t create_mutex(int initial_owner)
{
    void_object *o = void_object_new(VOID_OBJ_MUTEX, 0);
    if (initial_owner) { o->owner = void_thread_id(); o->recursion = 1; }
    void_set_last_error(0);
    return void_handle_new(o);
}

WINAPI_EXPORT(K32, CreateMutexA, 3) { return create_mutex(ARG(1) != 0); }
WINAPI_EXPORT(K32, CreateMutexW, 3) { return create_mutex(ARG(1) != 0); }
WINAPI_EXPORT(K32, ReleaseMutex, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_MUTEX);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (t_self && BS2_BS1_MATCH(t_self->start, 0x180124D0u)) {
        static unsigned releases;
        if (releases++ < 64)
            void_log("[bink-mutex] release tid=%u handle=%08X owner=%u recursion=%d", void_thread_id(), ARG(0), o->owner, o->recursion);
    }
    pthread_mutex_lock(&wait_lock);
    if (o->owner != void_thread_id()) { pthread_mutex_unlock(&wait_lock); void_set_last_error(ERROR_NOT_OWNER_); return 0; }
    if (--o->recursion == 0) { o->owner = 0; wake_object_waiters_locked(o); }
    pthread_mutex_unlock(&wait_lock);
    return 1;
}

static uint32_t create_semaphore(int initial, int maximum)
{
    void_object *o = void_object_new(VOID_OBJ_SEMAPHORE, 0);
    o->count = initial;
    o->max_count = maximum;
    return void_handle_new(o);
}

WINAPI_EXPORT(K32, CreateSemaphoreA, 4) { return create_semaphore((int)ARG(1), (int)ARG(2)); }
WINAPI_EXPORT(K32, CreateSemaphoreW, 4) { return create_semaphore((int)ARG(1), (int)ARG(2)); }
WINAPI_EXPORT(K32, ReleaseSemaphore, 3)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_SEMAPHORE);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    int previous = o->count;
    if ((int)ARG(1) <= 0 || previous + (int)ARG(1) > o->max_count) {
        pthread_mutex_unlock(&wait_lock);
        void_set_last_error(0x12Au);  /* ERROR_TOO_MANY_POSTS */
        return 0;
    }
    o->count += (int)ARG(1);
    wake_object_waiters_locked(o);
    pthread_mutex_unlock(&wait_lock);
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)previous;
    return 1;
}

WINAPI_EXPORT(K32, WaitForSingleObject, 2)
{
    uint32_t h = ARG(0);
    return void_wait(1, &h, 0, ARG(1));
}

WINAPI_EXPORT(K32, WaitForSingleObjectEx, 3)
{
    uint32_t h = ARG(0);
    return void_wait(1, &h, 0, ARG(1));
}

WINAPI_EXPORT(K32, WaitForMultipleObjects, 4)
{
    uint32_t count = ARG(0), list[64];
    if (!count || count > 64) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    for (uint32_t i = 0; i < count; ++i) list[i] = MEM32(ARG(1) + 4 * i);
    return void_wait((int)count, list, ARG(2) != 0, ARG(3));
}

/* A guest thread that waits for a spin lock (sub_10AF89D0: compare-exchange, Sleep(0), again) polls on a core of its own
 * on Windows. Here every round takes the machine from the threads that work: in the Little Sister cutscene thread 316 took
 * 25 % of it with 1500 rounds a second in about every second start (22 FPS instead of 35). After SLEEP0_FREE rounds close
 * together the thread sleeps outside the machine, 100 us growing to 500 us. BIOSHOCK_SLEEP0_BACKOFF=0 restores the polling. */
#define SLEEP0_FREE 16u
static int sleep0_backoff(void)
{
    static int on = -1;
    static __thread uint64_t last;
    static __thread unsigned rounds;
    if (on < 0) { const char *env = getenv("BIOSHOCK_SLEEP0_BACKOFF"); on = !env || *env != '0'; }
    if (!on) return 0;
    uint64_t now = now_ns();
    if (now - last > 2000000ull) rounds = 0;
    last = now;
    if (++rounds <= SLEEP0_FREE) return 0;
    static unsigned logs;
    if (rounds == 2000 && logs++ < 20) void_log("[sleep0] guest thread %u polls for long, it sleeps between the rounds", t_self ? t_self->id : 0);
    unsigned step = (rounds - SLEEP0_FREE) / 8;
    struct timespec ts = { 0, 100000L * (long)(step < 4 ? step + 1 : 5) };
    void_blocking_begin();
    nanosleep(&ts, NULL);
    void_blocking_end();
    last = now_ns();
    return 1;
}

static void sleep_ms(uint32_t ms)
{
    if (!ms) {
        if (sleep0_backoff()) return;
        if (machine_contended()) yield_reason(MACHINE_SLEEP0);
        else sched_yield();
        return;
    }
    void_blocking_begin();
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
    void_blocking_end();
}

/* Unnamed waitable timers used by FMOD's WASAPI mixer. APC callbacks remain
 * explicitly unsupported; neither a success-only handle nor a sleeping guest. */
static uint32_t create_waitable_timer(uint32_t manual, uint32_t name, int wide)
{
    if (name && (wide ? MEM16(name) : MEM8(name))) { void_set_last_error(50); return 0; }
    void_object *o = void_object_new(VOID_OBJ_TIMER, sizeof(waitable_timer));
    o->manual_reset = manual != 0;
    uint32_t handle = void_handle_new(o);
    void_log("[timer] CreateWaitableTimer manual=%u handle=%08X", manual, handle);
    return handle;
}
WINAPI_EXPORT(K32, CreateWaitableTimerA, 3) { return create_waitable_timer(ARG(1), ARG(2), 0); }
WINAPI_EXPORT(K32, CreateWaitableTimerW, 3) { return create_waitable_timer(ARG(1), ARG(2), 1); }
WINAPI_EXPORT(K32, SetWaitableTimer, 6)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_TIMER);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (!ARG(1) || !void_vm_readable(ARG(1), 8) || (int32_t)ARG(2) < 0) {
        void_set_last_error(ERROR_INVALID_PARAMETER_); return 0;
    }
    if (ARG(3)) { void_set_last_error(50); return 0; }
    int64_t due = (int64_t)((uint64_t)MEM32(ARG(1)) | ((uint64_t)MEM32(ARG(1) + 4) << 32));
    uint64_t ticks;
    if (due < 0) ticks = (uint64_t)(-(due + 1)) + 1;
    else {
        struct timespec wall; clock_gettime(CLOCK_REALTIME, &wall);
        uint64_t filetime = ((uint64_t)wall.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)wall.tv_nsec / 100;
        ticks = (uint64_t)due > filetime ? (uint64_t)due - filetime : 0;
    }
    pthread_mutex_lock(&wait_lock);
    waitable_timer *t = o->data;
    uint64_t now = now_ns();
    t->due = ticks > (UINT64_MAX - now) / 100 ? UINT64_MAX : now + ticks * 100;
    t->period = (uint64_t)ARG(2) * 1000000ull;
    t->armed = 1; o->signaled = 0;
    wake_object_waiters_locked(o);
    pthread_mutex_unlock(&wait_lock);
    static unsigned logs;
    if (logs++ < 8) void_log("[timer] SetWaitableTimer handle=%08X due=%lld period=%u", ARG(0), (long long)due, ARG(2));
    return 1;
}
WINAPI_EXPORT(K32, CancelWaitableTimer, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_TIMER);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    ((waitable_timer *)o->data)->armed = 0;
    wake_object_waiters_locked(o);
    pthread_mutex_unlock(&wait_lock);
    return 1;
}

WINAPI_EXPORT(K32, Sleep, 1) { sleep_ms(ARG(0)); return 0; }
WINAPI_EXPORT(K32, SleepEx, 2) { sleep_ms(ARG(0)); return 0; }
WINAPI_EXPORT(K32, SwitchToThread, 0) { sleep_ms(0); return 1; }

/* ---------------------------------------------------------------- threads */
static void thread_object_destroy(void_object *o) { (void)o; }

/* Every guest thread waits while another holds the machine, so a holder on a
 * little core stretches everyone's time: on the Helio G90T the Sound.dll
 * stream thread decoded Vorbis on an A55 (cpu_capacity 435 against the A76's
 * 1024) while the main thread waited for the machine. Guest threads run on
 * the biggest cores (cpu_capacity, else the highest maximum frequency).
 * Host threads may inherit their creator's mask; this code does not restore
 * a default mask for the mixer or workers created inside a driver.
 * VOID_BIG_CORES=0 turns this off. */
static cpu_set_t big_cores;
static int big_cores_count;
static cpu_set_t offload_cores;   /* see void_guest_offload_begin */
static int offload_count;
static pthread_once_t big_cores_once = PTHREAD_ONCE_INIT;
static cpu_set_t native_worker_original_mask;
static int native_worker_original_valid;

static long cpu_value(int cpu, const char *name)
{
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/%s", cpu, name);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long value = -1;
    if (fscanf(f, "%ld", &value) != 1) value = -1;
    fclose(f);
    return value;
}

/* Placement policy, VOID_GUEST_CORES:
 *   prime (default) only the top cpu_capacity tier. The machine serializes the
 *         guest, so its work must stay on one fast core: spread over cores it
 *         left each at ~25 % load and DVFS kept them near minimum frequency
 *         (RMX3851 A/B: the X4 idled at 633 MHz 94 % of the time, the menu fell
 *         from 58 to 23 FPS; perf_optimization_295.md). The historical cost of
 *         this policy was the wake-up herd, now removed by targeted wake-ups.
 *   perf  every core with at least half the top capacity (A/B only).
 *   off   Android's mask (also VOID_BIG_CORES=0).
 * The mask is re-applied after lifecycle changes (Android resets masks when the
 * process moves between cpusets) and every 256 acquisitions as a safety net,
 * not on every machine acquisition; VOID_GUEST_PIN_EVERY=1 restores that. */
static const char *guest_core_policy = "off";
static int guest_pin_every;
/* Core fight (launcher option core_fight, from the BioShock 1 port): off, the code below runs as before; on, a guest
 * thread that Android keeps moving off the fast core makes the guest use the pool of all fast cores. */
/* All mutable process policy is guarded here; acquisitions read a TLS snapshot.
 * Initial/lifecycle pins and intentional offloads are not scheduler fights. */
static pthread_mutex_t core_policy_lock = PTHREAD_MUTEX_INITIALIZER;
static core_fight guest_fights;
static core_cpu core_hardware[CPU_SETSIZE], core_dynamic[CPU_SETSIZE];
static int core_fight_enabled, core_pool_forced, core_cpu_count;
static uint64_t core_maintenance_at, core_summary_at, core_pool_moved, core_probe_at;
static unsigned core_putbacks, core_acquires, core_pin_failures;
static int core_pin_abandoned;
static __thread unsigned t_pin_failure_streak;
static __thread cpu_set_t t_affinity_observed;
static __thread int t_affinity_observed_valid;
static __thread cpu_set_t t_guest_cores;
static __thread int t_affinity_expected;
static void core_maintenance(uint64_t now, int learn);
static void core_worker_start(void);
static int core_apply_locked(void);

static unsigned affinity_epoch = 1;
static __thread unsigned t_affinity_epoch, t_affinity_acquires;

void void_guest_affinity_refresh(void)
{
    __atomic_add_fetch(&affinity_epoch, 1, __ATOMIC_RELAXED);
}

static void big_cores_init(void)
{
    /* Capture Android's allowed mask before the first guest pin. Native
     * audio/driver pthreads otherwise inherit the guest's mask. */
    native_worker_original_valid = sched_getaffinity(0, sizeof native_worker_original_mask,
                                                    &native_worker_original_mask) == 0;
    /* Launcher option core_fight (port.json; the shared launcher's defaultWhen makes it auto on HyperOS),
     * with the QA switches of perf-flags.env on top (core_fight.h). */
    const char *option = getenv("PORT_OPTION_CORE_FIGHT");
    const char *source = getenv("PORT_OPTION_SOURCE_CORE_FIGHT");
    const char *fight = getenv("VOID_GUEST_CORE_FIGHT");
    const char *force = getenv("VOID_GUEST_CORE_POOL");
    core_fight_enabled = core_fight_mode(option, fight, force, &core_pool_forced);
    void_log("[cores] core_fight=%s (source: %s) detection=%d forced=%d%s%s%s%s",
             option && *option ? option : "unset", source && *source ? source : "none",
             core_fight_enabled, core_pool_forced,
             fight ? " qa VOID_GUEST_CORE_FIGHT=" : "", fight ? fight : "",
             force ? " qa VOID_GUEST_CORE_POOL=" : "", force ? force : "");
    const char *every = getenv("VOID_GUEST_PIN_EVERY");
    guest_pin_every = every && *every == '1';
    const char *env = getenv("VOID_BIG_CORES");
    if (env && *env == '0') return;
    const char *policy = getenv("VOID_GUEST_CORES");
    if (policy && !strcmp(policy, "off")) return;
    int prime = !policy || strcmp(policy, "perf");
    long value[CPU_SETSIZE];
    int cpus = 0, use_capacity = cpu_value(0, "cpu_capacity") > 0;
    for (; cpus < CPU_SETSIZE; ++cpus) {
        value[cpus] = use_capacity ? cpu_value(cpus, "cpu_capacity") : cpu_value(cpus, "cpufreq/cpuinfo_max_freq");
        if (value[cpus] <= 0) break;
    }
    long best = 0, worst = 0;
    for (int i = 0; i < cpus; ++i) {
        if (value[i] > best) best = value[i];
        if (!worst || value[i] < worst) worst = value[i];
    }
    if (cpus < 2 || best == worst) return;       /* homogeneous or unknown: leave the scheduler alone */
    long threshold = prime ? best : (best + 1) / 2;
    CPU_ZERO(&big_cores);
    for (int i = 0; i < cpus; ++i) if (value[i] >= threshold) { CPU_SET(i, &big_cores); ++big_cores_count; }
    CPU_ZERO(&offload_cores);
    if (prime)
        for (int i = 0; i < cpus; ++i)
            if (value[i] >= (best + 1) / 2 && value[i] < best &&
                (!native_worker_original_valid || CPU_ISSET(i, &native_worker_original_mask))) {
                CPU_SET(i, &offload_cores); ++offload_count;
            }
    if (core_fight_enabled) {
        core_cpu_count = cpus;
        for (int i = 0; i < cpus; ++i) {
            core_hardware[i].capacity = cpu_value(i, "cpu_capacity");
            core_hardware[i].max_freq = cpu_value(i, "cpufreq/cpuinfo_max_freq");
            core_dynamic[i] = core_hardware[i];
            core_dynamic[i].scaling_max_freq = cpu_value(i, "cpufreq/scaling_max_freq");
            core_dynamic[i].online = cpu_value(i, "online") != 0;
        }
    }
    guest_core_policy = prime ? "prime" : "perf";
    char list[64] = "";
    for (int i = 0, n = 0; i < cpus && n < 56; ++i)
        if (CPU_ISSET(i, &big_cores)) n += snprintf(list + n, sizeof list - (size_t)n, "%s%d", n ? "," : "", i);
    void_log("[void] guest threads run on cpus %s (policy %s, %s >= %ld; max %ld, min %ld; re-pin %s)", list,
        guest_core_policy, use_capacity ? "capacity" : "max frequency", threshold, best, worst,
        guest_pin_every ? "every acquisition" : "lifecycle epoch/256 acquisitions");
}

/* Slow path only: sysfs is never read on a healthy acquisition. */
static void core_mask_text(const cpu_set_t *mask, char *out, size_t size)
{
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < core_cpu_count && n + 16 < size; ++i)
        if (CPU_ISSET(i, mask)) n += snprintf(out + n, size - n, "%s%d", n ? "," : "", i);
}

/* Called under core_policy_lock, including by the first guest pin. */
static void core_maintenance(uint64_t now, int learn)
{
    if (!core_pin_abandoned && (learn || (core_fight_enabled && guest_fights.sticky && now >= core_maintenance_at))) {
        const core_cpu *table = core_dynamic;
        unsigned char selected[CPU_SETSIZE];
        if (learn) core_worker_start();
        cpu_set_t pool;
        CPU_ZERO(&pool);
        int offline = 0;
        size_t count = core_pool_select(table, (size_t)core_cpu_count, selected);
        for (int i = 0; i < core_cpu_count; ++i) {
            if (selected[i]) CPU_SET(i, &pool);
            if (CPU_ISSET(i, &big_cores) && !table[i].online) offline = 1;
        }
        if (learn || (count && !CPU_EQUAL(&pool, &big_cores) &&
                      (offline || now - core_pool_moved >= CORE_POOL_PAUSE_NS))) {
            char old[256], next[256], clocks[1024] = "";
            core_mask_text(&big_cores, old, sizeof old);
            core_mask_text(count ? &pool : &big_cores, next, sizeof next);
            for (int i = 0, n = 0; i < core_cpu_count && n + 48 < (int)sizeof clocks; ++i)
                n += snprintf(clocks + n, sizeof clocks - (size_t)n, "%s%d:%ldMHz%s", i ? "," : "", i,
                    (table[i].scaling_max_freq > 0 ? table[i].scaling_max_freq : table[i].max_freq) / 1000,
                    table[i].online ? "" : "(offline)");
            if (count) {
                big_cores = pool;
                guest_core_policy = "fast-pool";
                core_pool_moved = now;
                __atomic_add_fetch(&affinity_epoch, 1, __ATOMIC_RELAXED);
            }
            void_log("[cores] %s: put-backs=%u window=10s %s -> %s; %s; %s",
                learn ? "fight" : "pool", learn && !core_pool_forced ? CORE_FIGHT_LIMIT : 0,
                old, next, clocks, core_pool_forced ? "forced" : (count ? "sticky fast-pool" : "empty pool; retaining mask"));
        }
    }
    if (now >= core_summary_at) {
        char list[256];
        core_mask_text(&big_cores, list, sizeof list);
        double interval = core_summary_at ?
            (double)(now - (core_summary_at - UINT64_C(60000000000))) / 1e9 : 0.0;
        void_log("[cores] summary: %s put-backs=%u put-backs/min=%.1f acquisitions=%u interval=%.1fs policy=%s cores=%s learned=%d pin-failures=%u",
            core_fight_enabled ? "enabled" : "disabled", core_putbacks, interval > 0 ? 60.0 * core_putbacks / interval : 0.0, __atomic_exchange_n(&core_acquires, 0, __ATOMIC_RELAXED),
            interval,
            guest_core_policy, list, guest_fights.sticky, core_pin_failures);
        core_pin_failures = 0;
        core_putbacks = 0;
        core_summary_at = now + UINT64_C(60000000000);
    }
    __atomic_store_n(&core_maintenance_at, now +
        (guest_fights.sticky ? UINT64_C(1000000000) : UINT64_C(60000000000)), __ATOMIC_RELAXED);
}

/* Only the monitor does recurring sysfs I/O; no files are read with policy lock held. */
static void core_refresh_once(void)
{
    core_cpu table[CPU_SETSIZE];
    for (int i = 0; i < core_cpu_count; ++i) {
        table[i] = core_hardware[i];
        table[i].scaling_max_freq = cpu_value(i, "cpufreq/scaling_max_freq");
        table[i].online = cpu_value(i, "online") != 0;
    }
    pthread_mutex_lock(&core_policy_lock);
    memcpy(core_dynamic, table, sizeof(core_cpu) * (size_t)core_cpu_count);
    core_maintenance(now_ns(), 0);
    pthread_mutex_unlock(&core_policy_lock);
}

static void *core_worker(void *unused)
{
    (void)unused;
    if (native_worker_original_valid)
        sched_setaffinity(0, sizeof native_worker_original_mask, &native_worker_original_mask);
    do {
        core_refresh_once();
        struct timespec delay = {1, 0};
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
    } while (!__atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED));
    return NULL;
}

/* Called under the policy lock, once after learning; healthy runs create no monitor. */
static void core_worker_start(void)
{
    static int started;
    if (!started) {
        pthread_t thread;
        int error = pthread_create(&thread, NULL, core_worker, NULL);
        started = 1; /* A failed creation must not turn into a hot-path retry loop. */
        if (!error) pthread_detach(thread);
        else void_log("[cores] monitor unavailable: %s; retaining cached pool", strerror(error));
    }
}

static void core_abandon_locked(void)
{
    if (core_pin_abandoned) return;
    __atomic_store_n(&core_pin_abandoned, 1, __ATOMIC_RELAXED);
    guest_core_policy = "android-fallback";
    if (native_worker_original_valid) big_cores = native_worker_original_mask;
    __atomic_add_fetch(&affinity_epoch, 1, __ATOMIC_RELAXED);
    void_log("[cores] fallback: pool pin failed; restoring captured Android mask once, then no periodic pin");
}

/* Remember the kernel's accepted mask, including stable cpuset/offline clipping. */
static int core_apply_locked(void)
{
    int result = core_pin_abandoned && !native_worker_original_valid ? 0 :
        sched_setaffinity(0, sizeof big_cores, &big_cores);
    if (result) {
        ++core_pin_failures;
        if (!t_pin_failure_streak++) void_log("[cores] pin failed: %s; observing failure streak", strerror(errno));
        t_affinity_observed_valid = 0;
    } else {
        t_pin_failure_streak = 0;
        t_affinity_observed_valid = !sched_getaffinity(0, sizeof t_affinity_observed, &t_affinity_observed);
    }
    /* A rejected mask is still an observed policy: continue probing, not silently disarm. */
    t_affinity_expected = 1;
    t_guest_cores = big_cores;
    t_affinity_epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED);
    return result;
}

/* Long native work a guest thread does with the machine released (for example
 * the audio DSP in bioshock_audio_dsp.c) moves off the prime core so it runs
 * beside the machine holder instead of time-slicing with it. The offload set
 * is every core with at least half the top capacity outside the prime tier;
 * empty (no-op) unless the prime policy is active. */
void void_guest_offload_begin(void)
{
    pthread_once(&big_cores_once, big_cores_init);
    if (offload_count && !__atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) {
        t_affinity_expected = 0;
        sched_setaffinity(0, sizeof offload_cores, &offload_cores);
    }
}

/* A guest thread that stays off the prime core also while it holds the machine (wasapi.c, BIOSHOCK_MIX_CORES 2 and 3).
 * Only with a single prime core: with several the others are free, and the "fast cores beside" may be the slow cluster (4+4 phones). */
static __thread int t_side_cores;
static int side_cores_apply(void)
{
    if (!t_side_cores || !offload_count || __atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) return 0;
    unsigned epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED);
    if (t_affinity_epoch != epoch || !(++t_affinity_acquires & 255u)) sched_setaffinity(0, sizeof offload_cores, &offload_cores);
    t_affinity_epoch = epoch; t_affinity_expected = 0;
    return 1;
}
void void_guest_side_cores(int on)
{
    pthread_once(&big_cores_once, big_cores_init);
    if (on && big_cores_count == 1) { t_side_cores = 1; t_affinity_acquires = 254u; side_cores_apply(); side_cores_apply(); return; }
    /* Back to the pool: a stale epoch lets pin_guest_thread apply the mask at the next acquisition. */
    t_side_cores = 0; t_affinity_expected = 0; t_affinity_epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED) - 1u;
}

/* The same for another thread that waits for a core or the machine right now (wasapi.c, mixer rescue). -1 only asks whether there are such cores. */
int void_thread_to_side_cores(int tid)
{
    pthread_once(&big_cores_once, big_cores_init);
    if (!offload_count || big_cores_count != 1 || __atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) return 0;
    return tid < 0 || !sched_setaffinity(tid, sizeof offload_cores, &offload_cores);
}

void void_guest_offload_end(void)
{
    if (!offload_count) return;
    if (t_side_cores && !__atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) return;   /* it stays on the offload cores */
    if (!core_fight_enabled) { sched_setaffinity(0, sizeof big_cores, &big_cores); return; }
    pthread_mutex_lock(&core_policy_lock);
    if (!core_pin_abandoned || t_affinity_epoch != __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED))
        core_apply_locked();
    pthread_mutex_unlock(&core_policy_lock);
}

static void pin_guest_thread(void)
{
    pthread_once(&big_cores_once, big_cores_init);
    if (!big_cores_count) return;
    if (__builtin_expect(t_side_cores, 0) && side_cores_apply()) return;
    unsigned epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED);
    if (!core_fight_enabled) {
        if (!guest_pin_every && t_affinity_epoch == epoch && (++t_affinity_acquires & 255u)) return;
        t_affinity_epoch = epoch;
        sched_setaffinity(0, sizeof big_cores, &big_cores);
        return;
    }
    int current = t_affinity_epoch == epoch;
    int established = t_affinity_expected && current;
    uint64_t now = now_ns();
    int cpu = -1;
    /* Unlike glibc's rseq path, bionic sched_getcpu calls __getcpu (a syscall).
     * Sample at up to 100 Hz across all guest threads, independent of acquisition
     * rate: up to 1000 observations/10 s, enough for the 30 put-back threshold.
     * The ordinary acquisition only reads the vDSO clock and a relaxed atomic. */
    if (established && !__atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) {
        uint64_t probe = __atomic_load_n(&core_probe_at, __ATOMIC_RELAXED);
        if (now >= probe && __atomic_compare_exchange_n(&core_probe_at, &probe,
                now + UINT64_C(10000000), 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) cpu = sched_getcpu();
    }
    int outside = cpu >= 0 && cpu < CPU_SETSIZE && !CPU_ISSET(cpu, &t_guest_cores);
    int periodic = guest_pin_every || (t_affinity_epoch == epoch && !(++t_affinity_acquires & 255u));
    __atomic_add_fetch(&core_acquires, 1, __ATOMIC_RELAXED);
    int due = now >= __atomic_load_n(&core_maintenance_at, __ATOMIC_RELAXED);
    if (current && ((!due && __atomic_load_n(&core_pin_abandoned, __ATOMIC_RELAXED)) || (!outside && !periodic && !due))) return;
    pthread_mutex_lock(&core_policy_lock);
    epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED);
    current = t_affinity_epoch == epoch;
    established = t_affinity_expected && current;
    if (core_pin_abandoned) {
        if (!current) core_apply_locked();
        if (due) core_maintenance(now, 0);
        pthread_mutex_unlock(&core_policy_lock);
        return;
    }
    int changed = 0;
    /* Preserve the old safety-net cadence; inspect the mask before overwriting it.
     * Outside-CPU checks need no affinity syscall on the ordinary fast path. */
    if (established && periodic && !outside) {
        cpu_set_t actual;
        if (!sched_getaffinity(0, sizeof actual, &actual)) {
            changed = t_affinity_observed_valid && !CPU_EQUAL(&actual, &t_affinity_observed);
            t_affinity_observed = actual;
            t_affinity_observed_valid = 1;
        }
    }
    int learn = core_pool_forced && !guest_fights.sticky;
    if (learn) guest_fights.sticky = 1;
    if (learn || now >= core_maintenance_at) core_maintenance(now, learn);
    epoch = __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED);
    if (!current || outside || periodic || t_affinity_epoch != epoch) {
        int result = core_apply_locked();
        if ((result || (established && (outside || changed)))) {
            if (!result) ++core_putbacks;
            if (!guest_fights.sticky && core_fight_note(&guest_fights, now)) {
                core_maintenance(now, 1);
                result = core_apply_locked();
            }
            if (result && guest_fights.sticky) {
                core_abandon_locked();
                core_apply_locked();
            }
        }
    }
    pthread_mutex_unlock(&core_policy_lock);
}

/* A thread that borrows the machine keeps the lender's placement; it only follows a changed pool. */
static void pin_guest_thread_epoch(void)
{
    if (core_fight_enabled && t_affinity_epoch != __atomic_load_n(&affinity_epoch, __ATOMIC_RELAXED)) pin_guest_thread();
}

enum { NATIVE_AFFINITY_SCOPES = 16 };
static __thread cpu_set_t native_affinity_saved[NATIVE_AFFINITY_SCOPES];
static __thread unsigned char native_affinity_valid[NATIVE_AFFINITY_SCOPES];
static __thread unsigned native_affinity_depth;

/* Private creation-only scope. Existing guest threads retain their policy;
 * newly created native workers may use Android's original allowed CPUs. */
void void_native_worker_affinity_begin(void)
{
    int saved_errno = errno;
    pthread_once(&big_cores_once, big_cores_init);
    unsigned slot = native_affinity_depth++;
    if (slot < NATIVE_AFFINITY_SCOPES) {
        native_affinity_valid[slot] = native_worker_original_valid &&
            sched_getaffinity(0, sizeof native_affinity_saved[slot], &native_affinity_saved[slot]) == 0;
        /* Never expand a mask that cannot subsequently be restored. */
        if (native_affinity_valid[slot])
            (void)sched_setaffinity(0, sizeof native_worker_original_mask, &native_worker_original_mask);
    }
    errno = saved_errno;
}

void void_native_worker_affinity_end(void)
{
    int saved_errno = errno;
    if (native_affinity_depth) {
        unsigned slot = --native_affinity_depth;
        if (slot < NATIVE_AFFINITY_SCOPES && native_affinity_valid[slot]) {
            if (sched_setaffinity(0, sizeof native_affinity_saved[slot], &native_affinity_saved[slot]))
                void_log("[void] native creation affinity restore failed: %s", strerror(errno));
            native_affinity_valid[slot] = 0;
        }
    }
    errno = saved_errno;
}

/* The same scope for latency-sensitive native workers (the renderer's present thread, the GPU driver's event
 * threads): the offload cores (the big cores outside the prime tier) when the prime policy has them, else
 * Android's mask.  With Android's mask the scheduler put the present thread on the Dimensity 8300's A510
 * cores, where vkQueuePresentKHR took 2.5-3.2 ms instead of 1.3 ms (work/ha22-perf-20261122). */
void void_native_worker_offload_begin(void)
{
    void_native_worker_affinity_begin();
    if (offload_count && native_worker_original_valid) (void)sched_setaffinity(0, sizeof offload_cores, &offload_cores);
}

/* Native worker entry only, before its user function. Lazy driver workers
 * may be born after a creation scope has ended; they need a permanent reset
 * on their own thread, with no scope stack and no parent-affinity change. */
int void_native_worker_affinity_apply(void)
{
    int saved_errno = errno, result = 0;
    pthread_once(&big_cores_once, big_cores_init);
    if (t_self && t_self->depth > 0)
        void_log("[void] refused native-worker affinity reset on a guest machine holder");
    else if (!native_worker_original_valid)
        void_log("[void] native-worker original Android affinity is unavailable");
    else if (sched_setaffinity(0, sizeof native_worker_original_mask, &native_worker_original_mask))
        void_log("[void] native-worker affinity reset failed: %s", strerror(errno));
    else result = 1;
    errno = saved_errno;
    return result;
}

static void *thread_main(void *arg)
{
    void_thread *t = (void_thread *)arg;
    t_self = t;
    t->native_tid = gettid();
    int bink = BS2_BS1_MATCH(t->start, 0x180124D0u);
    if (bink) void_log("[bink-thread] entered native thread id=%u param=%08X suspended=%d", t->id, t->param, t->suspended);
    pin_guest_thread();
    if (t->suspended) {
        if (bink) void_log("[bink-thread] waiting for resume id=%u", t->id);
        pthread_mutex_lock(&wait_lock);
        while (t->suspended) pthread_cond_wait(&wait_cond, &wait_lock);
        pthread_mutex_unlock(&wait_lock);
    }
    if (bink) void_log("[bink-thread] acquiring machine id=%u", t->id);
    void_machine_enter();
    if (bink) void_log("[bink-thread] acquired machine id=%u", t->id);
    if (!setjmp(t->exit_jb)) {
        t->exit_armed = 1;
        uint32_t args[1] = { t->param };
        g_esp = t->stack_hi - 0x100;
        g_fs_base = t->tib;
        tls_thread_callbacks(2);            /* DLL_THREAD_ATTACH */
        if (bink) void_log("[bink-thread] calling lifted entry id=%u", t->id);
        t->exit_code = void_call_guest(t->start, 1, args, 2);
        if (bink) void_log("[bink-thread] lifted entry returned id=%u code=%u", t->id, t->exit_code);
    }
    t->exit_armed = 0;
    g_esp = t->stack_hi - 0x100;
    g_fs_base = t->tib;
    tls_thread_callbacks(3);                /* DLL_THREAD_DETACH, including ExitThread */
    VLOG("[void] guest thread %u exits with %u", t->id, t->exit_code);
    void_machine_leave();
    pthread_mutex_lock(&wait_lock);
    t->object->signaled = 1;
    t->object->count = (int)t->exit_code;
    wake_object_waiters_locked(t->object);
    wake_predicate_waiters_locked();
    pthread_mutex_unlock(&wait_lock);
    void_object_release(t->object);
    return NULL;
}

WINAPI_EXPORT(K32, CreateThread, 6)
{
    uint32_t stack = ARG(1), start = ARG(2), param = ARG(3), flags = ARG(4), tid_out = ARG(5);
    void_thread *t = thread_new((flags & 0x10000u) ? stack : (stack > GUEST_STACK_DEFAULT ? stack : 0));
    t->start = start;
    t->param = param;
    t->guest_owned = 1;
    t->suspended = (flags & 4u) != 0;     /* CREATE_SUSPENDED */
    t->object = void_object_new(VOID_OBJ_THREAD, 0);
    t->object->data = t;
    t->object->destroy = thread_object_destroy;
    t->object->refs = 2;                  /* the handle and the running thread */
    uint32_t handle = void_handle_new(t->object);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, HOST_STACK_SIZE);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t->pt, &attr, thread_main, t)) {
        pthread_attr_destroy(&attr);
        void_handle_close(handle);
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    pthread_attr_destroy(&attr);
    if (tid_out) MEM32(tid_out) = t->id;
    if (!t->suspended && BS2_BS1_MATCH(start, 0x10E4B2C6u)) {
        /* FMOD marks its thread running before the first metered-section wait. */
        void_blocking_begin();
        pthread_mutex_lock(&wait_lock);
        const struct timespec deadline = monotonic_at(now_ns() + 1000000000ull);
        int rc = 0;
        while (!t->first_wait && !t->object->signaled && rc != ETIMEDOUT)
            rc = pthread_cond_timedwait(&wait_cond, &wait_lock, &deadline);
        int started = t->first_wait;
        pthread_mutex_unlock(&wait_lock);
        void_blocking_end();
        if (!started) void_log("[void] FMOD worker did not reach its first wait before CreateThread returned");
    }
    VLOG("[void] CreateThread start=%08X param=%08X id=%u handle=%08X%s", start, param, t->id, handle,
        t->suspended ? " suspended" : "");
    return handle;
}

WINAPI_EXPORT(K32, SuspendThread, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    if (!o || !o->data) return 0xFFFFFFFFu;
    void_thread *t = (void_thread *)o->data;
    pthread_mutex_lock(&wait_lock);
    uint32_t previous = (uint32_t)t->suspended++;
    pthread_mutex_unlock(&wait_lock);
    return previous;
}

WINAPI_EXPORT(K32, ResumeThread, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    if (!o || !o->data) return 0xFFFFFFFFu;
    void_thread *t = (void_thread *)o->data;
    int bink = BS2_BS1_MATCH(t->start, 0x180124D0u);
    pthread_mutex_lock(&wait_lock);
    if (t->suspended <= 0) {
        pthread_mutex_unlock(&wait_lock);
        if (bink) void_log("[bink-thread] resume rejected id=%u already running", t->id);
        return 0xFFFFFFFFu;
    }
    uint32_t previous = (uint32_t)t->suspended--;
    if (bink) void_log("[bink-thread] resume id=%u previous=%u", t->id, previous);
    if (!t->suspended) wake_predicate_waiters_locked();
    pthread_mutex_unlock(&wait_lock);
    return previous;
}

RAW_EXPORT(K32, ExitThread)
{
    void_thread *t = void_thread_self();
    t->exit_code = ARG(0);
    if (!t->exit_armed) void_fatal("ExitThread on a thread without a guest root frame");
    void_eh_reset_thread();
    longjmp(t->exit_jb, 1);
}

WINAPI_EXPORT(K32, GetExitCodeThread, 2)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    MEM32(ARG(1)) = o->signaled ? (uint32_t)o->count : 259u;   /* STILL_ACTIVE */
    return 1;
}

WINAPI_EXPORT(K32, TerminateThread, 2)
{
    void_log("[void] TerminateThread(%08X, %u) requested by %08X: unsupported, ignored", ARG(0), ARG(1), g_cur_func);
    return 0;
}

WINAPI_EXPORT(K32, GetThreadPriority, 1) { return 0; }
WINAPI_EXPORT(K32, SetThreadPriority, 2) { return 1; }
static int current_process_handle(uint32_t handle)
{
    return handle == 0xFFFFFFFFu || void_handle_get(handle, VOID_OBJ_PROCESS) != NULL;
}

WINAPI_EXPORT(K32, GetProcessAffinityMask, 3)
{
    if (!current_process_handle(ARG(0))) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (!ARG(1) || !ARG(2) || !void_vm_writable(ARG(1), 4) || !void_vm_writable(ARG(2), 4)) {
        void_set_last_error(998); return 0;
    }
    pthread_once(&cpu_model_once, cpu_model_init);
    MEM32(ARG(1)) = guest_process_mask;
    MEM32(ARG(2)) = guest_system_mask;
    return 1;
}

WINAPI_EXPORT(K32, SetProcessAffinityMask, 2)
{
    uint32_t mask = ARG(1);
    if (!mask) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    if (!current_process_handle(ARG(0))) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_once(&cpu_model_once, cpu_model_init);
    if (mask & ~guest_system_mask) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    pthread_mutex_lock(&threads_lock);
    guest_process_mask = mask;
    /* Native SetProcess resets every existing thread's mask, including when
     * the new process mask equals the previous value. New threads inherit it. */
    for (void_thread *thread = all_threads; thread; thread = thread->next_thread) {
        thread->affinity_mask = mask; select_virtual_cpu(thread);
    }
    pthread_mutex_unlock(&threads_lock);
    return 1;
}

WINAPI_EXPORT(K32, SetThreadAffinityMask, 2)
{
    void_object *object = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    void_thread *thread = object ? object->data : NULL;
    if (!thread) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    uint32_t mask = ARG(1);
    pthread_once(&cpu_model_once, cpu_model_init);
    if (!mask || (mask & ~guest_process_mask)) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    uint32_t previous = thread->affinity_mask;
    thread->affinity_mask = mask; select_virtual_cpu(thread);
    return previous;
}
WINAPI_EXPORT(K32, SetThreadIdealProcessor, 2) { return 0; }

WINAPI_EXPORT(K32, DuplicateHandle, 7)
{
    uint32_t source = ARG(1), target_out = ARG(3), options = ARG(6);
    uint32_t h;
    if (source == 0xFFFFFFFEu) {
        void_object *o = void_thread_self()->object;
        pthread_mutex_lock(&handle_lock);
        ++o->refs;
        pthread_mutex_unlock(&handle_lock);
        h = void_handle_new(o);
    } else if (source == 0xFFFFFFFFu) {
        void_object *o = void_object_new(VOID_OBJ_PROCESS, 0);
        h = void_handle_new(o);
    } else {
        h = void_handle_dup(source);
    }
    if (!h) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (options & 1u) void_handle_close(source);   /* DUPLICATE_CLOSE_SOURCE */
    if (target_out) MEM32(target_out) = h;
    return 1;
}

WINAPI_EXPORT(K32, CloseHandle, 1)
{
    uint32_t h = ARG(0);
    if (h == 0xFFFFFFFEu || h == 0xFFFFFFFFu) return 1;
    int closed = void_handle_close(h);
    if (closed <= 0) {
        void_set_last_error(closed ? void_errno_to_win32(-closed) : ERROR_INVALID_HANDLE_);
        return 0;
    }
    return 1;
}

void void_threads_init(void)
{
    recomp_yield_hook = yield_hook;
    /* RECOMP_SPIN_WAIT back edges hand over at once when contended;
     * BIOSHOCK_SPIN_HINT=0 keeps the plain spin for A/B measurements. */
    const char *spin = getenv("BIOSHOCK_SPIN_HINT");
    recomp_spin_hook = spin && *spin == '0' ? NULL : spin_hook;
}

/* The thread that runs the game's entry point. */
void void_thread_bind_main(void)
{
    void_thread *t = void_thread_self();
    (void)t;
}

void void_thread_exit_current_for_process(void) {}
