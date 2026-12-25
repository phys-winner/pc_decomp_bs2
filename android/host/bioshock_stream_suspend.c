#include "host.h"
#if !BS2_BS1_HOOKS
#include <errno.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include <string.h>

extern int void_machine_is_owned(void);

/* QA only: wall-clock milestones for a PausePC opening. The render and Bink
 * threads run independently of the game thread, so snapshot under a mutex;
 * never hold it across guest calls or logging. Missing milestones print -1. */
static pthread_mutex_t pause_trace_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t pause_trace_time[15], pause_trace_request, pause_trace_input;
static int pause_trace_active;
int void_bs2_pause_trace_enabled(void)
{
    static int on = -1;
    int v = __atomic_load_n(&on, __ATOMIC_ACQUIRE);
    if (v < 0) {
        const char *s = getenv("BIOSHOCK_PAUSE_TRACE");
        v = s && !strcmp(s, "1");
        __atomic_store_n(&on, v, __ATOMIC_RELEASE);
    }
    return v;
}
void void_bs2_pause_trace_request(void)
{
    if (!void_bs2_pause_trace_enabled()) return;
    pthread_mutex_lock(&pause_trace_lock);
    pause_trace_request = void_monotonic_ns();
    pthread_mutex_unlock(&pause_trace_lock);
}
void void_bs2_pause_trace_begin(void)
{
    if (!void_bs2_pause_trace_enabled()) return;
    pthread_mutex_lock(&pause_trace_lock);
    memset(pause_trace_time, 0, sizeof pause_trace_time);
    pause_trace_time[0] = void_monotonic_ns();
    pause_trace_input = pause_trace_request && pause_trace_time[0] >= pause_trace_request &&
                        pause_trace_time[0] - pause_trace_request < 1000000000ull ? pause_trace_request : 0;
    pause_trace_request = 0;
    pause_trace_active = 1;
    pthread_mutex_unlock(&pause_trace_lock);
}
void void_bs2_pause_trace_mark(unsigned event)
{
    if (!void_bs2_pause_trace_enabled() || !event || event >= 15) return;
    pthread_mutex_lock(&pause_trace_lock);
    if (pause_trace_active && !pause_trace_time[event] &&
        (event != 10 || pause_trace_time[9]) && (event != 11 || pause_trace_time[10]) &&
        (event != 14 || !pause_trace_time[2])) pause_trace_time[event] = void_monotonic_ns();
    pthread_mutex_unlock(&pause_trace_lock);
}
void void_bs2_pause_trace_present(void)
{
    if (!void_bs2_pause_trace_enabled()) return;
    uint64_t t[15], input;
    pthread_mutex_lock(&pause_trace_lock);
    /* Ignore the startup PausePC setup, which is not a gameplay pause. */
    if (!pause_trace_active || !pause_trace_time[2] || !pause_trace_time[3] || !pause_trace_time[12]) {
        pthread_mutex_unlock(&pause_trace_lock); return;
    }
    pause_trace_time[13] = void_monotonic_ns();
    memcpy(t, pause_trace_time, sizeof t);
    input = pause_trace_input;
    pause_trace_active = 0;
    pthread_mutex_unlock(&pause_trace_lock);
    double ms[14];
    for (unsigned i = 1; i < 15; ++i)
        ms[i-1] = t[i] >= t[0] && t[i] ? (double)(t[i] - t[0]) / 1e6 : -1.;
    double input_ms = input ? (double)(t[0] - input) / 1e6 : -1.;
    void_log("[pause-trace] offsets_ms escape_to_setup=%.3f setup_pre_setres=%.3f setup_finished=%.3f play=%.3f stream_begin=%.3f stream_end=%.3f second_begin=%.3f second_end=%.3f postcall_begin=%.3f postcall_end=%.3f bink_open_begin=%.3f bink_open_end=%.3f decode_end=%.3f ui_active=%.3f present=%.3f",
             input_ms,ms[0],ms[13],ms[1],ms[2],ms[3],ms[4],ms[5],ms[6],ms[7],ms[8],ms[9],ms[10],ms[11],ms[12]);
}


/* A guest thread that only waits for a word to change does not need the machine to look at it. Three threads took it 70 to 210
 * times a second each to find nothing (hold7.log, 2026-12-23: a quarter of all hand-overs on the prime core). They look
 * without it now, by one relaxed load, and take it when there is something to do or the time is over. The word lies in the
 * thread's own object, which lives as long as the thread. BIOSHOCK_QUIET_POLLS: 1 or absent this, 0 as before. */
static int quiet_polls(void)
{
    static int on = -1; /* serialized by the guest machine */
    if (on < 0) {
        const char *value = getenv("BIOSHOCK_QUIET_POLLS");
        on = !(value && *value == '0');
        void_log("[polls] waiting guest threads look %s", on ? "without the machine" : "with the machine, as before");
    }
    return on;
}
static inline uint32_t peek(uint32_t va) { return __atomic_load_n((const uint32_t *)GPTR(va), __ATOMIC_RELAXED); }
static void nap(uint64_t ns)
{
    struct timespec delay = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
}
/* Until the flag at va is set or the deadline is reached, looking every 10 ms. */
static void quiet_wait(uint32_t va, uint64_t deadline)
{
    void_blocking_begin();
    for (uint64_t now; !peek(va) && (now = void_monotonic_ns()) < deadline;) nap(deadline - now < 10000000ull ? deadline - now : 10000000ull);
    void_blocking_end();
}

/* FMOD's geometry thread 10F80688 takes one request per round from the list at this+12C and calls Sleep(1) when there was
 * none (10F8074F). The first look comes after 1 ms, the next ones every 4 ms, and the guest goes on when the list has an
 * entry (the test of 10F80514) or after 100 ms. */
int void_bs2_fmod_idle(uint32_t self)
{
    if (!quiet_polls() || !void_machine_is_owned() || self < 0x10000u || self > UINT32_MAX - 0x140u || !void_vm_readable(self + 0x12Cu, 8)) return 0;
    const uint32_t head = self + 0x12Cu;
    const uint64_t deadline = void_monotonic_ns() + 100000000ull;
    void_blocking_begin();
    nap(1000000ull);
    while (peek(head) == head && peek(head + 4u) == head && void_monotonic_ns() < deadline) nap(4000000ull);
    void_blocking_end();
    return 1;
}

/* File Streaming's independent idle sleep at 10D13910: only handle the
 * 100-ms idle branch, not Sleep(0). A suspend request is consumed by the
 * guest at 10D13918; we merely wake it early to run that original code.
 * On by default; =0 restores the plain sleep. */
int void_bs2_file_stream_suspend_sleep(uint32_t worker, uint32_t sleep_bits)
{
    static int enabled = -1; /* serialized by the guest machine */
    if (!void_machine_is_owned()) return 0;
    if (enabled < 0) {
        const char *value = getenv("BIOSHOCK_FILE_STREAM_SUSPEND_WAKE");
        enabled = !(value && *value == '0');
        void_log("[loading] BS2 file-stream suspend wake %s (10 ms poll)", enabled ? "enabled" : "disabled");
    }
    if (!enabled || sleep_bits != 0x3dcccccdu || worker < 0x10000u || worker > UINT32_MAX - 0x40u ||
        !void_vm_readable(worker, 0x40) || !void_vm_readable(0x119A5318u, 4) ||
        MEM32(0x119A5318u) != worker) return 0;
    uint64_t deadline = void_monotonic_ns() + 100000000ull;
    if (quiet_polls()) { quiet_wait(worker + 0x38u, deadline); g_eax = 0; return 1; }
    for (;;) {
        if (!void_vm_readable(worker, 0x40) || MEM32(0x119A5318u) != worker) break;
        if (MEM32(worker + 0x38)) break;
        uint64_t now = void_monotonic_ns();
        if (now >= deadline) break;
        uint64_t ns = deadline - now;
        if (ns > 10000000ull) ns = 10000000ull;
        struct timespec delay = { 0, (long)ns };
        void_blocking_begin();
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
        void_blocking_end();
    }
    g_eax = 0;
    return 1;
}

/* File Streaming's paused loop sleeps 0.1 ms, truncated to Sleep(0) by the
 * guest, and repeatedly reacquires the machine. While its suspension ack is
 * set, actually yield for 50 us; the guest still checks resume and owns all
 * state changes. On by default; =0 restores the spin.
 * With the map or the pause menu open the suspension lasts for seconds, and 50 us
 * naps took the machine about 3000 times a second. After 5 ms of one suspension
 * the nap is 1 ms, the longest delay a resume can see; =1 keeps 50 us. */
int void_bs2_file_stream_paused_yield(uint32_t worker, uint32_t sleep_bits)
{
    static int enabled = -1;
    if (!void_machine_is_owned()) return 0;
    if (enabled < 0) {
        const char *value = getenv("BIOSHOCK_FILE_STREAM_PAUSED_BACKOFF");
        enabled = value && (*value == '0' || *value == '1') ? *value - '0' : 2;
        void_log("[loading] BS2 suspended file-stream backoff %s", !enabled ? "disabled" : enabled == 1 ? "50 us" : "50 us, then 1 ms");
    }
    if (!enabled || sleep_bits != 0x38d1b717u || worker < 0x10000u || worker > UINT32_MAX - 0x40u ||
        !void_vm_readable(worker, 0x40) || !void_vm_readable(0x119A5318u, 4) ||
        MEM32(0x119A5318u) != worker || !MEM32(worker + 0x3c)) return 0;
    static uint64_t since, last_end; /* serialized by the guest machine; one worker */
    uint64_t now = void_monotonic_ns();
    if (!last_end || now - last_end > 1000000ull) since = now; /* the worker did something else: a new suspension */
    struct timespec delay = { 0, enabled == 2 && now - since > 5000000ull ? 1000000 : 50000 };
    void_blocking_begin();
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
    void_blocking_end();
    last_end = void_monotonic_ns();
    g_eax = 0;
    return 1;
}

/* At 10B888DC the content streamer has released its lock and sleeps 100 ms
 * before checking worker+24 (suspend request). PlayBackgroundBinkMovie waits
 * for worker+28 (suspended). Retain the full original delay unless a request
 * arrives; never bypass guest suspension.
 * Polling with the machine added up to ten handoffs per original 100 ms sleep. */
int void_bs2_stream_suspend_sleep(uint32_t worker)
{
    static int enabled = -1; /* serialized by the guest machine */
    if (!void_machine_is_owned()) return 0;
    if (enabled < 0) {
        const char *value = getenv("BIOSHOCK_STREAM_SUSPEND_WAKE");
        enabled = !(value && *value == '0');
        void_log("[loading] BS2 interruptible stream suspend sleep %s (10 ms poll)", enabled ? "enabled" : "disabled");
    }
    if (!enabled || worker < 0x10000u || worker > UINT32_MAX - 0x2cu ||
        !void_vm_readable(worker, 0x2c) || !void_vm_readable(0x118398E4u, 4) ||
        MEM32(0x118398E4u) != worker) return 0;
    uint64_t deadline = void_monotonic_ns() + 100000000ull;
    if (quiet_polls()) { quiet_wait(worker + 0x24u, deadline); g_eax = 0; return 1; }
    for (;;) {
        if (!void_vm_readable(worker, 0x2c) || MEM32(0x118398E4u) != worker) break;
        if (MEM32(worker + 0x24)) break;
        uint64_t now = void_monotonic_ns();
        if (now >= deadline) break;
        uint64_t ns = deadline - now;
        if (ns > 10000000ull) ns = 10000000ull;
        struct timespec delay = { 0, (long)ns };
        void_blocking_begin();
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
        void_blocking_end();
    }
    g_eax = 0; /* Sleep's return value */
    return 1;
}

/* PlayMovie sub_10A3A2D0 sleeps 0.2 s (0x10A3ADD2) with the guest machine idle every time the pause or map screen opens.
 * Wait for what it covers instead, the first decoded frame of the background movie, and never longer than the original:
 * [11843F6C] FAsyncBinkMovie, +0x40 its runnable, +0x24 = 1 after the first BinkDoFrame. An unexpected layout keeps the
 * original sleep. BIOSHOCK_MENU_OPEN_WAIT=200 restores it for a comparison. */
static int menu_movie_state(void)
{
    if (!void_vm_readable(0x11843F6Cu, 4)) return -1;
    uint32_t movie = MEM32(0x11843F6Cu);
    if (movie < 0x10000u || movie > UINT32_MAX - 0x44u || !void_vm_readable(movie, 0x44)) return -1;
    uint32_t runnable = MEM32(movie + 0x40);
    if (runnable < 0x10000u || runnable > UINT32_MAX - 0x28u || !void_vm_readable(runnable, 0x28)) return -1;
    return MEM32(runnable + 0x24) == 1;
}
int void_bs2_menu_open_sleep(void)
{
    static int enabled = -1; /* serialized by the guest machine */
    static unsigned logged;
    if (!void_machine_is_owned()) return 0;
    if (enabled < 0) { const char *v = getenv("BIOSHOCK_MENU_OPEN_WAIT"); enabled = !(v && !strcmp(v, "200")); }
    if (!enabled) return 0;
    uint64_t start = void_monotonic_ns();
    int state = menu_movie_state(), first = state;
    if (state < 0) {
        if (logged++ < 20) void_log("[menu-open] no background movie, original sleep");
        return 0;
    }
    while (state == 0 && void_monotonic_ns() - start < 200000000ull) {
        struct timespec delay = { 0, 1000000 };
        void_blocking_begin();
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
        void_blocking_end();
        state = menu_movie_state();
    }
    if (logged++ < 20) void_log("[menu-open] waited %.1f ms (was 200), movie state %d -> %d", (void_monotonic_ns() - start) / 1e6, first, state);
    g_eax = 0; /* appSleep returns nothing */
    return 1;
}

/* The loading and the saving screen are one object (FShockLoadingMovie); its Tick 10F1E600 runs once per picture on its
 * own thread, and the stop flag set there is its last picture. The touch overlay asks whether it covers the game. */
static uint64_t loading_until; /* CLOCK_MONOTONIC ns */
static unsigned loading_screens;
void void_bs2_loading_screen(int up)
{
    uint64_t now = void_monotonic_ns();
    if (now >= __atomic_load_n(&loading_until, __ATOMIC_ACQUIRE)) __atomic_fetch_add(&loading_screens, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&loading_until, now + (up ? 1500000000ull : 60000000ull), __ATOMIC_RELEASE);
}
/* Counts the screens so far: another number means that a level or a save may have been loaded in between (or only a save written). */
unsigned void_bs2_loading_screens(void) { return __atomic_load_n(&loading_screens, __ATOMIC_ACQUIRE); }
int void_bs2_loading_screen_up(void)
{
    return void_monotonic_ns() < __atomic_load_n(&loading_until, __ATOMIC_ACQUIRE);
}

/* SaveGame (10AB34A0) ends by waiting for the "Saving" screen's thread (runnable 115440A8). That thread draws the last
 * frame about 30 times a second and stops only when the screen is older than 3.0 s ([11543FB8]; a console rule), while
 * the save itself takes about 1.3 s here: the rest of the time the game stood still for nothing. One second keeps the
 * message readable. BIOSHOCK_SAVING_SCREEN_MS=<0..3000> (QA); 3000 is the game's own time. */
void void_bs2_saving_screen_start(uint32_t runnable)
{
    static long ms = -1; /* serialized by the guest machine */
    if (ms < 0) {
        const char *v = getenv("BIOSHOCK_SAVING_SCREEN_MS");
        ms = v ? atol(v) : 1000;
        if (ms < 0 || ms > 3000) ms = 1000;
        void_log("[saving-screen] at least %ld ms (the game: 3000)", ms);
    }
    /* The start time in seconds, moved back so that the game's own 3.0 s test passes after ms. */
    if (ms < 3000 && void_vm_writable(runnable + 0x48, 8)) *(double *)ADDR(runnable + 0x48) -= (double)(3000 - ms) / 1000.0;
}
#endif
