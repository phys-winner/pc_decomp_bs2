/* The lossless pictures of a Flash movie: 10D73C90(stream, out, size), cdecl, reads ONE byte through the stream's callback and gives it to
 * inflate (zlib 1.2.3), 18 million times in a start of the game. The bytes come from a file reader (class of vtable 1145DA94, 1 KB buffer), or,
 * in a compressed movie, from an adapter that unpacks the movie on top of such a reader.
 *
 * Native: Android's inflate over all bytes that the reader's buffer holds. An empty buffer is filled by the game's own callback, so the same
 * parts of the file are read in the same order. The adapter keeps the inflate state of the whole movie for later tags, so it stays the game's
 * own, asked for as many bytes as the picture needs in any case instead of one:
 *  - n bytes of deflate data give at most 1032 n bytes of picture. While R bytes are missing, R / 1032 bytes (less what inflate may still hold)
 *    and the 4 bytes of the checksum must still come. When they are fewer, the picture ends early, and the original does it (see below).
 *  - before the end of the deflate data one byte of it and the checksum are always missing: 4 bytes are never too many.
 *  - never 258 bytes or more, from there on the game's inflate takes its fast loop, which leaves other (dead) numbers in its state.
 *  - the last byte alone: then the adapter has filled its input buffer exactly when the original would have.
 *
 * The original has one good end, inflate says 1. A damaged picture, one that is larger than its frame or the end of the file make it loop for
 * ever. Everything that is not a good end puts all objects and the file's position back and leaves the picture to the original.
 * Not the same: two blocks of the game's heap that inflate takes and gives back, ecx and edx (no caller reads them), dead stack.
 *
 * BIOSHOCK_SWF_INFLATE 0 original, 1 native (default), 2 compare: native first, everything put back, then the original; its result stays and
 * each difference is logged. */
#include "host.h"
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

void sub_10D73C90(void);

#define FILE_READ 0x10AF8A80u       /* callbacks int read(void *to, int n, void *data) */
#define MOVIE_READ 0x10D9C580u
#define READER_VTABLE 0x1145DA94u
enum { R_ERROR = 0x2C, R_HANDLE = 0x6C, R_SIZE = 0x74, R_POS = 0x78, R_START = 0x7C, R_COUNT = 0x80, R_BUFFER = 0x84, R_KEPT = 0x494, R_BLOCKS = 0x494 };
enum { M_BELOW = 0, M_STATE = 0x20, M_ERROR = 0x1048, M_SIZE = 0x104C, S_WBITS = 0x24, S_WINDOW = 0x34, S_SIZE = 0x2530 };
#define LARGEST (64u * 1024u * 1024u)
#define CHUNK 256u
#define ROOM 0x120u                 /* CHUNK on the guest's stack */
#define YIELD_EVERY 0x4000u         /* bytes of input */

typedef struct region { uint32_t at, size; } region;
typedef struct picture {
    uint32_t esp, out, size, data, reader, produced, taken, fed;
    int movie, regions;
    region region[5];               /* everything but the picture that the call may change */
    size_t kept_size;
    uint8_t *kept, *bytes, last;
} picture;

static int swf_mode = -1;
static __thread int swf_inner;
static struct { uint64_t pictures, movie, in, out, native_ns, original_ns, left, different, said; } sum;

static int swf_inflate_mode(void)
{
    if (swf_mode < 0) {
        const char *env = getenv("BIOSHOCK_SWF_INFLATE");
        swf_mode = env && *env >= '0' && *env <= '2' && !env[1] ? *env - '0' : 1;
        void_log("[swf] picture unpacker mode %d (0 original, 1 native, 2 compare)", swf_mode);
    }
    return swf_mode;
}

static int region_add(picture *p, uint32_t at, uint32_t size)
{
    if (!at || !void_vm_readable(at, size) || !void_vm_writable(at, size)) return 0;
    if ((uint64_t)at < (uint64_t)p->out + p->size && (uint64_t)p->out < (uint64_t)at + size) return 0;
    p->region[p->regions++] = (region){ at, size };
    p->kept_size += size;
    return 1;
}
static void regions_read(const picture *p, uint8_t *to) { for (int i = 0; i < p->regions; to += p->region[i++].size) memcpy(to, GPTR(p->region[i].at), p->region[i].size); }
static void regions_write(const picture *p, const uint8_t *from) { for (int i = 0; i < p->regions; from += p->region[i++].size) memcpy(GPTR(p->region[i].at), from, p->region[i].size); }

/* NULL: a stream this file knows, in a state it knows */
static const char *picture_known(picture *p)
{
    const uint32_t stream = MEM32(p->esp + 4);
    p->out = MEM32(p->esp + 8); p->size = MEM32(p->esp + 12);
    if (!p->size || p->size > LARGEST || !void_vm_writable(p->out, p->size)) return "size";
    if (p->esp < 0x4000u || !region_add(p, p->esp + 4, 12) || (p->out < p->esp && p->esp - 0x4000u < p->out + p->size)) return "arguments";
    if (!stream || !void_vm_readable(stream, 12)) return "stream";
    p->data = p->reader = MEM32(stream + 4);
    p->movie = MEM32(stream + 8) == MOVIE_READ;
    if (p->movie) {
        if (!region_add(p, p->data, M_SIZE) || MEM32(p->data + M_ERROR)) return "movie";
        const uint32_t below = MEM32(p->data + M_BELOW), state = MEM32(p->data + M_STATE);
        if (!below || !void_vm_readable(below, 12) || MEM32(below + 8) != FILE_READ) return "stream below the movie";
        if (!region_add(p, state, S_SIZE) || MEM32(state + S_WBITS) - 8u > 7u || !region_add(p, MEM32(state + S_WINDOW), 1u << MEM32(state + S_WBITS))) return "movie's inflate";
        p->reader = MEM32(below + 4);
    } else if (MEM32(stream + 8) != FILE_READ) return "stream";
    if (!region_add(p, p->reader, R_KEPT) || !void_vm_readable(p->reader + R_BLOCKS, 4)) return "reader";
    const uint32_t r = p->reader;
    if (MEM32(r) != READER_VTABLE || MEM32(r + R_BLOCKS) || MEM32(r + R_ERROR) || MEM32(r + R_COUNT) > 0x400u ||
        (MEM32(r + R_COUNT) && MEM32(r + R_POS) - MEM32(r + R_START) > MEM32(r + R_COUNT))) return "reader";
    return NULL;
}

/* n bytes through the game's callback to a guest address; 1 when all came. The movie may have ended with an error behind the last of them,
 * the original does not see that either. */
static int picture_read(picture *p, uint32_t to, uint32_t n)
{
    const uint32_t args[3] = { to, n, p->data };
    return void_call_guest(p->movie ? MOVIE_READ : FILE_READ, 3, args, 0) == n && !MEM32(p->reader + R_ERROR);
}
/* The original's own place for its byte: the first argument */
static int picture_byte(picture *p, uint8_t *to)
{
    if (!picture_read(p, p->esp + 0xB, 1)) return 0;
    *to = p->last = MEM8(p->esp + 0xB);
    ++p->taken;
    return 1;
}
static void picture_fed(picture *p, uint32_t n)
{
    if ((p->fed += n) < YIELD_EVERY) return;
    p->fed = 0;
    if (recomp_yield_hook) recomp_yield_hook();
}

static int unpack_file(picture *p, z_stream *z)
{
    const uint32_t r = p->reader;
    if (inflateInit(z) != Z_OK) return 0;
    for (;;) {
        const uint32_t pos = MEM32(r + R_POS);
        if (!MEM32(r + R_COUNT) || pos == MEM32(r + R_START) + MEM32(r + R_COUNT)) {
            if (!picture_read(p, p->esp + 0xB, 1)) return 0;
            if (MEM32(r + R_START) != pos || MEM32(r + R_POS) != pos + 1 || MEM32(r + R_COUNT) - 1u >= 0x400u) return 0;
        }
        const uint32_t start = MEM32(r + R_START);
        uint32_t end = start + MEM32(r + R_COUNT);
        if ((int32_t)end > (int32_t)MEM32(r + R_SIZE)) end = MEM32(r + R_SIZE);
        if (pos < start || (int32_t)pos >= (int32_t)end) return 0;
        const uint32_t from = r + R_BUFFER + (pos - start), n = end - pos;
        z->next_in = GPTR(from); z->avail_in = n;
        const int result = inflate(z, Z_NO_FLUSH);
        const uint32_t used = n - z->avail_in;
        if (!used || (result != Z_OK && result != Z_STREAM_END)) return 0;
        MEM32(r + R_POS) = pos + used;
        p->taken += used;
        p->last = MEM8(from + used - 1);
        if (result == Z_STREAM_END) return 1;
        picture_fed(p, used);
    }
}

static int unpack_movie(picture *p, z_stream *z)
{
    uint8_t head[2], check[4];
    if (!picture_byte(p, &head[0]) || !picture_byte(p, &head[1])) return 0;
    if ((head[0] * 256u + head[1]) % 31u || (head[0] & 15) != Z_DEFLATED || head[0] >> 4 > 7 || (head[1] & 0x20)) return 0;
    if (inflateInit2(z, -15) != Z_OK) return 0;
    for (;;) {
        const uint32_t sure = (p->size - (uint32_t)z->total_out) / 1032u, n = sure < 9u ? 4u : sure - 5u > CHUNK ? CHUNK : sure - 5u;
        if (!picture_read(p, g_esp, n)) return 0;
        z->next_in = GPTR(g_esp); z->avail_in = n;
        p->taken += n;
        const int result = inflate(z, Z_NO_FLUSH);
        if (result == Z_STREAM_END) break;
        if (result != Z_OK || z->avail_in) return 0;
        picture_fed(p, n);
    }
    uint32_t have = z->avail_in;
    if (have > 3) return 0;                 /* ended early: too much was read */
    memcpy(check, z->next_in, have);
    while (have < 4) if (!picture_byte(p, &check[have++])) return 0;
    const uint32_t want = (uint32_t)check[0] << 24 | (uint32_t)check[1] << 16 | (uint32_t)check[2] << 8 | check[3];
    return adler32(adler32(0, NULL, 0), p->bytes, (uInt)z->total_out) == want;
}

/* Where the reader's file stands: behind its buffer */
static uint32_t file_at(uint32_t reader) { return MEM32(reader + R_COUNT) ? MEM32(reader + R_START) + MEM32(reader + R_COUNT) : MEM32(reader + R_POS); }

static void picture_undo(picture *p)
{
    const uint32_t r = p->reader, start = MEM32(r + R_START), count = MEM32(r + R_COUNT), error = MEM32(r + R_ERROR);
    regions_write(p, p->kept);
    if (start == MEM32(r + R_START) && count == MEM32(r + R_COUNT) && !error) return;
    const uint32_t args[4] = { MEM32(r + R_HANDLE), file_at(r), 0, 0 };
    if (void_call_guest(MEM32(0x11446100u), 4, args, 1) == UINT32_MAX) void_log("[swf] the file's position %u did not come back", args[1]);
}

/* 1: a good end; the objects are as after the original, the picture is in p->bytes only */
static int picture_native(picture *p)
{
    z_stream z = { 0 };
    z.next_out = p->bytes; z.avail_out = p->size;
    g_esp = (p->esp - ROOM) & ~15u;
    const int good = p->movie ? unpack_movie(p, &z) : unpack_file(p, &z);
    g_esp = p->esp;
    p->produced = (uint32_t)z.total_out;
    if (z.state) inflateEnd(&z);
    if (good) MEM8(p->esp + 0xB) = MEM8(p->esp + 0xF) = p->last;
    else picture_undo(p);
    return good;
}

static void picture_compare(picture *p, const uint8_t *after, const uint8_t *tail)
{
    static const char *const names[2][5] = { { "arguments", "reader" }, { "arguments", "movie", "inflate state", "window", "reader" } };
    const char *what = NULL;
    uint32_t at = 0;
    const uint8_t *out = GPTR(p->out);
    for (uint32_t i = 0; !what && i < p->size; ++i) if (out[i] != (i < p->produced ? p->bytes[i] : tail[i])) what = "picture", at = i;
    for (int i = 0; i < p->regions; after += p->region[i++].size)
        for (uint32_t k = 0; !what && k < p->region[i].size; ++k) if (MEM8(p->region[i].at + k) != after[k]) what = names[p->movie][i], at = k;
    if (!what && g_eax) what = "result";
    if (!what) return;
    ++sum.different;
    void_log("[swf] DIFFERENT: %s at +%X, picture %llu, %s, %u bytes in, %u of %u out, reader at %u", what, at, (unsigned long long)sum.pictures,
             p->movie ? "packed movie" : "plain movie", p->taken, p->produced, p->size, MEM32(p->reader + R_POS));
}

static void sum_line(uint64_t now)
{
    sum.said = now;
    void_log("[swf] mode %d: %llu pictures (%llu from packed movies), %.2f MB in, %.2f MB out, native %.1f ms, original %.1f ms, left to the original %llu, different %llu",
             swf_mode, (unsigned long long)sum.pictures, (unsigned long long)sum.movie, (double)sum.in / 1e6, (double)sum.out / 1e6, (double)sum.native_ns / 1e6,
             (double)sum.original_ns / 1e6, (unsigned long long)sum.left, (unsigned long long)sum.different);
}

/* Seam before the first instruction of 10D73C90, registers in the globals. 1: done, like its ret. */
int void_bs2_swf_picture(void)
{
    if (swf_inner || !swf_inflate_mode()) return 0;
    const uint64_t from = void_perf_now_ns();
    picture p = { .esp = g_esp };
    const char *why = picture_known(&p);
    ++sum.pictures;
    if (!why) {
        sum.movie += (unsigned)p.movie;
        p.kept = malloc(p.kept_size * (swf_mode == 2 ? 2u : 1u));
        p.bytes = malloc(p.size);
        if (!p.kept || !p.bytes) why = "no memory";
    }
    if (!why) {
        regions_read(&p, p.kept);
        if (!picture_native(&p)) why = "no good end";
    }
    if (!why && swf_mode == 1) memcpy(GPTR(p.out), p.bytes, p.produced);
    const uint64_t now = void_perf_now_ns();
    sum.native_ns += now - from;
    if (why) {
        if (++sum.left <= 20) void_log("[swf] picture %llu left to the original: %s (stream %08X, %u bytes)", (unsigned long long)sum.pictures, why, MEM32(p.esp + 4), p.size);
        free(p.kept); free(p.bytes);
        return 0;
    }
    sum.in += p.taken; sum.out += p.produced;
    if (swf_mode == 1) {
        g_eax = 0;
        g_flag_k = FK_CMP; g_flag_a = g_flag_b = g_flag_cf = 0;
        g_esp += 4;
    } else {
        uint8_t *after = p.kept + p.kept_size, *tail = malloc(p.size);
        if (!tail) void_fatal("no memory for the picture comparison");
        regions_read(&p, after);
        memcpy(tail, GPTR(p.out), p.size);
        picture_undo(&p);
        const uint64_t again = void_perf_now_ns();
        swf_inner = 1;
        sub_10D73C90();
        swf_inner = 0;
        sum.original_ns += void_perf_now_ns() - again;
        picture_compare(&p, after, tail);
        free(tail);
    }
    free(p.kept); free(p.bytes);
    if (now - sum.said > 1000000000ull || !(sum.pictures & 15)) sum_line(now);
    return 1;
}
