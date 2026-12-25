/* host/large_pages.c with a stand-in for the kernel's MADV_COLLAPSE: the move of code under running threads and the choice of guest blocks.
 *     clang --target=aarch64-linux-gnu -std=gnu11 -O1 -Iandroid/host -Iandroid/runtime -static -o /tmp/large tests/test_large_pages.c -lpthread
 *     qemu-aarch64 /tmp/large
 * (the large pages themselves only exist on a real kernel, the phone's log shows how many it gave.) */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stddef.h>
static int fake_advise(void *at, size_t size, int advice);
static int fake_present(void *at, size_t size, unsigned char *out);
#define LARGE_ADVISE fake_advise
#define LARGE_PRESENT fake_present
#include "../android/host/large_pages.c"
#include <stdarg.h>

static char last_log[512];
void void_log(const char *format, ...) { va_list a; va_start(a, format); vsnprintf(last_log, sizeof last_log, format, a); va_end(a); puts(last_log); }
int void_bs2_fmod_leaf(uint32_t v) { return (int)v; }
int void_bs2_skin_leaf(uint32_t v) { return (int)v; }
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)

/* ---- code: ten functions spread over 20 MiB of .text */
#define PAD(n) __asm__(".text\n.balign 4\n.fill 524288, 4, 0x90909090\n");
#define SPREAD(n) PAD(n) __attribute__((noinline)) int spread_##n(int x) { __asm__ volatile("" : "+r"(x)); return x * (n + 3) + n; }
SPREAD(0) SPREAD(1) SPREAD(2) SPREAD(3) SPREAD(4) SPREAD(5) SPREAD(6) SPREAD(7) SPREAD(8) SPREAD(9)
static int (*const spread[10])(int) = { spread_0, spread_1, spread_2, spread_3, spread_4, spread_5, spread_6, spread_7, spread_8, spread_9 };
static volatile int stop;
static volatile unsigned long rounds;
static void *runner(void *unused)
{
    (void)unused;
    while (!stop) { for (int i = 0; i < 10; ++i) CHECK(spread[i](7) == 7 * (i + 3) + i); ++rounds; }
    return NULL;
}

/* ---- the stand-in */
static int collapse_error, collapse_calls, collapse_fail_from = 1 << 30, advised;
static uintptr_t collapsed[4096];
static int fake_advise(void *at, size_t size, int advice)
{
    CHECK(size == LARGE && !((uintptr_t)at & (LARGE - 1)));
    if (advice == ADVISE_HUGE) { ++advised; return 0; }
    CHECK(advice == ADVISE_COLLAPSE);
    if (collapse_error && collapse_calls >= collapse_fail_from) { ++collapse_calls; errno = collapse_error; return -1; }
    collapsed[collapse_calls++ & 4095] = (uintptr_t)at;
    return 0;
}

/* ---- guest blocks */
static unsigned char there[GUEST_BLOCKS][512];
static int fake_present(void *at, size_t size, unsigned char *out) { (void)size; memcpy(out, there[((uintptr_t)at - VOID_GUEST_BASE) >> 21], 512); return 0; }
static uint8_t uniform[GUEST_BLOCKS];
int void_vm_block_uniform(uint32_t address, uint32_t size) { CHECK(size == LARGE && !(address & (LARGE - 1))); return uniform[address >> 21]; }

static int anonymous_blocks(uintptr_t lo, uintptr_t hi)        /* 2 MiB blocks of [lo, hi) that are executable and not backed by a file */
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512]; int n = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long a, b, inode; char prot[8];
        if (sscanf(line, "%lx-%lx %7s %*s %*s %lu", &a, &b, prot, &inode) == 4 && prot[2] == 'x' && !inode && a >= lo && b <= hi) n += (int)((b - a) >> 21);
    }
    fclose(f);
    return n;
}

int main(void)
{
    code_range r = { .inside = (uintptr_t)&code_block };
    CHECK(dl_iterate_phdr(code_object, &r));
    printf("segment %lx..%lx, .text from %lx\n", (long)r.segment_lo, (long)r.segment_hi, (long)r.text_lo);
    CHECK(r.text_lo > r.segment_lo && r.text_lo <= (uintptr_t)&main && (uintptr_t)spread[9] < r.segment_hi);
    pthread_t t[3];
    for (int i = 0; i < 3; ++i) pthread_create(&t[i], NULL, runner, NULL);
    while (rounds < 1000) usleep(1000);

    /* not supported: nothing moves */
    collapse_error = EINVAL; collapse_fail_from = 0;
    large_code(NULL, 0, 64u << 20);
    CHECK(collapse_calls == 1 && anonymous_blocks(r.segment_lo, r.segment_hi) == 0 && strstr(last_log, "code: 0 of 1"));
    /* one block refused for want of memory: the others move */
    collapse_error = 0; collapse_calls = 0;
    const uintptr_t anchor[1] = { (uintptr_t)spread[8] };
    large_code(anchor, 1, 4u << 20);
    const int few = anonymous_blocks(r.segment_lo, r.segment_hi);
    printf("4 MiB and an anchor: %d blocks\n", few);
    CHECK(few >= 3 && few <= 4 && few == collapse_calls);
    const unsigned long before = rounds;
    for (int again = 0; again < 20; ++again) large_code(NULL, 0, 64u << 20);        /* over and over under the running threads */
    const int all = (int)(((r.segment_hi & ~(LARGE - 1)) - ((r.segment_lo + LARGE - 1) & ~(LARGE - 1))) >> 21);
    printf("all: %d of %d blocks, %lu rounds meanwhile\n", anonymous_blocks(r.segment_lo, r.segment_hi), all, rounds - before);
    CHECK(anonymous_blocks(r.segment_lo, r.segment_hi) >= all - 1 && rounds > before);
    stop = 1;
    for (int i = 0; i < 3; ++i) pthread_join(t[i], NULL);

    /* guest: only uniform and nearly full blocks */
    CHECK(mmap((void *)(uintptr_t)VOID_GUEST_BASE, VOID_GUEST_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != MAP_FAILED);
    for (int b = 5; b < 25; ++b) {
        uniform[b] = b != 7;
        const int pages = b == 9 ? GUEST_PRESENT - 1 : b == 10 ? GUEST_PRESENT : b == 11 ? 0 : 512;
        for (int p = 0; p < pages; ++p) { *(volatile uint32_t *)GPTR(((uint32_t)b << 21) + 4096u * (uint32_t)p) = (uint32_t)(b * 1000 + p); there[b][p] = 1; }
    }
    collapse_calls = 0; collapse_error = 0;
    guest_pass g = large_guest_pass(0);
    printf("guest: wanted %d large %d failed %d\n", g.wanted, g.large, g.failed);
    CHECK(g.wanted == 17 && g.large == 17 && !g.failed && collapse_calls == 17);
    for (int i = 0; i < 17; ++i) { const long b = (long)((collapsed[i] - VOID_GUEST_BASE) >> 21); CHECK(uniform[b] && b != 9 && b != 11); }
    collapse_calls = 0; collapse_error = ENOMEM; collapse_fail_from = 4;
    g = large_guest_pass(0);
    CHECK(g.large == 4 && g.failed == 8 && g.error == ENOMEM && !large_unsupported);        /* gives up after eight in a row */
    collapse_calls = 0; collapse_error = EINVAL; collapse_fail_from = 4;
    g = large_guest_pass(0);
    CHECK(g.large == 4 && g.failed == 13 && !g.error && collapse_calls == 17);      /* blocks of more than one mapping: not a reason to stop */
    collapse_error = 0; CHECK(large_supported());
    collapse_error = ENOMEM; collapse_fail_from = 0; CHECK(large_supported());
    collapse_error = EINVAL; CHECK(!large_supported());
    large_unsupported = 1; collapse_calls = 0; advised = 0;
    g = large_guest_pass(0);
    CHECK(!collapse_calls && advised == 17 && g.wanted == 17 && !g.large);          /* old kernel: advice only */
    for (int b = 5; b < 25; ++b) if (uniform[b] && b != 11) CHECK(*(uint32_t *)GPTR(((uint32_t)b << 21) + 4096u * 77u) == (uint32_t)(b * 1000 + 77));
    puts("all checks passed");
    return 0;
}
