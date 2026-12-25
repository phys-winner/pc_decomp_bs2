#include "host.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>

/* Decoders that run beside the machine (tools/offlock_sources.py): FMOD's MP3 frame 0x10FEFBA5 and Bink's picture
 * 0x1801F1F0. In the cutscene of the QA saves their threads held the machine for about 9 % of the time.
 * Entered from the first instruction of the lifted body, which stays the fallback when no copy is free.
 * Memory: a decoder works on its own state and buffers; whoever shares them waits for the guest's own critical
 * section or event, and every machine release / acquire is a full barrier.
 * FMOD is off since 23 Dec: the mixer had to come back to the machine after every MP3 frame, and in places with many streams it
 * fell behind for good (quiet room in Siren Alley: 98 % of the blocks came too late = no sound; with 3 none).
 * BIOSHOCK_OFFLOCK (perf-flags.env): 0 original, 1 both, 2 only FMOD, 3 or absent only Bink, 4 compare: a third
 * copy runs under the lock and notes the old content of every memory line it touches; then the lines are put
 * back, the original runs, and memory and registers must be equal.
 *
 * The third tree is FMOD's whole mix, 0x10F98760: all DSP units with their callbacks, resamplers and decoders. The mixer
 * thread ran it with the machine, urgently and on the main thread's core, about 47 times a second. This tree is
 * not closed: an import, FMOD's allocator or a callback that nobody listed goes back under the machine for the one call
 * (void_bs2_offlock_out). On the usual way there is none. The mixer holds FMOD's own critical sections meanwhile, as in the
 * original on a PC with two cores; whoever wants them waits there.
 * BIOSHOCK_OFFLOCK_MIX: 0 or absent original, 1 beside the machine, 2 compare as above. A block that went back in compare
 * mode cannot be run twice: the copy's result stays, and it counts as not compared. */

#define COPY(tag) extern void ol_##tag##_load(void), ol_##tag##_store(void), ol_##tag##_run(void);
COPY(fmod0) COPY(fmod1) COPY(fmodC) COPY(bink0) COPY(binkC) COPY(mix0) COPY(mixC)
#undef COPY
extern void sub_10FEFBA5(void), sub_1801F1F0(void), sub_10F98760(void);
void void_blocking_begin(void);
void void_blocking_end(void);
void void_guest_offload_begin(void);
void void_guest_offload_end(void);
int void_machine_is_owned(void);

typedef struct { void (*load)(void), (*store)(void), (*run)(void); int busy; } offlock_copy;
#define COPY(tag) { ol_##tag##_load, ol_##tag##_store, ol_##tag##_run, 0 }
enum { FMOD_FRAME, BINK, MIX, TREES };
static offlock_copy copies[TREES][2] = { { COPY(fmod0), COPY(fmod1) }, { COPY(bink0), { 0 } }, { COPY(mix0), { 0 } } };
static offlock_copy compare_copy[TREES] = { COPY(fmodC), COPY(binkC), COPY(mixC) };
#undef COPY
static void (*const original[TREES])(void) = { sub_10FEFBA5, sub_1801F1F0, sub_10F98760 };
static const char *const names[TREES] = { "FMOD MP3 frame", "Bink picture", "FMOD mix" };
static const uint32_t log_every[TREES] = { 8192, 512, 4096 }, log_every_compare[TREES] = { 256, 32, 256 };
static struct { uint64_t calls, busy, run_ns, back_ns; } stat_of[TREES];
static int offlock_mode = -1, mix_mode = -1;
static _Thread_local int offlock_inner;

static uint64_t offlock_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

_Noreturn void void_offlock_trap(uint32_t va)
{
    void_fatal("off-lock copy left its call tree at %08X", va);
}

/* A channel's units become active: the stores that filled them come first, also for another core. */
void void_bs2_publish(uint32_t channel) { (void)channel; __atomic_thread_fence(__ATOMIC_RELEASE); }

/* ---- memory the mix still reads
 * FMOD stops the channels of a sound and frees its memory without waiting for a mix that is under way (10FE48DD a sample, 10F781D9 a sound with
 * its codec): the unit being mixed reads on. A mix on a PC's audio thread is over in a fraction of a millisecond; here it stops in the middle for
 * milliseconds whenever a decoder ran beside the machine and has to come back to it, and void_vm_free gives large blocks back to the system, so
 * the read is a crash. When a channel was stopped during the mix that is still running, the release waits for the end of that mix.
 * BIOSHOCK_MIX_WAIT 0: not, as in the original. At most 100 ms, then it goes on as before. */
static int mixing;                                               /* these four are written with the machine */
static uint32_t mix_round, stop_round;
static pthread_t mixer;
static uint32_t waits, waits_late;
static pthread_mutex_t mix_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mix_done;                                  /* on the monotonic clock: its one wait has a limit */
__attribute__((constructor)) static void mix_done_init(void)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&mix_done, &attr);
    pthread_condattr_destroy(&attr);
}
void void_bs2_mix_begin(void)
{
    mixer = pthread_self();
    __atomic_store_n(&mix_round, mix_round + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&mixing, 1, __ATOMIC_RELEASE);
}
void void_bs2_mix_end(void)
{
    pthread_mutex_lock(&mix_lock);
    __atomic_store_n(&mixing, 0, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&mix_done);
    pthread_mutex_unlock(&mix_lock);
}
void void_bs2_channel_stopped(void) { if (mixing) stop_round = mix_round; }
void void_bs2_mix_wait(void)
{
    static int on = -1;
    if (on < 0) { const char *env = getenv("BIOSHOCK_MIX_WAIT"); on = !env || atoi(env) != 0; }
    if (!on || !mixing || stop_round != mix_round || pthread_equal(mixer, pthread_self())) return;
    const uint32_t round = mix_round;
    int late = 0;
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += 100000000;
    if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; ++until.tv_sec; }
    const uint64_t start = offlock_ns();
    void_blocking_begin();
    pthread_mutex_lock(&mix_lock);
    while (!late && __atomic_load_n(&mixing, __ATOMIC_ACQUIRE) && __atomic_load_n(&mix_round, __ATOMIC_RELAXED) == round)
        late = pthread_cond_timedwait(&mix_done, &mix_lock, &until) == ETIMEDOUT;
    pthread_mutex_unlock(&mix_lock);
    void_blocking_end();
    waits_late += (uint32_t)late;
    if (late) stop_round = round - 1u;   /* a mix that hangs is waited for once, not at every release in it */
    if (++waits <= 4u || !(waits & 63u) || late)
        void_log("[offlock] a sound was released during the mix that played it: waited %.1f ms (%u times, %u without the end)", (offlock_ns() - start) / 1e6, waits, waits_late);
}

/* The flag word of a DSP unit (+110): the game's side sets and clears bits while the mix beside the machine does the same. One instruction on the
 * original's processor; the copy of the mix does its part alike (tools/offlock_sources.py). */
void void_bs2_unit_or(uint32_t at, uint32_t bits) { __atomic_fetch_or((uint32_t *)GPTR(at), bits, __ATOMIC_RELAXED); }
void void_bs2_unit_and(uint32_t at, uint32_t bits) { __atomic_fetch_and((uint32_t *)GPTR(at), bits, __ATOMIC_RELAXED); }

/* ---- the way back under the machine, for one call of the mix; the target is any guest function or import */
static struct { uint32_t va; uint64_t calls; } way_out[24];      /* only written with the machine */
static uint64_t ways_out;
static int mix_comparing;                                       /* the copy runs with the machine */
void void_bs2_offlock_out(uint32_t va, void (*store)(void), void (*load)(void))
{
    if (!mix_comparing) void_blocking_end();
    store();
    ++ways_out;
    for (unsigned i = 0; i < sizeof way_out / sizeof *way_out; ++i) {
        if (way_out[i].va && way_out[i].va != va) continue;
        way_out[i].va = va;
        if (++way_out[i].calls == 1u) void_log("[offlock] FMOD mix: %08X is called under the machine", va);
        break;
    }
    recomp_lookup(va)();
    load();
    if (!mix_comparing) void_blocking_begin();
}
static void ways_log(void)
{
    char text[24 * 24];
    size_t at = 0;
    text[0] = 0;
    for (unsigned i = 0; i < sizeof way_out / sizeof *way_out && way_out[i].va; ++i)
        at += (size_t)snprintf(text + at, sizeof text - at, " %08X:%llu", way_out[i].va, (unsigned long long)way_out[i].calls);
    void_log("[offlock] FMOD mix: %llu calls back under the machine%s", (unsigned long long)ways_out, text);
}

/* ---- compare mode: undo log of 64-byte lines; only the machine holder uses it */
#define UNDO_LINES (1u << 17)
typedef struct { uint32_t line; uint8_t old[64], mine[64]; } undo_line;
static undo_line *undo;
static uint32_t *undo_slot;          /* 1 + index into undo, open addressing */
static uint32_t undo_used, undo_last = 0xFFFFFFFFu, undo_full;

static void undo_touch(uint32_t line)
{
    if (line == undo_last) return;
    undo_last = line;
    uint32_t at = (line * 2654435761u) >> 14;
    for (;; at = (at + 1u) & (2u * UNDO_LINES - 1u)) {
        if (!undo_slot[at]) break;
        if (undo[undo_slot[at] - 1u].line == line) return;
    }
    if (undo_used == UNDO_LINES) { undo_full = 1; return; }
    undo[undo_used].line = line;
    memcpy(undo[undo_used].old, GPTR(line << 6), 64);
    undo_slot[at] = ++undo_used;
}

/* The access size is unknown here: up to 16 bytes from va on. */
void *void_offlock_touch(uint32_t va)
{
    undo_touch(va >> 6);
    if ((va & 63u) > 48u && ((va & 4095u) <= 4080u || void_vm_readable((va | 4095u) + 1u, 1))) undo_touch((va + 15u) >> 6);
    return GPTR(va);
}

void void_offlock_touch_range(uint32_t va, uint32_t size)
{
    if (size) for (uint32_t line = va >> 6; line <= (va + size - 1u) >> 6; ++line) undo_touch(line);
}

extern __thread int void_no_loop_yield;

static int compare(int tree)
{
    static int in_use;   /* the first run let two decoders share the log: the original's loops give the machine away */
    if (in_use) return 0;
    in_use = 1; ++void_no_loop_yield;
    static uint64_t calls[TREES], bad[TREES], lines[TREES], left;
    static uint32_t low[TREES] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu }, high[TREES];
    if (!undo) {
        undo = malloc(sizeof *undo * UNDO_LINES);
        undo_slot = malloc(sizeof *undo_slot * 2u * UNDO_LINES);
        if (!undo || !undo_slot) void_fatal("no memory for the off-lock comparison");
    }
    memset(undo_slot, 0, sizeof *undo_slot * 2u * UNDO_LINES);
    undo_used = undo_full = 0; undo_last = 0xFFFFFFFFu;
    void_regs before, mine, theirs;
    memset(&before, 0, sizeof before); memset(&mine, 0, sizeof mine); memset(&theirs, 0, sizeof theirs);
    void_regs_save(&before);
    const uint64_t out = ways_out;
    mix_comparing = tree == MIX;
    compare_copy[tree].load(); compare_copy[tree].run(); compare_copy[tree].store();
    mix_comparing = 0;
    if (ways_out != out) {                  /* it called something that must not happen twice: this result stays */
        if (++left == 1u || !(left & 1023u)) void_log("[offlock] %s: %llu blocks not compared", names[tree], (unsigned long long)left);
        --void_no_loop_yield; in_use = 0;
        return 1;
    }
    void_regs_save(&mine);
    for (uint32_t i = 0; i < undo_used; ++i) {
        void *at = GPTR(undo[i].line << 6);
        memcpy(undo[i].mine, at, 64);
        if (memcmp(undo[i].mine, undo[i].old, 64)) memcpy(at, undo[i].old, 64);
    }
    void_regs_load(&before);
    offlock_inner = 1; original[tree](); offlock_inner = 0;
    void_regs_save(&theirs);
    /* Below esp the stack is dead: the original calls native leaves there, which leave other remains than lifted code. */
    uint32_t different = 0, first = 0, dead = 0;
    for (uint32_t i = 0; i < undo_used; ++i) {
        uint32_t va = undo[i].line << 6;
        if (memcmp(undo[i].mine, GPTR(va), 64)) {
            if (va + 64u <= theirs.esp && theirs.esp - va <= 0x20000u) ++dead;
            else if (!different++) first = va;
        }
        else if (memcmp(undo[i].old, undo[i].mine, 64)) {   /* written memory outside the image */
            if (va < low[tree]) low[tree] = va;
            if (va > high[tree]) high[tree] = va;
        }
    }
    int regs = mine.eax != theirs.eax || mine.esp != theirs.esp || mine.ebx != theirs.ebx || mine.esi != theirs.esi ||
               mine.edi != theirs.edi || mine.ebp != theirs.ebp || mine.fpu_cw != theirs.fpu_cw || mine.fp_top != theirs.fp_top;
    lines[tree] += undo_used;
    if ((different || regs || undo_full) && ++bad[tree] <= 12)
        void_log("[offlock] %s differs: %u lines of %u (first %08X, esp %08X, dead stack %u), registers %s, log full %u, eax %08X / %08X", names[tree],
                 different, undo_used, first, theirs.esp, dead, regs ? "DIFFERENT" : "equal", undo_full, mine.eax, theirs.eax);
    if (++calls[tree] == 1u || !(calls[tree] & (log_every_compare[tree] - 1u)))
        void_log("[offlock] %s compare: %llu calls, %llu different, %llu lines looked at, written %08X..%08X", names[tree],
                 (unsigned long long)calls[tree], (unsigned long long)bad[tree], (unsigned long long)lines[tree], low[tree], high[tree]);
    --void_no_loop_yield; in_use = 0;
    return 1;
}

/* tree 0 FMOD's MP3 frame, 1 Bink, 2 FMOD's mix; 1 = done, the registers hold the state at the original's return. */
int void_bs2_offlock(int tree)
{
    if (offlock_inner) return 0;
    if (offlock_mode < 0) {
        const char *env = getenv("BIOSHOCK_OFFLOCK");
        offlock_mode = env && *env ? atoi(env) : 3; /* not FMOD: see above */
        void_log("[offlock] BIOSHOCK_OFFLOCK=%d", offlock_mode);
    }
    if (tree == MIX) {
        if (mix_mode < 0) {
            const char *env = getenv("BIOSHOCK_OFFLOCK_MIX");
            mix_mode = env && *env ? atoi(env) : 0;
            void_log("[offlock] BIOSHOCK_OFFLOCK_MIX=%d", mix_mode);
        }
        if (mix_mode == 2) return compare(tree);
        if (mix_mode != 1) return 0;
    } else {
        if (offlock_mode == 4) return compare(tree);
        if (offlock_mode != 1 && offlock_mode != 2 + tree) return 0;
    }
    if (!void_machine_is_owned()) return 0;
    offlock_copy *copy = NULL;
    for (int i = 0; i < 2 && !copy; ++i)
        if (copies[tree][i].run && !__atomic_exchange_n(&copies[tree][i].busy, 1, __ATOMIC_ACQUIRE)) copy = &copies[tree][i];
    if (!copy) { ++stat_of[tree].busy; return 0; }
    copy->load();
    void_blocking_begin();
    void_guest_offload_begin();
    uint64_t start = offlock_ns();
    copy->run();
    uint64_t done = offlock_ns();
    /* The mixer has nothing else to do that needs the fast core: it comes back to the machine from where it is, instead of
     * waiting for the main thread's core first, and stays there until the next block. */
    if (tree != MIX) void_guest_offload_end();
    void_blocking_end();
    copy->store();
    __atomic_store_n(&copy->busy, 0, __ATOMIC_RELEASE);
    stat_of[tree].run_ns += done - start;
    stat_of[tree].back_ns += offlock_ns() - done;
    if (tree == MIX && !((stat_of[tree].calls + 1u) & (log_every[tree] - 1u))) ways_log();
    if (++stat_of[tree].calls == 1u || !(stat_of[tree].calls & (log_every[tree] - 1u)))
        void_log("[offlock] %s: %llu beside the machine, %llu under it (no copy free), mean %.0f us, back in %.0f us", names[tree],
                 (unsigned long long)stat_of[tree].calls, (unsigned long long)stat_of[tree].busy,
                 stat_of[tree].run_ns / 1e3 / stat_of[tree].calls, stat_of[tree].back_ns / 1e3 / stat_of[tree].calls);
    return 1;
}
