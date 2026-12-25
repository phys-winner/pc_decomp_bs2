/* android/host/bioshock_object_find.c (compiled in) behind its seams against the untouched lifted 10CF8C40, on a made-up table of objects that changes all the
 * time: put in at the head (as 10CFBDF0), taken out by the lifted 10CF9280, chains in another order, names and outers changed in place, objects whose
 * memory is gone after they were taken out, and garbage in the remembered addresses.
 *   test SEED ROUNDS MODE | ... bench
 * After every search: eax, saved registers, esp, the table, all objects, the caller's stack, the calls of the class test. ecx, edx and the flags are scratch and
 * not compared. With even seeds a second thread searches the same chains all the time. */
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#include "bs2_lifted.h"
#include <stdarg.h>
#include <time.h>
static char last_log[512];
#include "bioshock_object_find.c"
void void_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); }
void sub_10CF8C40(void), seamed_10CF8C40(void), sub_10CF9280(void);
uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;

#define TEB 0x20000000u
#define CLASS(i) (0x20010000u + (i) * 0x40u)
#define VT_CLASS 0x20011000u
#define HEADS 0x1199E928u
#define COUNT 1500u
#define OBJECT(i) (0x20020000u + (i) * 0x40u)
#define PAGES 60u                   /* objects with a page of their own, which goes away */
#define PAGED(i) (0x20080000u + (i) * 0x1000u + 0xFC0u)
#define STACK 0x20100000u
#define ESP (STACK + 0x1F000u)
#define FN_KIND 0x0F000010u
static uint32_t object_at(uint32_t i) { return i < COUNT ? OBJECT(i) : PAGED(i - COUNT); }
#define ALL (COUNT + PAGES)

static struct { uint32_t calls; uint64_t hash; } model;
static void is_a(void)
{
    const uint32_t wanted = MEM32(g_esp + 4);
    ++model.calls; model.hash = (model.hash ^ g_ecx ^ (uint64_t)wanted << 32) * 0x100000001B3ull;
    g_esp += 8; g_eax = g_ecx == wanted || (g_ecx == CLASS(1) && wanted == CLASS(0)); g_ecx = 0xC0C0C0C0u; g_edx = 0xD0D0D0D0u;
}
void (*lifted_host_lookup(uint32_t va))(void) { return va == FN_KIND ? is_a : NULL; }

static uint8_t in_table[ALL], has_page[ALL];
static unsigned now;
static void fail(const char *what) { fprintf(stderr, "%s: round %u; %s\n", what, now, last_log); fflush(stderr); _exit(1); }
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "fault at guest %llX\n", (unsigned long long)(e->ExceptionRecord->ExceptionInformation[1] - (ULONG_PTR)GPTR(0)));
    fail("fault");
    return 0;
}
static uint32_t some_name(void) { return below(2) ? below(6) : below(6) + 0x1000u * below(30); }     /* few chains, so that they are long */
static uint32_t some_number(void) { return below(3) ? 0 : below(3) ? below(6) : below(4000); }
static uint32_t some_outer(void) { return below(12) ? OBJECT(below(below(2) ? 12 : COUNT)) : 0; }
static uint32_t head_of(uint32_t o) { return HEADS + 4u * ((MEM32(o + O_NAME) ^ MEM32(o + O_NUMBER)) & 0xFFFu); }
static uint32_t pick(int there)
{
    uint32_t i = below(ALL);
    for (uint32_t n = 0; n < ALL && in_table[i] != there; ++n) i = (i + 1u) % ALL;
    return i;
}
static void put_in(uint32_t i)
{
    const uint32_t o = object_at(i);
    if (i >= COUNT && !has_page[i]) { if (!VirtualAlloc(GPTR(o & ~0xFFFu), 0x1000, MEM_COMMIT, PAGE_READWRITE)) exit(2); has_page[i] = 1; }
    MEM32(o) = VT_CLASS; MEM32(o + 0x24) = CLASS(below(3)); MEM32(o + O_FLAGS) = below(6) ? 0 : 1u << below(6); MEM32(o + O_FLAGS + 4) = below(6) ? 0 : 1u << below(6);
    MEM32(o + O_NAME) = some_name(); MEM32(o + O_NUMBER) = some_number(); MEM32(o + O_OUTER) = some_outer();
    MEM32(o + O_NEXT) = MEM32(head_of(o)); MEM32(head_of(o)) = o;
    in_table[i] = 1;
}
static void take_out(uint32_t i)
{
    const uint32_t o = object_at(i);
    g_esp = ESP; g_ecx = o; sub_10CF9280();
    in_table[i] = 0;
    if (i >= COUNT && below(2)) { VirtualFree(GPTR(o & ~0xFFFu), 0x1000, MEM_DECOMMIT); has_page[i] = 0; }
}
static volatile LONG stop_other, other_runs;
static DWORD WINAPI other_thread(void *p)       /* on a table of its own, but with the same remembered addresses */
{
    static uint32_t want; (void)p;
    for (uint32_t k = 0; !stop_other; ++k) {
        const uint32_t from = 0x20200000u + 0x40u * (k * 7919u % 2000u);
        find_walk(from, k % 6u, 0, 1, 0, 0, 0);
        want += k; InterlockedIncrement(&other_runs);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    AddVectoredExceptionHandler(1, on_fault);
    lifted_reserve();
    const uint32_t ranges[][2] = { { TEB, 0x2000 }, { CLASS(0), 0x2000 }, { OBJECT(0), 0x18000 }, { STACK, 0x20000 }, { 0x1199E000u, 0x5000 }, { 0x20200000u, 0x20000 } };
    for (unsigned i = 0; i < sizeof ranges / sizeof *ranges; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); return 2; }
    MEM32(VT_CLASS + 0x12C) = FN_KIND;
    for (uint32_t i = 0; i < 4; ++i) MEM32(CLASS(i)) = VT_CLASS;
    g_fs_base = TEB + 0x1000u;
    rng_state = (uint32_t)atoi(argv[1]) * 2654435761u | 1u;
    const unsigned rounds = (unsigned)atoi(argv[2]);
    if (void_bs2_find_walk(0, 1, 0, 0, 0, 0, 0, 0) || find_mode != 1) { fprintf(stderr, "not on by default\n"); return 4; }
    find_mode = atoi(argv[3]);
    if (argc > 4) {         /* bench: 200000 objects all over 96 MB, 2500 chains of 80 with one name each and 80 outers, searched in turn for an outer that is not there */
        enum { N = 200000, USED = 2500 };
        const uint32_t base = 0x30000000u, slots = 96u << 20 >> 7;
        if (!VirtualAlloc(GPTR(base), 96u << 20, MEM_COMMIT, PAGE_READWRITE)) return 2;
        memset(GPTR(HEADS), 0, 0x4000);
        for (uint32_t i = 0; i < N; ++i) {
            uint32_t o;
            do o = base + 128u * below(slots) + 16u * below(4); while (MEM32(o & ~127u) == 0xAAu);
            MEM32(o & ~127u) = 0xAAu;
            if (!(o & 127u)) o += 16;
            MEM32(o + O_NAME) = i % USED; MEM32(o + O_OUTER) = 1000 + i / USED; MEM32(o + O_NEXT) = MEM32(HEADS + 4 * (i % USED)); MEM32(HEADS + 4 * (i % USED)) = o;
        }
        double t[2] = {0};
        for (int turn = 0; turn < 6; ++turn) {
            LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
            for (unsigned i = 0; i < rounds; ++i) {
                g_esp = ESP; memset(GPTR(ESP + 4), 0, 32); MEM32(ESP + 8) = 5; MEM32(ESP + 12) = i % USED;
                if (turn & 1) seamed_10CF8C40(); else sub_10CF8C40();
                if (g_eax) return 5;
            }
            QueryPerformanceCounter(&b);
            if (turn > 1) t[turn & 1] += (double)(b.QuadPart - a.QuadPart) / f.QuadPart * 1e9 / rounds / 2;
        }
        printf("PC, ns: search without a result in chains of 80 objects, 200000 objects over 96 MB: original %.0f, native %.0f\n", t[0], t[1]);
        return 0;
    }
    for (uint32_t i = 0; i < 2000; ++i) { const uint32_t o = 0x20200000u + 0x40u * i; MEM32(o + O_NEXT) = (i + 1) % 100 ? o + 0x40u : 0; MEM32(o + O_NAME) = i % 7; }
    HANDLE other = atoi(argv[1]) % 2 ? NULL : CreateThread(NULL, 0, other_thread, NULL, 0, NULL);
    area_add(GPTR(OBJECT(0)), COUNT * 0x40u, 0);
    area_add(GPTR(HEADS), 0x4000, 0);
    area_add(GPTR(ESP), 0x1000, ESP);
    area_add(&model, sizeof model, 0);
    for (uint32_t i = 0; i < ALL; ++i) if (below(2)) put_in(i);
    unsigned nothing = 0, found = 0, passed = 0, null_outer = 0, any = 0, in = 0, out = 0, moved = 0, garbage = 0, changed = 0;
    for (unsigned round = 0; round < rounds; ++round) {
        now = round;
        switch (below(12)) {        /* the table changes between the searches */
        case 0: case 1: case 2: in += 1; { const uint32_t i = pick(0); if (!in_table[i]) put_in(i); } break;
        case 3: case 4: out += 1; { const uint32_t i = pick(1); if (in_table[i]) take_out(i); } break;
        case 5: { const uint32_t o = object_at(pick(1)), k = below(0x10000); if (below(2)) MEM32(o + O_OUTER) = some_outer(); else { MEM32(o + O_NAME) ^= k; MEM32(o + O_NUMBER) ^= k; } ++changed; break; }
        case 6: if (!below(20)) {       /* a chain the other way round */
            const uint32_t head = head_of(object_at(pick(1))); uint32_t o = MEM32(head), back = 0;
            while (o) { const uint32_t next = MEM32(o + O_NEXT); MEM32(o + O_NEXT) = back; back = o; o = next; }
            MEM32(head) = back; ++moved; } break;
        case 7: if (!below(20)) {
            const uint32_t c = below(2) ? below(6) : below(CHAINS);
            for (uint32_t k = 0; k < HINTS; ++k) find_hint[c][k] = below(2) ? rnd() : object_at(below(ALL));
            find_hints[c] = below(4) ? below(HINTS + 1) : rnd(); ++garbage; } break;
        }
        const uint32_t like = below(6) ? pick(1) : pick(0), o = object_at(like);
        uint32_t name = some_name(), number = some_number(), outer = some_outer();
        if (like < COUNT || has_page[like]) { name = MEM32(o + O_NAME); number = MEM32(o + O_NUMBER); outer = MEM32(o + O_OUTER); }
        if (below(2)) switch (below(4)) { case 0: name = some_name(); break; case 1: number = some_number(); break; default: outer = some_outer(); }
        if (!below(6)) outer = 0;
        g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd(); g_esp = ESP;
        MEM32(ESP) = 0x10D08604u;
        MEM32(ESP + 4) = below(3) ? CLASS(below(3)) : 0; MEM32(ESP + 8) = outer; MEM32(ESP + 12) = name; MEM32(ESP + 16) = number; MEM32(ESP + 20) = below(2);
        MEM32(ESP + 24) = below(2) ? rnd() : 0; MEM32(ESP + 28) = below(3) ? 0 : rnd() & 63; MEM32(ESP + 32) = below(3) ? 0 : rnd() & 63;
        null_outer += !outer; any += !outer && MEM32(ESP + 24);
        model.calls = 0; model.hash = round;
        const machine start = machine_now();
        const unsigned said = find_sum.different;
        const unsigned long long compared = find_sum.searches;
        areas_keep();
        seamed_10CF8C40();
        machine got = machine_now();
        if (find_sum.different != said) fail("mode 2 says different");
        if (find_expect.waiting || (find_mode == 2 && find_sum.searches == compared)) fail("mode 2 did not compare");
        areas_first(); areas_restore(); machine_set(&start);
        sub_10CF8C40();
        const machine want = machine_now();
        got.r[1] = want.r[1]; got.r[2] = want.r[2]; memcpy(got.flags, want.flags, sizeof got.flags);
        if (memcmp(&got, &want, sizeof got)) { machine_print("native", &got); machine_print("lifted", &want); fail("registers"); }
        if (areas_differ(0, want.r[4])) fail("memory");
        nothing += !want.r[0]; found += want.r[0] != 0; passed += model.calls > 1;
    }
    stop_other = 1;
    if (other) WaitForSingleObject(other, INFINITE);
    uint32_t longest = 0;
    for (uint32_t c = 0; c < CHAINS; ++c) { uint32_t n = 0; for (uint32_t o = MEM32(HEADS + 4 * c); o; o = MEM32(o + O_NEXT)) ++n; if (n > longest) longest = n; }
    printf("mode %d: %u found, %u nothing, %u on beyond a wrong class, %u without an outer (%u in any), between them %u put in, %u taken out, %u changed in place, %u chains turned, %u garbage hints; longest chain %u, second thread %ld searches; mode 2 compared %llu, different %u\n",
           find_mode, found, nothing, passed, null_outer, any, in, out, changed, moved, garbage, longest, other_runs, find_sum.searches, find_sum.different);
    return found < rounds / 10 || nothing < rounds / 10 || !passed || !moved || !garbage || longest < 60 || (other && !other_runs);
}
