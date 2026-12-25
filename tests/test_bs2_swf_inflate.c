/* android/host/bioshock_swf_inflate.c (compiled in) against the lifted 10D73C90 and all the lifted code below it: file reader 1145DA94, movie adapter
 * 10D9C580, inflate 10C6F730. Every picture runs with the seam and without it on the same state. Runner: test_bs2_swf_inflate.py */
#ifdef _WIN32
#include <windows.h>        /* first: it has a GPTR of its own */
#undef GPTR
#endif
#include "bs2_lifted.h"
#include <setjmp.h>
#include <stdarg.h>
#include <time.h>
#include <zlib.h>
static char last_log[512], first_different[512];
static int logged;
/* Android's inflate may write behind what it reports */
static int scribble = 1, spoil_picture, clock_calls;
static uint32_t spoil_at;       /* a byte that is made wrong between the native part and its comparison (the second look at the clock) */
static int test_inflate(z_stream *z, int flush)
{
    const int result = inflate(z, flush);
    if (spoil_picture && z->total_out > 100) { z->next_out[-50] ^= 1; spoil_picture = 0; }
    if (scribble) memset(z->next_out, 0xA5, z->avail_out < 48u ? z->avail_out : 48u);
    return result;
}
#define inflate test_inflate
#include "bioshock_swf_inflate.c"
#undef inflate

void void_log(const char *f, ...)
{
    va_list a; va_start(a, f); vsnprintf(last_log, sizeof last_log, f, a); va_end(a); ++logged;
    if (strstr(last_log, "DIFFERENT") && !*first_different) memcpy(first_different, last_log, sizeof last_log);
}
_Noreturn void void_fatal(const char *f, ...) { fprintf(stderr, "fatal: %s\n", f); exit(3); }
uint64_t void_perf_now_ns(void) { if (++clock_calls == 2 && spoil_at) MEM8(spoil_at) ^= 4; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint32_t forbidden;      /* a page that is not there */
int void_vm_readable(uint32_t at, uint32_t size) { return !forbidden || at + size <= forbidden || at >= forbidden + 0x1000u; }
int void_vm_writable(uint32_t at, uint32_t size) { return void_vm_readable(at, size); }
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops)
{
    const uint32_t esp = g_esp, cur = g_cur_func, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    for (int i = nargs; i > 0; --i) PUSH32(g_esp, args[i - 1]);
    PUSH32(g_esp, RECOMP_RETADDR);
    recomp_lookup(va)();
    if (g_esp != (stdcall_pops ? esp : esp - 4u * (uint32_t)nargs)) { fprintf(stderr, "stack of %08X\n", va); exit(3); }
    g_esp = esp; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_cur_func = cur;
    return g_eax;
}

/* ---- the guest: image, stack, heap, one file */
extern void seamed_10D73C90(void), sub_10D94BB0(void), sub_10D9C6D0(void), sub_10D9C660(void);
#define ALLOCATOR 0x20000000u
#define VTABLE 0x20000100u
#define READER 0x20001000u
#define NAME 0x20002000u
#define OBJECTS 0x20010000u     /* allocator object's blocks: streams, adapters */
#define INNER 0x20100000u       /* malloc: inflate's blocks, freed in the reverse order */
#define STACK 0x20300000u
#define STACK_SIZE 0x8000u
#define OUT 0x20400000u
#define OUT_ROOM 0x1000000u
#define GUARD 256u
enum { T_ALLOC = 0x7FF00010, T_ALLOC8 = 0x7FF00020, T_FREE = 0x7FF00030, T_MALLOC = 0x7FF00040, T_MFREE = 0x7FF00050, T_READ = 0x7FF00060, T_SEEK = 0x7FF00070, T_MEMCPY = 0x7FF00080 };
static uint32_t objects, inner, inner_live;
static const uint8_t *file_data;
static uint32_t file_size, file_pos;
static uint64_t reads_hash, reads_n, seeks_n;       /* the list of file reads */
static int read_fails = -1;                          /* this read brings less than wanted */
static jmp_buf original_stuck;
static int stuck_armed, original_error;
static void bad_test(const char *file, uint32_t a, uint32_t b);

static void t_alloc(void) { g_eax = objects; objects += (MEM32(g_esp + 4) + 15u) & ~15u; if (objects > INNER) abort(); g_ecx = rnd(); g_edx = rnd(); g_esp += 12; }
static void t_free(void) { g_esp += 8; }
static void t_malloc(void) { g_eax = inner; inner += (MEM32(g_esp + 4) + 15u) & ~15u; ++inner_live; if (inner > STACK) abort(); g_ecx = 0xC0C0C0C0u; g_edx = 0xD0D0D0D0u; g_esp += 4; }
static void t_mfree(void) { --inner_live; inner = MEM32(g_esp + 4); g_eax = 1; g_ecx = 0xCCCCCCCCu; g_edx = 0xDDDDDDDDu; g_esp += 4; }
/* a seek inside the reader's buffer moves it down over itself */
static void t_memcpy(void) { const uint32_t to = MEM32(g_esp + 4); memmove(GPTR(to), GPTR(MEM32(g_esp + 8)), MEM32(g_esp + 12)); g_eax = to; g_esp += 4; }
static void t_read(void)
{
    const uint32_t to = MEM32(g_esp + 8), n = MEM32(g_esp + 12), at = file_pos;
    uint32_t got = at >= file_size ? 0 : file_size - at < n ? file_size - at : n;
    if (read_fails >= 0 && !read_fails--) got /= 2;
    memcpy(GPTR(to), file_data + at, got);
    MEM32(MEM32(g_esp + 16)) = got;
    file_pos += got;
    reads_hash = (reads_hash ^ at ^ (uint64_t)n << 32) * 1099511628211ull; ++reads_n;
    g_eax = 1; g_ecx = rnd(); g_edx = rnd(); g_esp += 24;
}
static void t_seek(void) { if (MEM32(g_esp + 12) | MEM32(g_esp + 16) | (MEM32(g_esp + 4) ^ 0x77u)) abort(); g_eax = file_pos = MEM32(g_esp + 8); ++seeks_n; g_ecx = rnd(); g_edx = rnd(); g_esp += 20; }
void (*lifted_host_lookup(uint32_t va))(void)
{
    switch (va) {
    case T_ALLOC: case T_ALLOC8: return t_alloc; case T_FREE: return t_free; case T_MALLOC: return t_malloc; case T_MFREE: return t_mfree;
    case T_READ: return t_read; case T_SEEK: return t_seek; case T_MEMCPY: return t_memcpy;
    }
    return NULL;
}
void sub_10D0D130(void) { g_eax = 0; g_esp += 4; }      /* the error's text and its box */
void sub_10CECC50(void) { g_esp += 4; }
void sub_10D95140(void)                                  /* the original complains, then goes round for ever */
{
    original_error = (int)MEM32(g_esp + 8);
    if (stuck_armed) longjmp(original_stuck, 1);
    fprintf(stderr, "the original found an error %d in a good picture\n", (int)MEM32(g_esp + 8)); exit(1);
}

static uint64_t yields;
static void yield(void)     /* another thread's turn: what is below the stack pointer is nobody's */
{
    ++yields;
    if (g_esp < STACK + 0x1000u || g_esp > STACK + STACK_SIZE) { fprintf(stderr, "yield with esp %08X\n", g_esp); exit(1); }
    for (uint32_t i = 4; i <= 256; i += 4) MEM32(g_esp - i) = rnd();
}

static void guest_ready(const char *exe)
{
    lifted_reserve();
    FILE *f = fopen(exe, "rb");
    if (!f) { perror(exe); exit(2); }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    uint8_t *d = malloc((size_t)n);
    rewind(f);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
#ifdef _WIN32
    const uint32_t ranges[][2] = { { 0x10900000u, 0x1500000u }, { 0x20000000u, OUT + OUT_ROOM - 0x20000000u }, { 0, 0x10000u } };
    for (unsigned i = 0; i < 3; ++i)
        if (!VirtualAlloc(GPTR(ranges[i][0]), ranges[i][1], MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no guest memory\n"); exit(2); }
#endif
    uint32_t pe, w[4];
    uint16_t sections, optional;
    memcpy(&pe, d + 0x3C, 4); memcpy(&sections, d + pe + 6, 2); memcpy(&optional, d + pe + 20, 2);
    for (int i = 0; i < sections; ++i) {
        memcpy(w, d + pe + 24 + optional + 40 * i + 8, 16);
        memcpy(GPTR(0x10900000u + w[1]), d + w[3], w[2] < w[0] ? w[2] : w[0]);
    }
    free(d);
    MEM32(0x1183F5F0u) = ALLOCATOR; MEM32(ALLOCATOR) = VTABLE;
    MEM32(VTABLE + 0x08) = T_ALLOC8; MEM32(VTABLE + 0x20) = T_ALLOC; MEM32(VTABLE + 0x28) = T_FREE; MEM32(VTABLE + 0x10) = T_FREE;
    MEM32(0x11446608u) = T_MALLOC; MEM32(0x11446604u) = T_MFREE; MEM32(0x114460FCu) = T_READ; MEM32(0x11446100u) = T_SEEK; MEM32(0x114465CCu) = T_MEMCPY;
    strcpy(GPTR(NAME), "test.swf");
    recomp_yield_hook = yield;
}

/* ---- a file, its reader, the plain stream, and the unpacking stream on top of it */
static uint32_t file_stream, movie_stream;
static uint32_t guest(uint32_t va, uint32_t ecx, int n, const uint32_t *args, int pops)
{
    g_ecx = ecx;
    g_esp = STACK + STACK_SIZE - 0x100u;
    return void_call_guest(va, n, args, pops);
}
static void file_open(const uint8_t *data, uint32_t size)
{
    file_data = data; file_size = size; file_pos = 0;
    objects = OBJECTS; inner = INNER; inner_live = 0; movie_stream = 0;
    for (uint32_t i = 0; i < 0x500u; i += 4) MEM32(READER + i) = rnd();
    MEM32(READER) = READER_VTABLE; MEM32(READER + R_ERROR) = 0; MEM32(READER + R_HANDLE) = 0x77; MEM32(READER + R_SIZE) = size;
    MEM32(READER + R_POS) = MEM32(READER + R_START) = MEM32(READER + R_COUNT) = 0; MEM32(READER + R_BLOCKS) = 0;
    file_stream = objects; objects += 0x30;
    const uint32_t args[9] = { READER, NAME, FILE_READ, 0x10AF87E0u, 0x10AF87F0u, 0x10AF8820u, 0x10AF8850u, 0x10AF8860u, 0x10AF8880u };
    guest(0x10D94BB0u, file_stream, 9, args, 1);
}
static void stream_read(uint32_t stream, uint32_t n)
{
    while (n) {
        const uint32_t k = n < 0x800u ? n : 0x800u, args[3] = { STACK + 0x100u, k, MEM32(stream + 4) };
        if (guest(MEM32(stream + 8), 0, 3, args, 0) != k) { fprintf(stderr, "end of the test's file\n"); exit(2); }
        n -= k;
    }
}
static uint32_t stream_at(uint32_t stream) { const uint32_t args[1] = { MEM32(stream + 4) }; return guest(MEM32(stream + 0x18), 0, 1, args, 0); }
static void stream_seek(uint32_t stream, uint32_t to) { const uint32_t args[2] = { to, MEM32(stream + 4) }; guest(MEM32(stream + 0x10), 0, 2, args, 0); }
static void movie_open(void) { const uint32_t args[1] = { file_stream }; movie_stream = guest(0x10D9C6D0u, 0, 1, args, 0); }
static void go_to(uint32_t stream, uint32_t to)
{
    const uint32_t at = stream_at(stream);
    if (stream == file_stream && below(2)) { stream_seek(stream, to); return; }
    if (to - at > 1u && below(2)) { const uint32_t n = 1u + below(to - at - 1u); stream_read(stream, n > 5000u ? 5000u : n); }
    if (below(2)) stream_seek(stream, to); else stream_read(stream, to - stream_at(stream));
}

/* ---- one state of everything */
typedef struct shot { machine m; uint8_t reader[0x500], objects[0x4000], stack[STACK_SIZE], *inner, *out; uint32_t file_pos, inner_at, live; uint64_t reads_hash, reads_n; } shot;
static uint32_t shot_inner, shot_out;
static void shot_take(shot *s)
{
    if (!s->inner) s->inner = malloc(0x20000), s->out = malloc(OUT_ROOM);
    s->m = machine_now();
    memcpy(s->reader, GPTR(READER), sizeof s->reader); memcpy(s->objects, GPTR(OBJECTS), sizeof s->objects); memcpy(s->stack, GPTR(STACK), STACK_SIZE);
    memcpy(s->inner, GPTR(INNER), shot_inner); memcpy(s->out, GPTR(OUT - GUARD), shot_out);
    s->file_pos = file_pos; s->inner_at = inner; s->live = inner_live; s->reads_hash = reads_hash; s->reads_n = reads_n;
}
static void shot_back(const shot *s)
{
    machine_set(&s->m);
    memcpy(GPTR(READER), s->reader, sizeof s->reader); memcpy(GPTR(OBJECTS), s->objects, sizeof s->objects); memcpy(GPTR(STACK), s->stack, STACK_SIZE);
    memcpy(GPTR(INNER), s->inner, shot_inner); memcpy(GPTR(OUT - GUARD), s->out, shot_out);
    file_pos = s->file_pos; inner = s->inner_at; inner_live = s->live; reads_hash = s->reads_hash; reads_n = s->reads_n;
}
static size_t first_difference(const void *a, const void *b, size_t n) { const uint8_t *x = a, *y = b; size_t i = 0; while (i < n && x[i] == y[i]) ++i; return i; }
static const char *shots_differ(const shot *a, const shot *b, int refused, int with_reads)
{
    static char text[200];
    size_t at;
    const uint32_t esp = b->m.r[4] - STACK;
#define PART(name, x, y, n) if (at = first_difference(x, y, n), at < (n)) return snprintf(text, sizeof text, "%s +%zX: %02X, expected %02X", name, at, ((const uint8_t *)(x))[at], ((const uint8_t *)(y))[at]), text;
    machine m = a->m, o = b->m;
    m.r[1] = o.r[1]; m.r[2] = o.r[2];                 /* ecx, edx: no caller reads them */
    if (refused) m.r[0] = o.r[0], memcpy(m.flags, o.flags, sizeof m.flags);        /* the original starts without them */
    PART("registers", &m, &o, sizeof m)
    PART("stack", a->stack + esp, b->stack + esp, STACK_SIZE - esp)
    PART("reader", a->reader, b->reader, sizeof a->reader)
    PART("streams", a->objects, b->objects, sizeof a->objects)
    PART("movie's inflate", a->inner, b->inner, a->inner_at - INNER)
    PART("picture", a->out, b->out, shot_out)
    if (a->file_pos != b->file_pos) return "position of the file";
    if (a->inner_at != b->inner_at || a->live != b->live) return "blocks of the heap";
    if (with_reads && (a->reads_hash != b->reads_hash || a->reads_n != b->reads_n)) return "list of file reads";
    return NULL;
}

/* ---- one picture, all ways */
enum { GOOD, BROKEN };
static uint64_t pictures, by_native, both_refuse, given_back, expected_back, compared;
static const char *label = "";
static uint32_t label_a, label_b;
static void failed(const char *what)
{
    fprintf(stderr, "DIFFERENT (%s): %s %u %u, picture %llu, mode %d, last line: %s\n", what, label, label_a, label_b, (unsigned long long)pictures, swf_mode, last_log);
    exit(1);
}
static void frame(uint32_t stream, uint32_t size)
{
    for (uint32_t i = 0; i < STACK_SIZE; i += 4) MEM32(STACK + i) = rnd();
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = 0;
    g_esp = STACK + STACK_SIZE - 0x200u - 4u * below(8);
    PUSH32(g_esp, size); PUSH32(g_esp, OUT); PUSH32(g_esp, stream); PUSH32(g_esp, 0x10D7401Du);
}
static void bad_test(const char *file, uint32_t a, uint32_t b)
{
    fprintf(stderr, "the original refuses the test's good picture: %s %u %u, error %d, reader at %u of %u\n", file, a, b, original_error, file_pos, file_size); exit(2);
}
static shot before, native, original;
static int mode2_every = 4;
/* short_ok: a packed picture that ends before its frame is full may go back to the original. Returns 1 when the original finds a good end. */
static int picture_check(uint32_t stream, uint32_t size, int short_ok)
{
    ++pictures;
    shot_inner = (inner - INNER) + 0x20u; shot_out = size + 2u * GUARD;
    if (shot_out > OUT_ROOM || shot_inner > 0x20000u) { fprintf(stderr, "picture too large for the test\n"); exit(2); }
    const uint32_t fill = rnd();
    memset(GPTR(OUT - GUARD), (int)fill, shot_out);
    frame(stream, size);
    shot_take(&before);
    /* the original, with a way out when it would go round for ever */
    volatile int good = 0;
    stuck_armed = 1;
    if (!setjmp(original_stuck)) { sub_10D73C90(); good = 1; }
    stuck_armed = 0;
    shot_take(&original);
    shot_back(&before);
    swf_mode = 1; swf_inner = 0;
    const uint64_t left = sum.left;
    const int done = void_bs2_swf_picture();
    shot_take(&native);
    const char *what = shots_differ(&native, done ? &original : &before, !done, done);
    if (done && !good) failed("the native side finds a good end where the original finds none");
    if (what) failed(what);
    if (done == (sum.left != left)) failed("count of the refused");
    if (done) ++by_native;
    else if (!good) ++both_refuse;
    else if (short_ok) ++expected_back;
    else { ++given_back; failed("a good picture went back to the original"); }
    if (good && !(pictures % (unsigned)mode2_every)) {      /* the seam itself, in both modes */
        for (int mode = 1; mode <= 2; ++mode) {
            shot_back(&before);
            swf_mode = mode;
            seamed_10D73C90();
            shot_take(&native);
            if ((what = shots_differ(&native, &original, 0, mode == 1 && done))) failed(what);
            if (sum.different) failed("mode 2 reports a difference");
        }
        ++compared;
    }
    shot_back(good ? &original : &before);
    return good;
}

/* ---- made-up pictures */
typedef struct bytes { uint8_t *at; uint32_t n, room; } bytes;
static void add(bytes *b, const void *p, uint32_t n)
{
    if (b->n + n > b->room) b->at = realloc(b->at, b->room = (b->n + n) * 2u + 64u);
    memcpy(b->at + b->n, p, n); b->n += n;
}
static void add_noise(bytes *b, uint32_t n) { for (; n; --n) { const uint8_t v = (uint8_t)rnd(); add(b, &v, 1); } }
static uint32_t size_random(void)
{
    static const uint32_t odd[] = { 1, 2, 3, 257, 258, 259, 1023, 1024, 1025, 32767, 32768, 32769, 9 * 1032 - 1, 9 * 1032, 9 * 1032 + 1, 65535, 65536 };
    switch (below(6)) { case 0: return odd[below(sizeof odd / sizeof *odd)]; case 1: return 1 + below(64); case 2: return 1 + below(120000); default: return 1 + below(9000); }
}
static void picture_make(uint8_t *p, uint32_t n)
{
    const int kind = (int)below(7);
    for (uint32_t i = 0; i < n; ++i)
        p[i] = (uint8_t)(kind == 0 ? 0 : kind == 1 ? rnd() : kind == 2 ? (i & 3 ? i >> 7 : 255) : kind == 3 ? (below(9) ? 0x40 : rnd()) :
                         kind == 4 ? (i < 700 ? rnd() : p[i - 1 - (i * 7u) % 699u]) : kind == 5 ? below(4) : (i > 40000 ? p[i - 32768 + (i >> 14)] : rnd() & 31));
}
/* One zlib stream of n bytes: level, strategy, window, memory and flushes at random */
static void deflate_random(bytes *to, const uint8_t *p, uint32_t n)
{
    static const int flushes[] = { Z_SYNC_FLUSH, Z_FULL_FLUSH, Z_PARTIAL_FLUSH, Z_BLOCK };
    z_stream z = { 0 };
    if (deflateInit2(&z, (int)below(10), Z_DEFLATED, 9 + (int)below(7), 1 + (int)below(9), (int)below(5)) != Z_OK) abort();
    uint8_t buffer[4096];
    const int cuts = below(3) ? 0 : 1 + (int)below(12), empty_end = !below(6);
    for (int k = 0; k <= cuts + empty_end; ++k) {
        const int last = k == cuts + empty_end;
        const uint32_t upto = k >= cuts ? n : (uint32_t)((uint64_t)n * (unsigned)k / (unsigned)(cuts + 1));
        z.next_in = (Bytef *)p + z.total_in; z.avail_in = upto > z.total_in ? upto - (uInt)z.total_in : 0;
        do {
            z.next_out = buffer; z.avail_out = sizeof buffer;
            deflate(&z, last ? Z_FINISH : flushes[below(4)]);
            add(to, buffer, (uint32_t)(sizeof buffer - z.avail_out));
        } while (!z.avail_out);
    }
    if (z.total_in != n) abort();
    deflateEnd(&z);
}
/* another header of a zlib stream: a flipped bit, or numbers of any kind with a right check sum */
static void head_break(uint8_t *h)
{
    if (below(2)) { h[below(2)] ^= (uint8_t)(1u << below(8)); return; }
    switch (below(4)) {
    case 0: h[1] ^= 0x20; break;                                                    /* wants a dictionary */
    case 1: h[0] = (uint8_t)((h[0] & 0x0F) | (8u + below(8)) << 4); break;             /* a window larger than 32 KB */
    case 2: h[0] = (uint8_t)((h[0] & 0xF0) | (8u + 1u + below(15)) % 16u); break;      /* another method */
    default: h[0] = (uint8_t)((h[0] & 0x0F) | below(8) << 4); break;                   /* another window: the original does not mind */
    }
    h[1] = (uint8_t)(h[1] & 0xE0);
    h[1] = (uint8_t)(h[1] | (31u - (h[0] * 256u + h[1]) % 31u) % 31u);
}
enum { FILE_CUT = 1, BIT = 2, CHECK = 4, HEAD = 8, FRAME_SMALL = 16, FRAME_LARGE = 32, READ_FAILS = 64 };
static void wild(int rounds, int broken)
{
    static uint8_t *plain;
    if (!plain) plain = malloc(1 << 20);
    for (int k = 0; k < rounds; ++k) {
        const int packed = (int)below(2), n = 1 + (int)below(4);
        uint32_t at[4], size[4], length[4];
        bytes body = { 0 }, file = { 0 };
        for (int i = 0; i < n; ++i) {
            add_noise(&body, (unsigned)!i + (below(4) ? below(40) : below(3000)));
            size[i] = size_random();
            if (!below(40)) size[i] = 300000u + below(700000u);
            picture_make(plain, size[i]);
            at[i] = body.n;
            deflate_random(&body, plain, size[i]);
            length[i] = body.n - at[i];
        }
        add_noise(&body, below(3) ? 1 + below(2000) : 0);
        const uint32_t head = packed ? 8u + (below(2) ? below(1100) : 0) : 0;
        add_noise(&file, head);
        if (packed) deflate_random(&file, body.at, body.n);
        const int which = (int)below((uint32_t)n);
        int damage = broken ? 1 << below(7) : 0;
        if (broken) {
            uint8_t *data = packed ? file.at + head : body.at + at[which];
            const uint32_t room = packed ? file.n - head : length[which];
            if (packed && damage & (BIT | CHECK | HEAD) && below(2)) {     /* inside: a good movie with a broken picture */
                uint8_t *inside = body.at + at[which];
                if (damage == BIT) inside[below(length[which])] ^= (uint8_t)(1u << below(8));
                else if (damage == CHECK) inside[length[which] - 1 - below(4)] ^= (uint8_t)(1u << below(8));
                else head_break(inside);
                file.n = head;
                deflate_random(&file, body.at, body.n);
            } else if (damage == BIT) for (uint32_t i = 1 + below(3); i; --i) data[below(room)] ^= (uint8_t)(1u << below(8));
            else if (damage == CHECK) data[room - 1 - below(4)] ^= (uint8_t)(1u << below(8));
            else if (damage == HEAD) head_break(data);
            if (damage == FILE_CUT) { if (packed) file.n -= below(file.n - head); else body.n = at[which] + below(length[which] + 1u); }
        }
        const bytes *use = packed ? &file : &body;
        file_open(use->at, use->n);
        uint32_t stream = file_stream;
        label = packed ? "packed, damage" : "plain, damage"; label_a = (uint32_t)damage; label_b = (uint32_t)k;
        if (packed) {
            if (head) { if (below(2)) stream_read(file_stream, head); else stream_seek(file_stream, head); }
            movie_open();
            stream = movie_stream;
        }
        for (int i = 0; i < n; ++i) {
            uint32_t want = size[i];
            int is_short = 0;
            if (damage == FRAME_SMALL && i == which) want -= want > 1 ? 1 + below(want - 1) : 0;
            else if (damage == FRAME_LARGE && i == which) want += 1 + (below(2) ? below(8) : below(200000)), is_short = 1;
            if (damage & (FILE_CUT | BIT | CHECK | HEAD)) {      /* the way to the picture may be broken already */
                stream_seek(stream, at[i]);
                if (stream_at(stream) != at[i]) break;
            } else {
                go_to(stream, at[i]);
                if (stream_at(stream) != at[i]) { fprintf(stderr, "the test is not where the picture is\n"); exit(2); }
            }
            if (damage == READ_FAILS && i == which) {
                read_fails = (int)below(3);
                /* a short read: the original's box comes, then it goes round; only the native side is asked */
                shot_inner = (inner - INNER) + 0x20u; shot_out = want + 2u * GUARD;
                const int when = read_fails;
                frame(stream, want);
                shot_take(&before);
                swf_mode = 1;
                const int done = void_bs2_swf_picture();
                const int failed_read = read_fails < 0;
                shot_take(&native);
                read_fails = -1;
                ++pictures;
                if (!done) {
                    const char *what = shots_differ(&native, &before, 1, 0);
                    if (what) failed(what);
                    if (!failed_read) failed("refused although every read was good");
                    ++both_refuse;
                } else if (failed_read && MEM32(READER + R_ERROR)) failed("a failed read and a good end");
                (void)when;
                break;
            }
            const int good = picture_check(stream, want, packed && is_short);
            if (!good && (!broken || (damage & (FRAME_SMALL | FRAME_LARGE) && i != which))) bad_test(label, label_a, label_b);
            if (!good) break;
        }
        free(body.at); free(file.at);
    }
}
/* the same small file with the picture at every offset of the reader's buffer, the end of the file right behind it */
static void offsets(void)
{
    static uint8_t p[3000];
    picture_make(p, sizeof p);
    for (int packed = 0; packed < 2; ++packed) for (uint32_t k = 0; k < 1030; ++k) {
        bytes body = { 0 }, file = { 0 };
        const uint32_t in = 1u + below(3000u), junk = packed ? 1u + below(5) : k;      /* a movie begins with its header: the adapter has its window by then */
        add_noise(&body, junk);
        deflate_random(&body, p, in);
        if (packed) { add_noise(&file, k); deflate_random(&file, body.at, body.n); }
        const bytes *use = packed ? &file : &body;
        file_open(use->at, use->n);
        label = packed ? "packed at offset" : "plain at offset"; label_a = k; label_b = in;
        if (packed) { stream_seek(file_stream, k); movie_open(); }
        go_to(packed ? movie_stream : file_stream, junk);
        if (!picture_check(packed ? movie_stream : file_stream, in, 0)) bad_test(label, label_a, label_b);
        free(body.at); free(file.at);
    }
}
/* nothing but zeros: the most picture per byte that deflate can give, where reading too far is nearest */
static void dense(void)
{
    uint8_t *p = calloc(1, 8u << 20);
    for (int k = 0; k < 24; ++k) {
        bytes body = { 0 }, file = { 0 };
        const uint32_t n = k < 4 ? 8u << 20 >> k : 1032u * (1u + below(2000u)) + below(3), junk = 1u + below(700);
        z_stream z = { 0 };
        uint8_t *packed = malloc(n / 500u + 300u);
        add_noise(&body, junk);
        deflateInit2(&z, 9, Z_DEFLATED, 15, 9, k & 1 ? Z_RLE : Z_DEFAULT_STRATEGY);
        z.next_in = p; z.avail_in = n; z.next_out = packed; z.avail_out = n / 500u + 300u;
        if (deflate(&z, Z_FINISH) != Z_STREAM_END) abort();
        add(&body, packed, (uint32_t)z.total_out);
        if (!k) printf("dense: %u bytes in %lu, %.1f : 1\n", n, (unsigned long)z.total_out, (double)n / (double)z.total_out);
        deflateEnd(&z); free(packed);
        deflate_random(&file, body.at, body.n);
        file_open(file.at, file.n);
        movie_open();
        label = "dense"; label_a = n; label_b = junk;
        stream_read(movie_stream, junk);
        if (!picture_check(movie_stream, n, 0)) bad_test(label, label_a, label_b);
        free(body.at); free(file.at);
    }
    free(p);
}
/* streams this file must not touch */
static void strangers(void)
{
    static uint8_t p[5000];
    picture_make(p, sizeof p);
    int refused = 0;
    for (int packed = 0; packed < 2; ++packed) for (int k = 0; k < 13; ++k) {
        bytes body = { 0 }, file = { 0 };
        add_noise(&body, 300);
        deflate_random(&body, p, sizeof p);
        add_noise(&body, 100);
        if (packed) deflate_random(&file, body.at, body.n);
        file_open(packed ? file.at : body.at, packed ? file.n : body.n);
        if (packed) movie_open();
        const uint32_t stream = packed ? movie_stream : file_stream;
        stream_read(stream, 300);
        const uint32_t data = MEM32(stream + 4);
        uint32_t size = sizeof p;
        int skip = 0;
        forbidden = 0;
        switch (k) {
        case 0: MEM32(stream + 8) = 0x10D9C390u; break;
        case 1: MEM32(READER) = READER_VTABLE + 4; break;
        case 2: MEM32(READER + R_BLOCKS) = 1; break;
        case 3: MEM32(READER + R_ERROR) = 1; break;
        case 4: size = 0; break;
        case 5: size = LARGEST + 1; break;
        case 6: MEM32(READER + R_COUNT) = 0x401; break;
        case 7: MEM32(READER + R_COUNT) = 1; MEM32(READER + R_POS) = MEM32(READER + R_START) + 2; break;
        case 8: forbidden = OUT + 0x1000u; break;
        case 9: if (packed) MEM32(data + M_ERROR) = 1; else skip = 1; break;
        case 10: if (packed) MEM32(MEM32(data + M_STATE) + S_WINDOW) = 0; else skip = 1; break;
        case 11: if (packed) MEM32(file_stream + 8) = 0x10D9C390u; else skip = 1; break;
        case 12: if (packed) MEM32(MEM32(data + M_STATE) + S_WBITS) = 16; else skip = 1; break;
        }
        if (skip) continue;
        shot_inner = (inner - INNER) + 0x20u; shot_out = sizeof p + 2u * GUARD;
        frame(stream, size);
        shot_take(&before);
        swf_mode = 1;
        const int done = void_bs2_swf_picture();
        forbidden = 0;
        shot_take(&native);
        label = "stranger"; label_a = (uint32_t)packed; label_b = (uint32_t)k;
        if (done) failed("took a stream it does not know");
        if (memcmp(&before.m, &native.m, sizeof before.m) || before.reads_n != native.reads_n) failed("touched a stream it does not know");
        const char *what = shots_differ(&native, &before, 1, 1);
        if (what) failed(what);
        ++refused;
        free(body.at); free(file.at);
    }
    printf("strange streams: %d of 22 refused untouched\n", refused);
    if (refused != 22) exit(1);
}

/* mode 2 must see every kind of difference, and the original's result must stay */
static void control(void)
{
    static const char *const names[] = { "picture", "reader", "arguments", "movie", "inflate state", "window" };
    static uint8_t p[20000];
    for (uint32_t i = 0; i < sizeof p; ++i) p[i] = (uint8_t)(i * i >> 7);
    for (int packed = 0; packed < 2; ++packed) for (int k = packed; k < (packed ? 6 : 3); ++k) {
        bytes body = { 0 }, file = { 0 };
        add_noise(&body, 20000);
        const uint32_t at = body.n;
        deflate_random(&body, p, sizeof p);
        add_noise(&body, 3000);
        if (packed) deflate_random(&file, body.at, body.n);
        file_open(packed ? file.at : body.at, packed ? file.n : body.n);
        if (packed) movie_open();
        const uint32_t stream = packed ? movie_stream : file_stream, data = MEM32(stream + 4);
        stream_read(stream, at);
        shot_inner = (inner - INNER) + 0x20u; shot_out = sizeof p + 2u * GUARD;
        frame(stream, sizeof p);
        shot_take(&before);
        sub_10D73C90();
        shot_take(&original);
        shot_back(&before);
        spoil_picture = k == 0; clock_calls = 0;
        spoil_at = k == 1 ? READER + R_BUFFER + 9u : k == 2 ? g_esp + 0xFu : k == 3 ? data + 0x40u : k == 4 ? MEM32(data + M_STATE) + 0x100u : k == 5 ? MEM32(MEM32(data + M_STATE) + S_WINDOW) + 7u : 0;
        swf_mode = 2;
        sum.different = 0; last_log[0] = 0; sum.said = UINT64_MAX / 2;
        seamed_10D73C90();
        shot_take(&native);
        spoil_at = 0; spoil_picture = 0;
        label = names[k]; label_a = (uint32_t)packed; label_b = 0;
        const char *what = shots_differ(&native, &original, 0, 0);
        if (what) failed(what);
        char want[40];
        snprintf(want, sizeof want, "DIFFERENT: %s at", names[k]);
        if (sum.different != 1 || !strstr(first_different, want)) failed("mode 2 missed a mistake");
        if (packed == 0 && k == 0) printf("control: %s\n", first_different);
        *first_different = 0;
        free(body.at); free(file.at);
    }
    sum.different = 0; sum.said = 0;
    puts("control: mode 2 sees a wrong byte in picture, reader, arguments, movie, inflate state, window");
}

/* ---- the game's own movies: LIST has lines "movie packed plain-file count", then "offset size" per picture */
static uint8_t *load(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); *size = (uint32_t)ftell(f); rewind(f);
    uint8_t *d = malloc(*size + 1u);
    if (fread(d, 1, *size, f) != *size) exit(2);
    fclose(f);
    return d;
}
static void real(const char *list, int timing)
{
    FILE *f = fopen(list, "r");
    char path[600];
    int packed, count, movies = 0;
    uint64_t ns[2][2] = { { 0 } }, out[2] = { 0 }, calls[2][2] = { { 0 } };
    if (!f) { perror(list); exit(2); }
    while (fscanf(f, " %599[^\t]\t%d %d", path, &packed, &count) == 3) {
        uint32_t size, at[400], n[400];
        for (int i = 0; i < count; ++i) if (fscanf(f, "%u %u", &at[i], &n[i]) != 2) exit(2);
        uint8_t *d = load(path, &size);
        for (int way = 0; way < (timing ? 2 : 1); ++way) {
            if (timing) swf_mode = way;
            file_open(d, size);
            if (packed) { stream_read(file_stream, 8); movie_open(); }
            const uint32_t stream = packed ? movie_stream : file_stream;
            for (int i = 0; i < count; ++i) {
                label = path; label_a = at[i]; label_b = n[i];
                if (!timing) {
                    go_to(stream, at[i]);
                    if (!picture_check(stream, n[i], 0)) { fprintf(stderr, "the original refuses %s at %u\n", path, at[i]); exit(1); }
                    continue;
                }
                stream_seek(stream, at[i]);
                frame(stream, n[i]);
                const uint64_t from = void_perf_now_ns();
                seamed_10D73C90();
                ns[packed][way] += void_perf_now_ns() - from;
                if (!way) out[packed] += n[i];
            }
        }
        free(d);
        ++movies;
    }
    fclose(f);
    if (timing) for (int k = 0; k < 2; ++k)
        printf("%s movies, %.1f MB of pictures: original %.1f ms, native %.1f ms\n", k ? "packed" : "plain", (double)out[k] / 1e6, (double)ns[k][0] / 1e6, (double)ns[k][1] / 1e6);
    else printf("%d of the game's movies\n", movies);
}
static void say(const char *what)
{
    printf("%s: %llu pictures, %llu native and equal, %llu refused by both, %llu short ones given back, %llu also through the seam in modes 1 and 2\n", what,
           (unsigned long long)pictures, (unsigned long long)by_native, (unsigned long long)both_refuse, (unsigned long long)expected_back, (unsigned long long)compared);
    fflush(stdout);
    pictures = by_native = both_refuse = given_back = expected_back = compared = 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    const int seed = atoi(argv[2]), rounds = atoi(argv[3]);
    guest_ready(argv[1]);
    rng_state = 0x9E3779B9u * (uint32_t)seed | 1u;
    if (argc > 4) {
        mode2_every = 1;
        real(argv[4], 0); say("real");
        scribble = 0;
        real(argv[4], 1);
        puts("PASS");
        return 0;
    }
    strangers();
    control();
    dense(); say("dense");
    offsets(); say("every offset of the buffer");
    wild(rounds, 0); say("random, good");
    wild(rounds * 2, 1); say("random, damaged");
    printf("%llu yields, %llu file positions put back\n", (unsigned long long)yields, (unsigned long long)seeks_n);
    puts("PASS");
    return 0;
}
