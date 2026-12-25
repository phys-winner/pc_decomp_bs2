/* android/host/bioshock_wide_format.c (compiled in) against the lifted _vsnwprintf 10048C25 of msvcr80 and all the lifted code below it.
 *   test IMAGE(msvcr80 at 10000000, relocated) FORMATS(utf-16, zero-separated) SEED ROUNDS MODE | ... bench
 * Compared after every call: eax, the saved registers, esp, x87 / SSE state, the whole buffer with guards, errno and the thread block, everything on the
 * stack from the caller's frame up. ecx, edx and the flags are scratch in C and not compared. */
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#include "bs2_lifted.h"
#include <stdarg.h>
#include <time.h>
static int logged;
static char last_log[512];
#include "bioshock_wide_format.c"
void void_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); ++logged; }
void void_dispatch_add(uint32_t va, void_fn fn) { (void)va; (void)fn; }
int void_vm_readable(uint32_t at, uint32_t size) { (void)at; (void)size; return 1; }
void (*lifted_host_lookup(uint32_t va))(void) { (void)va; return NULL; }

uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;   /* only for the crash report of a broken stack cookie */

#define PTD 0x20000000u
#define STACK 0x20100000u
#define STACK_SIZE 0x10000u
#define OUT 0x20200000u
#define OUT_SIZE 0x20000u
#define TEXT 0x20300000u
#define TEXT_SIZE 0x40000u
#define EDGE 0x20400000u        /* one page, the next one is not there */
#define BARE 0x20500000u        /* the same, for one text without an end */
void sub_10002DB2(void) { g_eax = PTD; g_ecx = 0xDEAD0001u; g_edx = 0xDEAD0002u; g_esp += 4; }     /* _getptd_noexit */
void sub_10002E29(void) { sub_10002DB2(); }                                                         /* _getptd */

static uint8_t *read_file(const char *name, size_t *size)
{
    FILE *f = fopen(name, "rb");
    if (!f) { perror(name); exit(2); }
    fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); rewind(f);
    uint8_t *p = malloc(*size + 4);
    if (fread(p, 1, *size, f) != *size) exit(2);
    memset(p + *size, 0, 4);
    fclose(f);
    return p;
}
static uint32_t text_at;
static int edge_used;
static uint32_t put_text(uint32_t n)        /* n characters; now and then at the end of the last page there is */
{
    uint32_t at;
    if (n < 2000 && !edge_used && !below(4)) edge_used = 1, at = EDGE + 4096u - (n + 1u) * 2u;
    else { if (text_at + n * 2u + 16u > TEXT + TEXT_SIZE) text_at = TEXT; at = text_at + below(4) * 2u; text_at = at + n * 2u + 2u; }
    for (uint32_t i = 0; i < n; ++i) MEM16(at + i * 2u) = below(8) ? 32 + below(95) : 1 + below(0xFFFF);
    MEM16(at + n * 2u) = 0;
    return at;
}
static uint32_t number(void)
{
    static const uint32_t edge[] = { 0, 1, 9, 10, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFF6u, 1000000000, 0x10000, 255 };
    return below(2) ? edge[below(sizeof edge / sizeof *edge)] : rnd() >> below(32);
}
static uint32_t random_format(uint16_t *f)
{
    static const char plain[] = "ab\n {};%d-0.l", kinds[] = "ssssssddiuuxXcc%%", odd[] = "fgeGESCpnohIwk*+# l\1";
    uint32_t n = 0, parts = below(7);
    for (uint32_t p = 0; p < parts; ++p) {
        for (uint32_t k = below(6); k; --k) f[n++] = (uint8_t)plain[below(5)];
        f[n++] = '%';
        if (!below(4)) for (uint32_t k = 1 + below(2); k; --k) f[n++] = below(2) ? '-' : '0';
        if (!below(3)) { f[n++] = '1' + below(9); if (!below(3)) f[n++] = '0' + below(10); if (!below(20)) f[n++] = '0' + below(10); }
        if (!below(3)) { f[n++] = '.'; if (below(4)) f[n++] = '0' + below(10); if (!below(3)) f[n++] = '0' + below(10); if (!below(20)) f[n++] = '0' + below(10); }
        if (!below(6)) f[n++] = 'l';
        if (!below(40)) f[n++] = (uint8_t)odd[below(sizeof odd - 1)];
        else f[n++] = (uint8_t)kinds[below(sizeof kinds - 1)];
    }
    if (!below(30)) f[n++] = '%';
    f[n] = 0;
    return n;
}
static void fail(const char *what, uint32_t format, uint32_t count, unsigned round)
{
    fprintf(stderr, "%s: round %u, room %u, format \"", what, round, count);
    for (uint32_t i = 0; MEM16(format + i * 2u) && i < 80; ++i) fputc(MEM16(format + i * 2u) < 127 ? MEM16(format + i * 2u) : '?', stderr);
    fprintf(stderr, "\"\n");
    exit(1);
}
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "fault at guest %llX, %s\n", (unsigned long long)(e->ExceptionRecord->ExceptionInformation[1] - (ULONG_PTR)GPTR(0)), format_inner ? "original" : "native or test");
    fflush(stderr);
    _exit(4);
}
int main(int argc, char **argv)
{
    AddVectoredExceptionHandler(1, on_fault);
    if (argc < 6) return 2;
    lifted_reserve();
    size_t size, format_size;
    uint8_t *image = read_file(argv[1], &size), *formats = read_file(argv[2], &format_size);
    const uint32_t ranges[][2] = { { 0x10000000u, ((uint32_t)size + 4095u) & ~4095u }, { PTD, 0x2000u }, { STACK, STACK_SIZE + 0x1000u }, { OUT, OUT_SIZE },
                                   { TEXT, TEXT_SIZE + 0x1000u }, { EDGE, 0x1000u }, { BARE, 0x1000u } };
    for (unsigned i = 0; i < sizeof ranges / sizeof *ranges; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); exit(2); }
    memcpy(GPTR(0x10000000u), image, size);
    g_fs_base = PTD + 0x1000u;
    rng_state = (uint32_t)atoi(argv[3]) * 2654435761u | 1u;
    const unsigned rounds = (unsigned)atoi(argv[4]);
    format_mode = atoi(argv[5]);
    MEM32(PTD + 0x68) = MEM32(0x10091800u); MEM32(PTD + 0x6C) = MEM32(0x10091AD0u);
    uint32_t starts[4096], known = 0;
    for (size_t i = 0; i + 1 < format_size && known < 4096; ) {
        starts[known++] = (uint32_t)i;
        while (i + 1 < format_size && (formats[i] || formats[i + 1])) i += 2;
        i += 2;
    }
    text_at = TEXT;
    if (argc > 6) {     /* bench: "%s" with 2000 characters, both sides */
        const uint32_t format = put_text(8), text = put_text(2000), args = STACK + 0x8000u;
        MEM16(format) = '%'; MEM16(format + 2) = 's'; MEM16(format + 4) = 0; MEM32(args) = text;
        double t[2];
        for (int side = 0; side < 2; ++side) {
            const clock_t from = clock();
            for (unsigned i = 0; i < rounds; ++i) {
                g_esp = STACK + 0x7000u;
                MEM32(g_esp + 4) = OUT; MEM32(g_esp + 8) = 4096; MEM32(g_esp + 12) = format; MEM32(g_esp + 16) = args;
                if (side) format_native(); else sub_10048C25();
            }
            t[side] = (double)(clock() - from) / CLOCKS_PER_SEC * 1e9 / rounds / 2000;
        }
        printf("PC, ns per character: original %.2f, native %.3f\n", t[0], t[1]);
        return 0;
    }
    area_add(GPTR(PTD), 0x1000, 0);
    area_add(GPTR(OUT), OUT_SIZE, 0);
    area_add(GPTR(STACK), STACK_SIZE, STACK);
    unsigned taken = 0, refused = 0, full = 0, exact = 0, overlaps = 0, real = 0, again = 0;
    for (unsigned round = 0; round < rounds; ++round) {
        uint16_t f[2048];
        uint32_t n;
        const int from_game = below(3) == 0;
        edge_used = 0;
        if (from_game) {
            n = 0;
            for (const uint16_t *p = (const uint16_t *)(formats + starts[below(known)]); *p && n < 2000; ) f[n++] = *p++;
            f[n] = 0;
        } else n = random_format(f);
        uint32_t format = put_text(n);
        memcpy(GPTR(format), f, n * 2u + 2u);
        g_esp = STACK + 0x7000u + below(64) * 4u;
        const uint32_t esp = g_esp, args = esp + 0x40u + below(64) * 4u;
        const uint32_t out = OUT + 0x100u + below(16) * 2u;
        for (uint32_t i = 0; i < OUT_SIZE; i += 4) if (i < 0x4000u || !round) MEM32(OUT + i) = rnd();
        const int overlap = !below(12);
        unsigned arg = 0;
        int bare = 0;
        for (uint32_t i = 0; i < n; ++i) {      /* loose: an argument for every '%', by the letter that follows */
            if (f[i] != '%') continue;
            uint32_t k = i + 1;
            if (f[k] == '%') { ++i; continue; }
            while (f[k] && strchr("-0123456789.l", (char)f[k]) && f[k] < 128) ++k;
            uint32_t v = number();
            if (f[k] == 's') {
                const uint32_t kind = below(24);
                v = kind == 0 ? 0 : put_text(kind < 16 ? below(20) : kind < 22 ? below(400) : below(6000));
                if (kind < 4 && kind && !bare) {
                    uint32_t p = i + 1, most = 0;
                    while (p < k && f[p] != '.') ++p;
                    if (p < k) for (++p; p < k && f[p] >= '0' && f[p] <= '9'; ++p) most = most * 10 + f[p] - '0';
                    if (p < k + 1 && most && most < 100 && f[i + 1] != 'l') {     /* as long as the precision allows, then the end of the page */
                        for (uint32_t z = 0; z < most; ++z) MEM16(BARE + 4096u - most * 2u + z * 2u) = 'a' + z % 26;
                        v = BARE + 4096u - most * 2u;
                        bare = 1;
                    }
                }
                if (overlap && below(2)) v = out + below(40) * 2u;
            }
            MEM32(args + arg++ * 4u) = v;
            i = k;
        }
        for (unsigned i = arg; i < arg + 16u; ++i) MEM32(args + i * 4u) = put_text(3);
        if (overlap) { MEM16(out + 80u + below(60) * 2u) = 0; ++overlaps; }
        const int alias_format = !below(200), alias_args = !below(200);
        if (alias_format) { memmove(GPTR(out + 6u), f, n * 2u + 2u); format = out + 6u; }
        g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
        MEM32(PTD + 8) = below(3) ? 0 : rnd();
        MEM32(esp) = 0x10D0D09Du; MEM32(esp + 12) = format; MEM32(esp + 16) = args;
        MEM32(esp + 4) = alias_args ? args & ~3u : out;
        /* how long is it? then a room around that */
        MEM32(esp + 8) = 0x3000;
        const machine start = machine_now();
        uint32_t room = below(5000);
        if (!alias_args && !alias_format) {
            areas_keep();
            const int keep = format_mode;
            format_mode = 1;
            if (format_native() && g_eax < 0x3000u) { const uint32_t len = g_eax; room = below(8) ? len + below(5) - (len ? below(3) : 0) : below(len + 1u); }
            else if (below(2)) room = 256;
            format_mode = keep;
            areas_restore();
            machine_set(&start);
        }
        if (alias_args) room = 1 + below(30);
        if (!below(50)) room = 0;
        MEM32(esp + 8) = room;
        const unsigned long long different = format_sum.different, left = format_sum.left, uncompared = format_sum.uncompared;
        areas_keep();
        const int did = format_native();
        const machine got = machine_now();
        if (!did) {
            ++refused;
            if (memcmp(&got, &start, sizeof got)) fail("refused with changed registers", format, room, round);
            if (format_sum.left == left && format_sum.uncompared == uncompared) fail("refused without a reason", format, room, round);
            int ours = !alias_args && !alias_format;    /* other conversions take the made-up numbers for pointers */
            for (uint32_t i = 0; i < n && ours; ++i) {
                spec s;
                if (f[i] != '%') continue;
                ours = spec_read(format + i * 2u + 2u, &s);
                if (ours) i = (s.next - format) / 2u - 1u;
            }
            lifted_stub_hook = stub_reached;
            if (ours && !setjmp(stub_jump)) {
                format_inner = 1; sub_10048C25(); format_inner = 0;
                const machine after = machine_now();
                areas_first(); areas_restore(); machine_set(&start);
                sub_10048C25();
                const machine clean = machine_now();
                if (memcmp(&after, &clean, sizeof after)) fail("the original after a refusal: registers", format, room, round);
                if (areas_differ(0, clean.r[4])) fail("the original after a refusal: memory", format, room, round);
                ++again;
            }
            lifted_stub_hook = NULL; format_inner = 0;
            areas_restore(); machine_set(&start);
            continue;
        }
        ++taken; real += from_game;
        areas_first(); areas_restore(); machine_set(&start);
        format_inner = 1; sub_10048C25(); format_inner = 0;
        const machine want = machine_now();
        full += want.r[0] == UINT32_MAX; exact += want.r[0] == room;
        machine g = got;
        g.r[1] = want.r[1]; g.r[2] = want.r[2]; memcpy(g.flags, want.flags, sizeof g.flags);
        if (memcmp(&g, &want, sizeof g)) { machine_print("native", &got); machine_print("lifted", &want); fail("registers", format, room, round); }
        if (areas_differ(0, want.r[4])) fail("memory", format, room, round);
        if (format_sum.different != different) { fprintf(stderr, "%s\n", last_log); fail("mode 2 says different", format, room, round); }
    }
    printf("mode %d: %u native (%u with formats of the game, %u cut off, %u without room for the end), %u left to the original (%u of them checked), %u with texts inside the buffer\n",
           format_mode, taken, real, full, exact, refused, again, overlaps);
    return taken < rounds / 2 ? 3 : 0;
}
