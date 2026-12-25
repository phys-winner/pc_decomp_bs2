/* BioShock 2: Havok's broadphase job waits for the other physics jobs with a busy loop.
 *
 * Two loops (112709B0, 111C68A3; a third, 11273062, is in a function nobody calls) re-read one byte until another physics thread stores 1 or 2
 * there. On a PC that costs one core for a few microseconds. Here one guest thread runs at a time: while the loop spins,
 * nobody can store the byte. The loop hands the machine over only every 0x10000 rounds and only to a thread that already
 * queues for it; a thread just woken by a released critical section still has to get onto the same big core first, and
 * the spinning thread kept that core for 30-110 ms (row 9 of the test saves, about every second run, 2026-12-22).
 *
 * BIOSHOCK_PHYSICS_SPIN: 1 (default) gives the machine away and naps until the byte is set; 2 = the same with
 * statistics; 0 = the original loop with statistics, for comparison. */
#include "host.h"
extern int void_machine_is_owned(void);
#include <errno.h>
#include <stdlib.h>
#include <time.h>

extern void (*recomp_yield_hook)(void);

static int spin_done(uint32_t flag, uint32_t lowest)
{
    uint8_t value = *(volatile uint8_t *)GPTR(flag);
    return value == 2 || value == lowest;
}

/* flag: guest address of the byte; lowest: the smallest value that ends the wait (1 or 2). The caller owns the machine,
 * its registers are in the globals; on return the guest loop reads the byte once more and leaves by itself. */
void void_bs2_physics_spin(uint32_t flag, uint32_t lowest)
{
    static int mode = -1;                       /* everything static here is serialized by the guest machine */
    static unsigned count, slow;
    static uint64_t total, longest, reported;
    if (!void_machine_is_owned() || !void_vm_readable(flag, 1)) return;
    if (mode < 0) {
        const char *value = getenv("BIOSHOCK_PHYSICS_SPIN");
        mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
        void_log("[physics] broadphase wait: %s", mode ? "gives the machine away" : "original busy loop");
    }
    uint64_t start = mode != 1 ? void_monotonic_ns() : 0;
    if (mode) {
        while (!spin_done(flag, lowest)) {
            struct timespec delay = { 0, 30000 };
            void_blocking_begin();
            while (nanosleep(&delay, &delay) && errno == EINTR) {}
            void_blocking_end();
        }
        if (mode == 1) return;
    } else {
        for (uint32_t rounds = 0; !spin_done(flag, lowest);)
            if (++rounds >= 0x10000u) { rounds = 0; if (recomp_yield_hook) recomp_yield_hook(); }
    }
    uint64_t now = void_monotonic_ns(), spent = now - start;
    ++count; total += spent;
    if (spent > longest) longest = spent;
    if (spent >= 10000000ull) { ++slow; void_log("[physics] broadphase wait %.1f ms (thread %u)", (double)spent / 1e6, void_thread_id()); }
    if (now - reported >= 5000000000ull) {
        void_log("[physics] broadphase waits: %u, %.1f ms together, longest %.1f ms, over 10 ms: %u", count,
                 (double)total / 1e6, (double)longest / 1e6, slow);
        reported = now; count = slow = 0; total = longest = 0;
    }
}
