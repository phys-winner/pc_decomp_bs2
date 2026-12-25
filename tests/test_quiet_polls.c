/* Waits that look without the machine (host/bioshock_stream_suspend.c, BIOSHOCK_QUIET_POLLS): they end soon after the word changes or at the
 * original deadline, take the machine once per wait, and never hold it while they sleep.  Usage: test_quiet_polls seed rounds */
#include <sys/mman.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "../android/host/bioshock_stream_suspend.c"

static int owned = 1; static uint32_t takes;
void void_log(const char *format, ...) { (void)format; }
int void_machine_is_owned(void) { return owned; }
int void_vm_readable(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= 0x12000000u; }
uint64_t void_monotonic_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#define CHECK(c, ...) do { if (!(c)) { printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)
void void_blocking_begin(void) { CHECK(owned, "released twice"); owned = 0; ++takes; }
void void_blocking_end(void) { CHECK(!owned, "taken twice"); owned = 1; }

enum { FILES = 0x10100000, CONTENT = 0x10200000, FMOD = 0x10300000 };
static uint32_t target, value; static uint64_t after, set_at;
static void *setter(void *arg)
{
    (void)arg;
    struct timespec d = { 0, (long)after }; nanosleep(&d, NULL);
    __atomic_store_n(&set_at, void_monotonic_ns(), __ATOMIC_RELEASE);
    __atomic_store_n((uint32_t *)GPTR(target), value, __ATOMIC_RELEASE);
    return NULL;
}
int main(int argc, char **argv)
{
    srand(argc > 1 ? atoi(argv[1]) : 1); const int rounds = argc > 2 ? atoi(argv[2]) : 30, quiet = quiet_polls();
    if (mmap(GPTR(0x10000000u), 0x2000000, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) return 2;
    MEM32(0x119A5318u) = FILES; MEM32(0x118398E4u) = CONTENT;
    uint32_t early = 0, whole = 0; double late_most = 0;
    for (int r = 0; r < rounds; ++r) {
        const int which = r % 3, never = rand() % 3 == 0;
        MEM32(FILES + 0x38) = MEM32(CONTENT + 0x24) = 0; MEM32(FMOD + 0x12C) = MEM32(FMOD + 0x130) = FMOD + 0x12C;
        target = which == 0 ? FILES + 0x38 : which == 1 ? CONTENT + 0x24 : FMOD + 0x12C + (rand() & 1) * 4;
        value = 1u + (uint32_t)(rand() % 5); after = (uint64_t)(rand() % 90) * 1000000ull; set_at = 0; takes = 0;
        pthread_t t; if (!never) pthread_create(&t, NULL, setter, NULL);
        const uint64_t start = void_monotonic_ns();
        g_eax = 77;
        const int done = which == 0 ? void_bs2_file_stream_suspend_sleep(FILES, 0x3dcccccdu) : which == 1 ? void_bs2_stream_suspend_sleep(CONTENT) : void_bs2_fmod_idle(FMOD);
        const uint64_t end = void_monotonic_ns(), at = __atomic_load_n(&set_at, __ATOMIC_ACQUIRE);
        CHECK(owned, "the machine was not taken back");
        if (which == 2 && !quiet) CHECK(!done && !takes, "handled although off");
        else {
            CHECK(done == 1 && (which == 2 || !g_eax), "result");
            CHECK(!quiet || takes == 1, "the machine changed hands %u times", takes);
            if (never) CHECK(end - start >= 99000000ull, "ended after %.1f ms without a reason", (end - start) / 1e6);
            if (at && at < end) { ++early; const double late = (end - at) / 1e6; if (late > late_most) late_most = late; } else { ++whole; CHECK(end - start >= 99000000ull, "ended early"); }
        }
        if (!never) pthread_join(t, NULL);
    }
    CHECK(!void_bs2_file_stream_suspend_sleep(FILES, 0) && !void_bs2_file_stream_suspend_sleep(FILES + 4, 0x3dcccccdu) && !void_bs2_stream_suspend_sleep(CONTENT + 4) && !void_bs2_fmod_idle(8), "a wait that is not known was handled");
    printf("quiet %d: %u waits ended by the word (at most %.1f ms after it), %u at the deadline\n", quiet, early, late_most, whole);
    return 0;
}
