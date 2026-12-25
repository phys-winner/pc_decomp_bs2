/* android/host/bioshock_list_find.c (compiled in) behind its seams against the untouched lifted 10973720 (append if absent), with a model of the allocator.
 *   test SEED ROUNDS MODE | ... bench
 * After every call: eax, saved registers, esp, the list with both buffers, the caller's stack. ecx, edx and the flags are scratch and not compared. */
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#include "bs2_lifted.h"
#include <stdarg.h>
#include <time.h>
static char last_log[512];
#include "bioshock_list_find.c"
void void_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); }
void sub_10973720(void), seamed_10973720(void);
uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;

#define TEB 0x20000000u
#define ALLOCATOR 0x20010000u
#define LIST 0x20060000u            /* header, item, then two buffers; the second ends with its page */
#define BUFFER(i) (LIST + 0x1000u + (i) * 0x8000u)
#define LIST_SIZE 0x11000u
#define STACK 0x20100000u
#define ESP (STACK + 0x1F000u)
#define FN_REALLOC 0x0F000080u
#define ARG(i) MEM32(g_esp + 4u + 4u * (i))
static void again(void)
{
    const uint32_t from = ARG(0), to = from < BUFFER(1) ? BUFFER(1) : BUFFER(0);
    const uint32_t left = LIST + LIST_SIZE - from;
    memcpy(GPTR(to), GPTR(from), left < 0x6000 ? left : 0x6000);
    g_esp += 16; g_eax = to; g_ecx = 0xC0C0C0C0u; g_edx = 0xD0D0D0D0u;
}
void (*lifted_host_lookup(uint32_t va))(void) { return va == FN_REALLOC ? again : NULL; }
static void fail(const char *what, unsigned round) { fprintf(stderr, "%s: round %u, count %d; %s\n", what, round, (int)MEM32(LIST + 4), last_log); exit(1); }
static unsigned now;
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    fail("fault", now);
    return 0;
}
int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    AddVectoredExceptionHandler(1, on_fault);
    lifted_reserve();
    const uint32_t ranges[][2] = { { TEB, 0x2000 }, { ALLOCATOR, 0x1000 }, { LIST, LIST_SIZE }, { STACK, 0x20000 }, { 0x1183F000u, 0x1000 }, { 0x20200000u, 0x20000 } };
    for (unsigned i = 0; i < sizeof ranges / sizeof *ranges; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); return 2; }
    MEM32(0x1183F5F0u) = ALLOCATOR; MEM32(ALLOCATOR) = ALLOCATOR + 0x100; MEM32(ALLOCATOR + 0x10C) = FN_REALLOC;
    g_fs_base = TEB + 0x1000u;
    rng_state = (uint32_t)atoi(argv[1]) * 2654435761u | 1u;
    const unsigned rounds = (unsigned)atoi(argv[2]);
    if (void_bs2_list_find(BUFFER(0), 1, 0) != 0 || list_mode != 1) { fprintf(stderr, "not on by default\n"); return 4; }
    list_mode = atoi(argv[3]);
    if (argc > 4) {
        double t[2];
        for (uint32_t i = 0; i < 18600; ++i) MEM32(0x20200000u + i * 4) = i + 1;
        MEM32(LIST) = 0x20200000u; MEM32(LIST + 4) = MEM32(LIST + 8) = 18600; MEM32(LIST + 0x10) = 18600;
        for (int k = 0; k < 2; ++k) {
            const clock_t from = clock();
            for (unsigned i = 0; i < rounds; ++i) { g_esp = ESP; MEM32(ESP + 4) = LIST + 0x10; g_ecx = LIST; if (k) seamed_10973720(); else sub_10973720(); }
            t[k] = (double)(clock() - from) / CLOCKS_PER_SEC * 1e9 / rounds;
        }
        printf("PC, ns: last of a list of 18600: original %.0f, native %.0f\n", t[0], t[1]);
        return 0;
    }
    area_add(GPTR(LIST), LIST_SIZE, 0);
    area_add(GPTR(ESP), 0x1000, ESP);
    unsigned there = 0, added = 0, grown = 0, empty = 0;
    for (unsigned round = 0; round < rounds; ++round) {
        now = round;
        const int at_end = !below(3);
        const uint32_t n = below(5) ? below(70) : below(5000), kinds = below(2) ? 4000000 : 1 + below(90);
        const uint32_t room = below(2) ? n : n + 1 + below(5), buffer = at_end ? LIST + LIST_SIZE - 4 * room : BUFFER(below(2));     /* up to the last byte there is */
        MEM32(LIST) = buffer; MEM32(LIST + 4) = below(50) ? n : 0u - below(3); MEM32(LIST + 8) = room;
        for (uint32_t k = 0; k < (at_end ? room : n + 20); ++k) MEM32(buffer + 4 * k) = below(kinds);        /* behind the end as well: must not be found */
        MEM32(LIST + 0x10) = n && below(4) ? MEM32(buffer + 4 * below(at_end ? n : n + 3)) : below(kinds);
        g_eax = rnd(); g_ecx = LIST; g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd(); g_esp = ESP;
        MEM32(ESP) = 0x10AB4300u; MEM32(ESP + 4) = LIST + 0x10;
        const machine start = machine_now();
        const unsigned said = list_sum.different;
        const uint32_t items = MEM32(LIST + 4);
        const unsigned long long compared = list_sum.searches;
        areas_keep();
        seamed_10973720();
        machine got = machine_now();
        if (list_sum.different != said) fail("mode 2 says different", round);
        if (list_expect.waiting || (list_mode == 2 && (int32_t)items > 0 && list_sum.searches == compared)) fail("mode 2 did not compare", round);
        areas_first(); areas_restore(); machine_set(&start);
        sub_10973720();
        const machine want = machine_now();
        got.r[1] = want.r[1]; got.r[2] = want.r[2]; memcpy(got.flags, want.flags, sizeof got.flags);
        if (memcmp(&got, &want, sizeof got)) { machine_print("native", &got); machine_print("lifted", &want); fail("registers", round); }
        if (areas_differ(0, want.r[4])) fail("memory", round);
        there += MEM32(LIST + 4) == items; added += MEM32(LIST + 4) != items; grown += MEM32(LIST) != buffer; empty += (int32_t)items <= 0;
    }
    printf("mode %d: %u there already, %u appended, %u of them with a new buffer, %u empty lists; compared by mode 2 itself %llu, different %u\n", list_mode, there, added, grown, empty, list_sum.searches, list_sum.different);
    return there < rounds / 5 || added < rounds / 10 || !grown || !empty;
}
