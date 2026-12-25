/* android/host/bioshock_archive_read.c (compiled in) behind its seams against the untouched lifted 10901F80 / 10930740, with the lifted seek, precache, block
 * and compact-index functions around them, on a made-up file whose ReadFile and SetFilePointer also fail and come up short.
 *   test SEED ROUNDS MODE | ... bench
 * After every operation: saved registers, esp, eax where the function returns something, the reader, its blocks, the target with guards, the caller's stack,
 * the file position and the list of all file and error calls. ecx, edx and the flags are scratch in C and not compared. */
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#include "bs2_lifted.h"
#include <stdarg.h>
#include <time.h>
static char last_log[512];
#include "bioshock_archive_read.c"
void void_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); }
void sub_10901F80(void), seamed_10901F80(void), seamed_10930740(void);
uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;

#define TEB 0x20000000u
#define READER 0x20010000u
#define TABLE 0x20011000u           /* where the packed blocks begin in the file */
#define BLOCK(i) (0x20020000u + (i) * 0x9000u)
#define STACK 0x20100000u
#define STACK_SIZE 0x20000u
#define ESP (STACK + 0x1F000u)
#define OUT 0x20200000u
#define OUT_SIZE 0x10000u
#define VT_FILE 0x1145DA94u
#define VT_OTHER 0x1145D800u
#define FN_READ 0x0F000010u
#define FN_SEEK 0x0F000020u
#define FN_OTHER 0x0F000030u

static uint8_t file[1 << 19];
static struct model { uint32_t size, at, calls, trouble; uint64_t hash; } model;
static int native_side;
static void note(uint32_t a, uint32_t b, uint32_t c)
{
    if (++model.calls > 4000000u) { fprintf(stderr, "no end\n"); exit(5); }
    model.hash = (model.hash ^ a) * 0x100000001B3ull; model.hash = (model.hash ^ b) * 0x100000001B3ull; model.hash = (model.hash ^ c) * 0x100000001B3ull;
}
#define ARG(i) MEM32(g_esp + 4u + 4u * (i))
static void scratch(uint32_t eax) { g_eax = eax; g_ecx = 0xC0C0C0C0u + model.calls; g_edx = 0xD0D0D0D0u; }
static void read_file(void)     /* ReadFile(file, to, size, &got, 0) */
{
    const uint32_t to = ARG(1), size = ARG(2), got_at = ARG(3), left = model.at < model.size ? model.size - model.at : 0;
    uint32_t got = size < left ? size : left, ok = 1;
    const uint32_t luck = (uint32_t)(model.hash >> 20) & 1023u;
    if ((int32_t)size < 0 || (model.trouble && luck < 8)) { ok = 0; got = 0; } else if (model.trouble && luck < 24 && size != 4)  /* never a part of a block's length: the original would trust it */ got = got * (luck - 7u) / 20u;
    memcpy(GPTR(to), file + model.at, got);
    MEM32(got_at) = got;
    note(1, model.at, size); note(got, to, ok);
    model.at += got;
    g_esp += 24; scratch(ok);
}
static void seek_file(void)     /* SetFilePointer(file, to, 0, 0) */
{
    const uint32_t to = ARG(1);
    const int bad = (int32_t)to < 0 || (model.trouble && ((model.hash >> 24) & 127u) == 1);
    note(2, to, (uint32_t)bad);
    if (!bad) model.at = to;
    g_esp += 20; scratch(bad ? UINT32_MAX : to);
}
static void other_archive(void) { note(3, ARG(0), ARG(1)); if ((int32_t)ARG(1) > 0) for (uint32_t i = 0; i < ARG(1); ++i) MEM8(ARG(0) + i) = (uint8_t)(model.calls + i); g_esp += 12; scratch(7); }
void sub_10CECC50(void) { note(4, ARG(1), ARG(2)); g_esp += 4; scratch(8); }                /* error message, comes back */
void sub_10CECD60(void) { note(5, ARG(0), 0); g_esp += 4; scratch(9); }                     /* the same for packed blocks */
void sub_10D0D130(void) { note(6, ARG(0), 0); g_esp += 4; scratch(0x20000100u); }           /* text of the last error */
void sub_10C6D500(void)                                                                     /* uncompress: the made-up packing is xor */
{
    const uint32_t to = ARG(0), room = MEM32(ARG(1)), from = ARG(2), size = ARG(3), n = size < room ? size : room;
    for (uint32_t i = 0; i < n; ++i) MEM8(to + i) = MEM8(from + i) ^ 0x5A;
    MEM32(ARG(1)) = n;
    note(7, size, room);
    g_esp += 4; scratch(model.trouble && ((model.hash >> 30) & 63u) == 1);
}
void sub_11118F50(void) { if (ARG(2)) memmove(GPTR(ARG(0)), GPTR(ARG(1)), ARG(2)); g_esp += 4; scratch(ARG(0)); }  /* memcpy */
void (*lifted_host_lookup(uint32_t va))(void)
{
    if (va == FN_READ) return read_file;
    if (va == FN_SEEK) return seek_file;
    if (va == FN_OTHER) return other_archive;
    if (native_side && va == 0x10930740u) return seamed_10930740;
    if (native_side && va == 0x10901F80u) return seamed_10901F80;
    return NULL;
}

static uint32_t biggest;
static void new_file(void)
{
    memset(GPTR(READER), 0, 0x1000);
    for (uint32_t i = 0x84; i < 0x484; i += 4) MEM32(READER + i) = rnd();
    memset(&model, 0, sizeof model);
    model.hash = rnd(); model.trouble = !below(3);
    MEM32(READER) = below(12) ? VT_FILE : VT_OTHER;
    MEM32(READER + 4) = 143; MEM32(READER + 0x10) = below(4) != 0; MEM32(READER + 0x14) = !MEM32(READER + 0x10);
    MEM32(READER + 0x38) = !below(10);
    MEM32(READER + 0x6C) = 0x77; MEM32(READER + 0x70) = 0x20000200u;
    if (below(2)) {         /* plain */
        model.size = below(4) ? below(20000) : below(1500);
        MEM32(READER + 0x74) = below(6) ? model.size : model.size + below(3000);    /* now and then the file is shorter than it says */
        biggest = model.size;
    } else {
        const uint32_t blocks = 1 + below(7), first = 16 + below(100);
        uint32_t at = first;
        biggest = 0;
        for (uint32_t b = 0; b < blocks; ++b) {
            const uint32_t n = b + 1 < blocks && below(12) ? 0x8000u : below(0x8001u);
            MEM32(TABLE + b * 4) = at;
            memcpy(file + at, &n, 4); memcpy(file + at + 4, &n, 4);
            at += 8 + n; biggest += n;
            MEM32(BLOCK(b & 3) + 0) = UINT32_MAX;
        }
        for (uint32_t b = 0; b < 4; ++b) { MEM32(BLOCK(b)) = UINT32_MAX; MEM32(BLOCK(b) + 4) = 0; MEM32(BLOCK(b) + 8) = 0; MEM32(BLOCK(b) + 0x800C) = 0; MEM32(READER + 0x4A4 + b * 4) = BLOCK(b); }
        MEM32(TABLE + blocks * 4) = at;     /* a seek to just behind the last block looks here */
        model.size = at;
        MEM32(READER + 0x74) = model.size;
        MEM32(READER + 0x488) = TABLE; MEM32(READER + 0x494) = 1; MEM32(READER + 0x4A0) = blocks; MEM32(READER + 0x4B8) = first;
        MEM32(READER + 0x49C) = UINT32_MAX;
    }
}
static uint32_t some_size(void)
{
    static const uint32_t usual[] = { 1, 1, 1, 1, 2, 2, 4, 4, 4, 4, 8, 12, 16 };
    switch (below(40)) {
    case 0: return 0;
    case 1: return UINT32_MAX - below(3);
    case 2: return below(40000);
    case 3: case 4: return below(3000);
    case 5: return 1020 + below(8);
    case 6: case 7: case 8: return 1 + below(300);
    case 9: {           /* up to the end of what is in the buffer, and one more or less */
        const uint32_t left = !MEM32(READER + 0x494) ? MEM32(READER + 0x7C) + MEM32(READER + 0x80) - MEM32(READER + 0x78)
            : MEM32(READER + 0x4B4) < 4 ? MEM32(BLOCK(MEM32(READER + 0x4B4)) + 8) - MEM32(READER + 0x498) : 5;
        return left < 40000 ? left + below(3) - (left ? 1 : 0) : 3;
    }
    default: return usual[below(sizeof usual / sizeof *usual)];
    }
}
static const char *const names[] = { "10901F80", "10930740", "10CF9420", "seek", "precache", "tell" };
static uint32_t op, arg0, arg1;
static unsigned now;
static void fail(const char *what, unsigned round)
{
    fprintf(stderr, "%s: round %u, %s(%08X, %08X), packed %u, pos %X start %X count %X, block %d offset %X\n", what, round, names[op], arg0, arg1, MEM32(READER + 0x494),
            MEM32(READER + 0x78), MEM32(READER + 0x7C), MEM32(READER + 0x80), (int)MEM32(READER + 0x4B4), MEM32(READER + 0x498));
    exit(1);
}
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "fault at guest %llX, %s\n", (unsigned long long)(e->ExceptionRecord->ExceptionInformation[1] - (ULONG_PTR)GPTR(0)), native_side ? "native side" : "original or test");
    fail("fault", now);
}
static void do_op(void)
{
    static const uint32_t va[] = { 0x10901F80u, 0x10930740u, 0x10CF9420u, 0x10930A30u, 0x10930680u, 0x109304D0u };
    g_ecx = READER;
    void (*fn)(void) = lifted_host_lookup(va[op]);
    if (!fn) fn = lifted_find(va[op]);
    fn();
}
int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    AddVectoredExceptionHandler(1, on_fault);
    lifted_reserve();
    const uint32_t ranges[][2] = { { TEB, 0x2000 }, { READER - 0x2000u, 0x4000 }, { BLOCK(0), 0x24000 }, { STACK, STACK_SIZE }, { OUT, OUT_SIZE }, { 0x1145D000u, 0x1000 }, { 0x11446000u, 0x1000 }, { 0x1183F000u, 0x1000 } };
    for (unsigned i = 0; i < sizeof ranges / sizeof *ranges; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); return 2; }
    static const uint32_t slots[26] = { 0x10930ca0, 0x10930d10, 0x109304a0, 0x10922f00, 0x10922f10, 0x10930740, 0x10923c60, 0x10923cb0, 0x10922f30, 0x10922f40, 0x10922f60, 0x10922f50, 0x10922f70,
        0x10922f80, 0x109304d0, 0x10930500, 0x10922fb0, 0x10922fe0, 0x10923010, 0x10930a30, 0x10923030, 0x10923040, 0x109304b0, 0x10930680, 0x10923070, 0x10930ba0 };
    memcpy(GPTR(VT_FILE), slots, sizeof slots); memcpy(GPTR(VT_OTHER), slots, sizeof slots);
    MEM32(VT_OTHER + 0x14) = FN_OTHER;
    MEM32(0x114460FCu) = FN_READ; MEM32(0x11446100u) = FN_SEEK;
    g_fs_base = TEB + 0x1000u;
    rng_state = (uint32_t)atoi(argv[1]) * 2654435761u | 1u;
    const unsigned rounds = (unsigned)atoi(argv[2]);
    archive_mode = atoi(argv[3]);
    for (uint32_t i = 0; i < sizeof file; i += 4) { const uint32_t v = rnd(); memcpy(file + i, &v, 4); }
    if (argc > 4) {         /* bench: values of 4 bytes through 10901F80, 250 per filled buffer */
        double t[2];
        new_file();
        MEM32(READER) = VT_FILE; MEM32(READER + 0x38) = 0; MEM32(READER + 0x494) = 0; MEM32(READER + 0x7C) = 0; MEM32(READER + 0x80) = 1024;
        for (native_side = 0; native_side < 2; ++native_side) {
            const clock_t from = clock();
            for (unsigned i = 0; i < rounds; ++i) {
                if (!(i % 250)) MEM32(READER + 0x78) = 0;
                g_esp = ESP; MEM32(ESP + 4) = OUT; MEM32(ESP + 8) = 4; g_ecx = READER;
                if (native_side) seamed_10901F80(); else sub_10901F80();
            }
            t[native_side] = (double)(clock() - from) / CLOCKS_PER_SEC * 1e9 / rounds;
        }
        printf("PC, ns per value of 4 bytes: original %.1f (its memcpy is a plain host call here), native %.1f\n", t[0], t[1]);
        return 0;
    }
    area_add(GPTR(READER), 0x2000, 0);
    area_add(GPTR(BLOCK(0)), 0x24000, 0);
    area_add(GPTR(OUT), OUT_SIZE, 0);
    area_add(GPTR(ESP), 0x1000, ESP);
    area_add(&model, sizeof model, 0);
    unsigned count[6] = {0}, fast = 0, errors = 0, ends = 0, others = 0;
    unsigned long long refills = 0;
    for (unsigned round = 0; round < rounds; ++round) {
        now = round;
        if (!(round % 150)) new_file();
        const uint32_t luck = below(64);
        op = luck < 34 ? 0 : luck < 46 ? 1 : luck < 55 ? 2 : luck < 60 ? 3 : luck < 63 ? 4 : 5;
        const uint32_t base = MEM32(READER + 0x4B8), packed = MEM32(READER + 0x494);
        if (packed && MEM32(READER + 0x49C) == UINT32_MAX) op = 3;      /* the game seeks first as well */
        const uint32_t size = some_size();
        if (!below(400)) MEM32(READER + 0x38) ^= 1;
        if (!packed && !below(300)) MEM32(READER + 0x80) = 0;           /* states the reader gets into by precache and errors */
        if (!packed && !below(300) && MEM32(READER + 0x78) + 2000u < MEM32(READER + 0x74)) MEM32(READER + 0x7C) = MEM32(READER + 0x78) + below(3);
        if (MEM32(READER + 0x2C) && !below(10)) MEM32(READER + 0x2C) = 0;
        /* After a failed seek the original reads from far outside its buffer, up to a copy of a negative size. A little before it is tested (native
         * leaves that to the original), the rest would only crash both sides. */
        const int32_t in = (int32_t)(MEM32(READER + 0x78) - MEM32(READER + 0x7C));
        if (!packed && (in < -0x1000 || in > (int32_t)MEM32(READER + 0x80))) { MEM32(READER + 0x7C) = MEM32(READER + 0x78); MEM32(READER + 0x80) = 0; }
        const uint32_t end_to = OUT + OUT_SIZE - (size <= 40000 ? size : 4), to = below(6) && size <= 40000 ? OUT + 64 + below(64) : end_to;   /* or up to the last byte there is */
        /* A second read behind one beyond the end of the file: the original copies a negative size there and crashes. */
        if (!packed && (int32_t)MEM32(READER + 0x78) > (int32_t)MEM32(READER + 0x74) && (op == 2 || (!op && MEM32(READER + 0x38)))) op = 1;
        g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
        g_esp = ESP;
        MEM32(ESP) = 0x10AB4300u;
        /* the game reads the number of blocks into the reader itself, before that becomes a packed one */
        if (op < 2) { arg0 = !packed && size - 1u < 4u && !below(40) ? READER + 0x4A0 : to; arg1 = size; }
        else if (op == 2) { arg0 = READER; arg1 = OUT + 64 + below(64) * 4; MEM32(arg1) = below(2) ? rnd() : below(200) - 100; }
        else if (op == 3) { arg0 = (packed ? base : 0) + (below(8) ? below(biggest + 1) : below(biggest + 70000) - (packed ? 0 : below(40))); arg1 = rnd(); if (below(3) == 0 && !packed) arg0 = MEM32(READER + 0x78) + below(200) - 100; }
        else { arg0 = below(4) ? MEM32(READER + 0x78) : below(biggest + 1); arg1 = below(3000); if (packed) op = 5; }
        MEM32(ESP + 4) = arg0; MEM32(ESP + 8) = arg1;
        ++count[op];
        uint32_t moves;
        const int plain = op < 2 && MEM32(READER) == VT_FILE && (op || !MEM32(READER + 0x38)) && archive_find(READER, size, &moves);
        fast += plain;
        const machine start = machine_now();
        const uint32_t calls = model.calls, said = archive_sum.different, error = MEM32(READER + 0x2C);
        const unsigned long long compared = archive_sum.reads;
        areas_keep();
        native_side = 1; do_op(); native_side = 0;
        machine got = machine_now();
        if (archive_sum.different != said) { fprintf(stderr, "%s\n", last_log); fail("mode 2 says different", round); }
        if (archive_mode == 2 && plain && archive_sum.reads == compared) fail("mode 2 did not compare", round);
        if (archive_mode == 1 && plain && model.calls != calls) fail("not done at the entry", round);
        areas_first(); areas_restore(); machine_set(&start);
        do_op();
        const machine want = machine_now();
        got.r[1] = want.r[1]; got.r[2] = want.r[2]; memcpy(got.flags, want.flags, sizeof got.flags);
        if (op == 1 || op == 3) got.r[0] = want.r[0];               /* return nothing */
        if (memcmp(&got, &want, sizeof got)) { machine_print("native", &got); machine_print("lifted", &want); fail("registers", round); }
        if (areas_differ(0, want.r[4])) fail("memory", round);
        refills += model.calls != calls;
        errors += MEM32(READER + 0x2C) && !error; others += MEM32(READER) == VT_OTHER; ends += op < 2 && size && size < 40001 && !plain;
    }
    printf("mode %d: %u serialize, %u direct, %u compact, %u seeks, %u precaches, %u tells; %u reads done natively, %llu operations with file calls, %u new errors, %u reads left to the original, %u on another class\n",
           archive_mode, count[0], count[1], count[2], count[3], count[4], count[5], fast, refills, errors, ends, others);
    if (archive_mode == 2) printf("  compared by mode 2 itself: %llu reads, different %u\n", archive_sum.reads, archive_sum.different);
    return fast < rounds / 6 || errors < rounds / 2000 ? 3 : 0;
}
