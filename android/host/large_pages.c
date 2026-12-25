/*
 * 2 MiB pages for the library's hot code and for the guest's memory.
 *
 *   BIOSHOCK_LARGE_PAGES       0 = off (default), 1 = code, 2 = guest memory, 3 = both
 *   BIOSHOCK_LARGE_PAGES_CODE  MiB of code from the start of .text (default 20: the profile-ordered hot part)
 *
 * The lifted code is flat: the two guest threads run through thousands of 4 KiB code pages and chase pointers through hundreds of MiB, far
 * more than the TLB of a core reaches. Nothing here changes what a byte contains; a block that the kernel does not give stays as it is.
 *
 * Code: a 2 MiB block of the file mapping is copied into anonymous memory, collapsed to one large page (MADV_COLLAPSE, Linux 6.1), made
 * executable and moved over the original with mremap. The move happens under the kernel's memory lock: a thread that runs in the block meanwhile
 * waits in its page fault and goes on with the same instructions.
 * Guest memory: blocks whose 512 guest pages are all committed with one protection and nearly all present are collapsed in place, a few per second.
 *
 * It all runs on one background thread with low priority. Side effects: ~28 MiB of the code are no longer backed by the file, and a profiler
 * that attributes samples by mapping sees them as anonymous memory (profile with 0 or 2).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "host.h"
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define LARGE ((size_t)2 << 20)
#define ADVISE_HUGE 14          /* MADV_HUGEPAGE */
#define ADVISE_COLLAPSE 25      /* MADV_COLLAPSE */
#ifndef LARGE_ADVISE            /* the test puts its own kernel here */
#define LARGE_ADVISE madvise
#define LARGE_PRESENT mincore
#endif

static uint64_t large_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }

/* AnonHugePages (KiB) of the mapping that contains at; at == 0: of the whole process */
static long large_kib(uintptr_t at)
{
    FILE *f = fopen(at ? "/proc/self/smaps" : "/proc/self/smaps_rollup", "re");
    char line[512];
    int inside = !at;
    long kib = -1;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long a, b;
        if (at && sscanf(line, "%lx-%lx ", &a, &b) == 2) inside = at >= a && at < b;
        else if (inside && sscanf(line, "AnonHugePages: %ld", &kib) == 1) break;
    }
    if (f) fclose(f);
    return kib;
}

/* ------------------------------------------------------------------ code */
typedef struct code_range { uintptr_t inside, segment_lo, segment_hi, text_lo; } code_range;
static int code_object(struct dl_phdr_info *info, size_t size, void *out)
{
    (void)size;
    code_range *r = out;
    uintptr_t lo = 0, hi = 0, table = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        const uintptr_t at = info->dlpi_addr + p->p_vaddr;
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X) && r->inside >= at && r->inside < at + p->p_filesz) { lo = at; hi = at + p->p_filesz; }
        if (p->p_type == PT_GNU_EH_FRAME) table = at;
    }
    if (!lo) return 0;
    r->segment_lo = lo; r->segment_hi = hi; r->text_lo = lo;
    /* .eh_frame_hdr is sorted by address, so its first entry is the first function of .text; before it lie read-only data */
    if (table) {
        const uint8_t *h = (const uint8_t *)table;
        int32_t count, first;
        memcpy(&count, h + 8, 4); memcpy(&first, h + 12, 4);
        const uintptr_t at = table + (uintptr_t)(intptr_t)first;
        if (h[0] == 1 && h[2] == 0x03 && h[3] == 0x3B && count > 0 && at >= lo && at < hi) r->text_lo = at;
    }
    return 1;
}

/* 0 = the block at address at (2 MiB aligned, all of it in the executable segment) is one large page now */
static int code_block(uintptr_t at)
{
    uint8_t *raw = mmap(NULL, 2 * LARGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return errno;
    uint8_t *copy = (uint8_t *)(((uintptr_t)raw + LARGE - 1) & ~(LARGE - 1));
    if (copy > raw) munmap(raw, (size_t)(copy - raw));
    if (copy + LARGE < raw + 2 * LARGE) munmap(copy + LARGE, (size_t)(raw + 2 * LARGE - copy - LARGE));
    int error = 0;
    LARGE_ADVISE(copy, LARGE, ADVISE_HUGE);
    memcpy(copy, (const void *)at, LARGE);
    if (LARGE_ADVISE(copy, LARGE, ADVISE_COLLAPSE)) {
        error = errno ? errno : EIO;
        if (error == EINVAL && large_kib((uintptr_t)copy) >= (long)(LARGE >> 10)) error = 0;      /* before 6.1: the first touch may have given one */
    }
    if (!error && mprotect(copy, LARGE, PROT_READ | PROT_EXEC)) error = errno;
    if (!error) {
        __builtin___clear_cache((char *)copy, (char *)copy + LARGE);
        if (memcmp(copy, (const void *)at, LARGE)) error = EIO;
    }
    if (!error && mremap(copy, LARGE, LARGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)at) == MAP_FAILED) error = errno;
    if (error) { munmap(copy, LARGE); return error; }
#ifdef PR_SET_VMA
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, at, LARGE, "bioshock code");
#endif
    return 0;
}

/* anchors: hand-written natives that lie behind the profile-ordered part */
static void large_code(const uintptr_t *anchors, int anchor_count, size_t code_bytes)
{
    code_range r = { .inside = (uintptr_t)&code_block };
    if (!dl_iterate_phdr(code_object, &r)) { void_log("[large pages] code: own library not found"); return; }
    const uintptr_t first = (r.segment_lo + LARGE - 1) & ~(LARGE - 1), end = r.segment_hi & ~(LARGE - 1);
    const uint64_t start = large_now_us();
    int wanted = 0, done = 0, error = 0;
    for (uintptr_t at = first; at < end; at += LARGE) {
        int hot = at + LARGE > r.text_lo && at < r.text_lo + code_bytes;
        for (int i = 0; i < anchor_count; ++i) hot |= anchors[i] >= at && anchors[i] < at + LARGE;
        if (!hot) continue;
        ++wanted;
        const int e = code_block(at);
        if (!e) { ++done; continue; }
        error = e;
        if (e != EAGAIN && e != EBUSY && e != ENOMEM) break;        /* not supported or not allowed: the same for every block */
    }
    void_log("[large pages] code: %d of %d blocks, .text at %p, %.0f ms%s%s", done, wanted, (void *)r.text_lo, (double)(large_now_us() - start) / 1000.0,
             error ? ", last error " : "", error ? strerror(error) : "");
}

/* ------------------------------------------------------------------ guest memory */
enum { GUEST_BLOCKS = 2048, GUEST_PRESENT = 480 };      /* of 512 pages: what is missing would be filled with zeroes */
typedef struct guest_pass { int wanted, large, fresh, failed, error; } guest_pass;
static int large_unsupported;                           /* no MADV_COLLAPSE: only advice for the kernel's own thread */

/* Whether the kernel knows MADV_COLLAPSE at all: on a mapping of our own. */
static int large_supported(void)
{
    uint8_t *raw = mmap(NULL, 2 * LARGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return 1;
    uint8_t *at = (uint8_t *)(((uintptr_t)raw + LARGE - 1) & ~(LARGE - 1));
    for (size_t i = 0; i < LARGE; i += 4096) *(volatile uint8_t *)(at + i) = 1;
    const int refused = LARGE_ADVISE(at, LARGE, ADVISE_COLLAPSE) && errno == EINVAL;
    munmap(raw, 2 * LARGE);
    return !refused;
}

static guest_pass large_guest_pass(unsigned pause_us)
{
    guest_pass r = { 0 };
    int in_a_row = 0;
    for (uint32_t b = 0; b < GUEST_BLOCKS && in_a_row < 8; ++b) {
        unsigned char present[LARGE >> 12];
        if (!void_vm_block_uniform(b << 21, (uint32_t)LARGE)) continue;
        void *at = GPTR(b << 21);
        if (LARGE_PRESENT(at, LARGE, present)) continue;
        int pages = 0;
        for (size_t i = 0; i < sizeof present; ++i) pages += present[i] & 1;
        if (pages < GUEST_PRESENT) continue;
        ++r.wanted;
        if (large_unsupported) { LARGE_ADVISE(at, LARGE, ADVISE_HUGE); continue; }
        const uint64_t start = large_now_us();
        if (LARGE_ADVISE(at, LARGE, ADVISE_COLLAPSE)) {
            const int e = errno;
            ++r.failed;
            if (e == EINVAL) continue;                  /* more than one mapping of the kernel in this block: stays as it is */
            r.error = e; ++in_a_row;                    /* no large page to be had at the moment */
            if (pause_us) usleep(pause_us);
            continue;
        }
        in_a_row = 0; ++r.large;
        if (large_now_us() - start < 100) continue;     /* it was a large page already */
        ++r.fresh;
        if (pause_us) usleep(pause_us);                 /* a collapse holds the memory lock for the copy of 2 MiB */
    }
    return r;
}

static int large_mode, large_code_mib = 20;
extern int void_bs2_fmod_leaf(uint32_t), void_bs2_skin_leaf(uint32_t);
extern int void_bs2_set_texture(void) __attribute__((weak));    /* render10/r10_engine_bs2.c, when it is built in */

static void *large_worker(void *unused)
{
    (void)unused;
    pthread_setname_np(pthread_self(), "large-pages");
    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    const long count = sysconf(_SC_NPROCESSORS_CONF);
    for (long c = 0; c + 1 < count; ++c) CPU_SET((int)c, &cpus);        /* not on the guest's core */
    if (count > 1) sched_setaffinity(0, sizeof cpus, &cpus);
    setpriority(PRIO_PROCESS, 0, 10);
    if (large_mode & 1) {
        const uintptr_t anchors[] = { (uintptr_t)&void_bs2_fmod_leaf, (uintptr_t)&void_bs2_set_texture, (uintptr_t)&void_bs2_skin_leaf };
        large_code(anchors, (int)(sizeof anchors / sizeof *anchors), (size_t)large_code_mib << 20);
    }
    if (!(large_mode & 2)) return NULL;
    int bad = 0, last_large = -1;
    large_unsupported = !large_supported();
    sleep(10);
    for (;;) {
        const guest_pass r = large_guest_pass(15000);
        if (r.fresh || r.large != last_large)
            void_log("[large pages] guest: %d of %d full blocks, %d new, %d failed%s%s; process %ld MiB%s", r.large, r.wanted, r.fresh, r.failed,
                     r.error ? ", last error " : "", r.error ? strerror(r.error) : "", large_kib(0) >> 10, large_unsupported ? " (advice only)" : "");
        last_large = r.large;
        bad = r.error && !r.fresh ? bad + 1 : 0;
        if (bad == 5) { void_log("[large pages] guest: the kernel has none to give, stopped"); return NULL; }
        sleep(bad ? 60 : 5);
    }
}

void void_large_pages_start(void)
{
    const char *mode = getenv("BIOSHOCK_LARGE_PAGES"), *mib = getenv("BIOSHOCK_LARGE_PAGES_CODE");
    large_mode = mode && *mode ? atoi(mode) & 3 : 0;
    if (mib && *mib && atoi(mib) >= 0 && atoi(mib) <= 256) large_code_mib = atoi(mib);
    if (!large_mode) return;
    if (sysconf(_SC_PAGESIZE) != 4096) { void_log("[large pages] page size %ld: not used", sysconf(_SC_PAGESIZE)); return; }
    pthread_t thread;
    if (!pthread_create(&thread, NULL, large_worker, NULL)) pthread_detach(thread);
}
