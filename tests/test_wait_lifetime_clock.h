/* The clock cases: every timed wait of the host, with the wall clock moved by an hour 15 ms after its start. */
typedef struct { int unused; } ANativeWindow;
static void ANativeWindow_release(ANativeWindow *w) { (void)w; }
#include "offlock_region.inc"                                      /* offlock_ns, void_bs2_mix_begin .. void_bs2_mix_wait */
#include "window_region.inc"                                       /* window_lock, window_cond, void_android_window_ack, the wait of nativeSurface */

static uint32_t urgent_done;
static uint32_t urgent_on;                                              /* the thread is marked urgent; it gives the machine back only in its nap */
static uint32_t urgent_thread(uint32_t p)
{
    (void)p;
    void_machine_urgent(1); __atomic_store_n(&urgent_on, 1u, __ATOMIC_SEQ_CST); nap(1); urgent_done = 1;                /* comes back while the machine is held: the urgent wait */
    void_machine_urgent(0);
    return 0;
}
static uint32_t case_clock(uint32_t rounds)
{
    static const int64_t jumps[] = { 0, 3600000000000ll, -3600000000000ll };
    pthread_t dog; pthread_create(&dog, NULL, watchdog, NULL);
    for (int j = 0; j < 3; ++j) {
        ANativeWindow surface;
        for (int k = 0; k < 8; ++k) {
            __atomic_store_n(&t_wall_jump_ns, 0, __ATOMIC_SEQ_CST); jump_by = jumps[j];
            if (rounds && (int)rounds != k + 1) continue;           /* one wait only: a hang ends the process */
            uint32_t e = event(0, 0), t = timer(0), two[2] = { e, t };
            pthread_t jump; pthread_create(&jump, NULL, jumper, NULL);
            uint64_t start = now_ns();
            switch (k) {
            case 0: clock_what = "wait, 60 ms"; CHECK(wait1(e, 60) == 258u, "result"); clock_result(start, 60, 25); break;
            case 1: clock_what = "wait for a timer, no timeout"; timer_in(t, 60); CHECK(wait1(t, 0xFFFFFFFFu) == 0, "result"); clock_result(start, 60, 25); break;
            case 2: clock_what = "timer against a timeout"; timer_in(t, 60); CHECK(waitn(2, two, 0, 400) == 1, "result"); clock_result(start, 60, 25); break;
            case 3: clock_what = "message wait, 50 ms"; CHECK(void_wait_extra_cond(0, NULL, 50, no_message, NULL) == 258u, "result"); clock_result(start, 50, 25); break;
            case 4: {
                clock_what = "end of the mix, 100 ms";
                void_bs2_mix_begin(); mixer = jump; void_bs2_channel_stopped(); start = now_ns(); void_bs2_mix_wait(); clock_result(start, 100, 25); void_bs2_mix_end(); break; }
            case 5: clock_what = "surface given back, 1000 ms"; window = &surface; void_blocking_begin(); surface_gone(); void_blocking_end(); clock_result(start, 1000, 40); break;
            case 6: {                                               /* pokes of an urgent waiter, old hand-over (BIOSHOCK_MACHINE_HANDOVER=0) */
                clock_what = "pokes of an urgent waiter"; 
                /* A busy computer starts the thread late: hold the machine only when it is in its nap; its nap over before that = once more. */
                uint32_t u, pokes = 0;
                for (int k = 0; ; ++k) {
                    urgent_done = 0; __atomic_store_n(&urgent_on, 0u, __ATOMIC_SEQ_CST); u = thread(urgent_thread, 0);
                    while (!__atomic_load_n(&urgent_on, __ATOMIC_SEQ_CST)) { void_blocking_begin(); struct timespec d = { 0, 100000 }; nanosleep(&d, NULL); void_blocking_end(); }
                    if (!urgent_done || k == 20) break;
                    join(u);
                }
                uint64_t from = now_ns();
                while (now_ns() - from < 60000000ull || (pokes < 5u && now_ns() - from < 325000000ull)) {  /* longer on a full computer */            /* the machine is held; after the jump the asks for it must go on */
                    if (now_ns() - from < 25000000ull) { g_backedges = 0; pokes = 0; }
                    else if (__atomic_exchange_n(&g_backedges, 0, __ATOMIC_SEQ_CST)) ++pokes;
                }
                int bad = !urgent_done && pokes < 5u;
                printf("\n    %-34s jump %+5.0f s: %7u in %.0f ms%s", clock_what, (double)jump_by / 1e9, pokes, (now_ns() - from) / 1e6 - 25, bad ? "  WRONG" : urgent_done ? "  (not reached)" : "");
                fflush(stdout); clock_bad |= bad; join(u); break; }
            case 7: clock_what = "all: event unset, timer due"; timer_in(t, 5); CHECK(waitn(2, two, 1, 60) == 258u, "result"); clock_result(start, 60, 25); break;
            }
            void_blocking_begin(); pthread_join(jump, NULL); void_blocking_end();
            __atomic_store_n(&t_wall_jump_ns, 0, __ATOMIC_SEQ_CST);
            close_(e); close_(t);
        }
    }
    printf("\n  ");
    return 0;
}
