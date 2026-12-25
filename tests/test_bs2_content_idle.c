/* Host test includes the real adapter against a guest-memory/machine stub. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static uint32_t guest[256];
static int owned = 1, begins, ends, sleeps, interrupt_once;
#define BS2_BS1_HOOKS 0
static uint32_t *guest_word(uint32_t a) { assert(owned && a / 4u < 256); return &guest[a / 4u]; }
#define MEM32(a) (*guest_word(a))
int void_machine_is_owned(void) { return owned; }
void void_log(const char *s, ...) { (void)s; }
void void_blocking_begin(void) { assert(owned); owned = 0; ++begins; }
void void_blocking_end(void) { assert(!owned); owned = 1; ++ends; }
int test_nanosleep(const struct timespec *delay, struct timespec *remaining) {
    assert(!owned && delay->tv_sec == 0 && delay->tv_nsec > 0 && delay->tv_nsec <= 50000);
    ++sleeps;
    if (interrupt_once) { interrupt_once = 0; remaining->tv_sec = 0; remaining->tv_nsec = 25000; errno = EINTR; return -1; }
    return 0;
}
#define nanosleep test_nanosleep
#include "bioshock_loading.c"
#undef nanosleep
int main(int argc, char **argv) {
    const uint32_t worker = 64;
    int disabled = argc > 1 && !strcmp(argv[1], "off");
    assert(!setenv("BIOSHOCK_LOADING_BACKOFF", disabled ? "0" : "1", 1));
    owned = 0; void_bs2_content_idle(worker); assert(!begins); owned = 1;
    for (unsigned mask = 0; mask < 8; ++mask) {
        guest[(worker+0x18)/4] = mask & 1;
        guest[(worker+0x24)/4] = mask & 2;
        guest[(worker+0x28)/4] = mask & 4;
        uint32_t snapshot[256]; memcpy(snapshot, guest, sizeof guest);
        int before = begins;
        interrupt_once = 1;
        void_bs2_content_idle(worker);
        assert(begins - before == (!disabled && mask == 0));
        assert(owned && begins == ends && !memcmp(snapshot, guest, sizeof guest));
    }
    assert(sleeps == (disabled ? 0 : 2));
    return 0;
}
