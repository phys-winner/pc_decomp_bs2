/* BS2: small reads from the game's files without the way through three calls per value.
 *
 * FArchive::ByteOrderSerialize (10901F80) calls the archive's Serialize through its table; for a file that is 10930740 of the buffered reader (table
 * 1145DA94). A level load and the start read about 40 million values of 1 to 4 bytes like this. Here only the plain case is done: the bytes are
 * all in the reader's buffer. Refills, seeks, errors, the end of the file, reads across the end of the buffer, swapped byte order and every
 * other class of archive run the original, with nothing changed before.
 *
 *   BIOSHOCK_ARCHIVE_READ   1 = native (default), 2 = the original runs and is compared with what native would have done, 0 = off
 *
 * The seams (tools/build_android.py) pass arguments only: nothing here may touch the guest registers. */
#include "host.h"
#include <stdlib.h>
#include <string.h>

/* 10930740, only compared, never called from here. In two parts, because tools/state_locals.py takes a whole address in a host file for a
 * function the host calls and then keeps it out of the register interface. */
#define FILE_SERIALIZE (0x10900000u + 0x30740u)
/* the reader, plain file: 1 KB buffer */
#define R_POS    0x78u          /* position in the file */
#define R_START  0x7Cu          /* position of the buffer's first byte */
#define R_COUNT  0x80u          /* bytes in the buffer */
#define R_BYTES  0x84u
#define R_ROOM   0x400u
/* the reader, file of packed blocks: 4 unpacked blocks of 32 KB */
#define R_PACKED 0x494u
#define R_OFFSET 0x498u         /* position in the block */
#define R_BLOCKS 0x4A4u
#define R_BLOCK  0x4B4u         /* which of the 4 */
#define B_COUNT  0x08u
#define B_BYTES  0x0Cu
#define B_ROOM   0x8000u
#define READER_WORDS ((R_BYTES + 0x38u) / 4u)

/* Where the bytes are and which word of the reader moves on; 0 = not the plain case. Nothing is written. */
static inline uint32_t archive_find(uint32_t reader, uint32_t size, uint32_t *moves)
{
    uint32_t at, count, bytes;
    if (!MEM32(reader + R_PACKED)) {
        at = MEM32(reader + R_POS) - MEM32(reader + R_START);
        count = MEM32(reader + R_COUNT);
        bytes = reader + R_BYTES;
        *moves = reader + R_POS;
        if (count > R_ROOM) return 0;
    } else {
        const uint32_t slot = MEM32(reader + R_BLOCK);
        if (slot > 3u) return 0;
        const uint32_t block = MEM32(reader + R_BLOCKS + slot * 4u);
        at = MEM32(reader + R_OFFSET);
        count = MEM32(block + B_COUNT);
        bytes = block + B_BYTES;
        *moves = reader + R_OFFSET;
        if (count > B_ROOM) return 0;
    }
    /* size 0 and below: the original does nothing, but it is not worth a line here */
    if (at >= count || size - 1u >= count - at) return 0;
    return bytes + at;
}

static int archive_mode = -1;

/* Mode 2: what the read at hand should come to, one per thread of the game. */
static _Thread_local struct {
    int waiting, called;
    uint32_t reader, to, size, call[3];
    uint32_t object[READER_WORDS];      /* the reader without its buffer: 0 to 84, 484 to 4BC */
    uint8_t bytes[B_ROOM];
} archive_expect;
static struct { unsigned long long reads, bytes; unsigned different; } archive_sum;

static void archive_differs(const char *what, uint32_t reader, uint32_t to, uint32_t size)
{
    if (++archive_sum.different <= 32) void_log("[archive-read] DIFFERENT %s: reader %08X, to %08X, %u bytes", what, reader, to, size);
}
static void archive_words(uint32_t reader, uint32_t *out)
{
    memcpy(out, GPTR(reader), R_BYTES);
    memcpy(out + R_BYTES / 4u, GPTR(reader + 0x484u), 0x38u);
}
static void archive_load_mode(void)
{
    const char *value = getenv("BIOSHOCK_ARCHIVE_READ");
    archive_mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
}
static __attribute__((noinline)) void archive_expected(uint32_t reader, uint32_t to, uint32_t size)
{
    if (archive_expect.waiting) archive_differs("the read before did not come to its end", archive_expect.reader, archive_expect.to, archive_expect.size);
    archive_expect.waiting = 0;
    if (archive_expect.called) {
        archive_expect.called = 0;
        if (archive_expect.call[0] != reader || archive_expect.call[1] != to || archive_expect.call[2] != size) archive_differs("the call", reader, to, size);
    }
    uint32_t moves;
    const uint32_t from = archive_find(reader, size, &moves);
    if (!from) return;
    memcpy(archive_expect.bytes, GPTR(from), size);
    archive_words(reader, archive_expect.object);
    /* the reader reads the number of its blocks (4A0) into itself: those bytes change as well, before the position moves on */
    for (uint32_t i = 0; i < size; i++) {
        const uint32_t word = to + i - reader;
        if (word < R_BYTES) ((uint8_t *)archive_expect.object)[word] = archive_expect.bytes[i];
        else if (word - 0x484u < 0x38u) ((uint8_t *)archive_expect.object)[R_BYTES + word - 0x484u] = archive_expect.bytes[i];
    }
    archive_expect.object[moves - reader < R_BYTES ? (moves - reader) / 4u : (R_BYTES + moves - reader - 0x484u) / 4u] += size;
    archive_expect.reader = reader; archive_expect.to = to; archive_expect.size = size;
    archive_expect.waiting = 1;
}

/* Behind the entry of 10930740. 1 = done, the seam leaves the function. */
int void_bs2_archive_read(uint32_t reader, uint32_t to, uint32_t size)
{
    if (__builtin_expect(archive_mode != 1, 0)) {
        if (archive_mode < 0) archive_load_mode();
        if (archive_mode == 2) archive_expected(reader, to, size);
        if (archive_mode != 1) return 0;
    }
    uint32_t moves;
    const uint32_t from = archive_find(reader, size, &moves);
    if (!from) return 0;
    switch (size) {
    case 1: MEM8(to) = MEM8(from); break;
    case 2: MEM16(to) = MEM16(from); break;
    case 4: MEM32(to) = MEM32(from); break;
    default: memmove(GPTR(to), GPTR(from), size);
    }
    MEM32(moves) += size;
    return 1;
}

/* 10901F80 before its call of the archive's Serialize. 1 = done, the seam goes on behind the call. */
int void_bs2_archive_serialize(uint32_t function, uint32_t reader, uint32_t to, uint32_t size)
{
    if (function != FILE_SERIALIZE) return 0;
    if (__builtin_expect(archive_mode < 0, 0)) archive_load_mode();
    if (__builtin_expect(archive_mode == 2, 0)) {
        archive_expect.called = 1;
        archive_expect.call[0] = reader; archive_expect.call[1] = to; archive_expect.call[2] = size;
        return 0;
    }
    return void_bs2_archive_read(reader, to, size);
}

/* The good ends of 10930740 (only reached by the original). */
void void_bs2_archive_done(uint32_t reader)
{
    if (__builtin_expect(archive_mode != 2, 1) || !archive_expect.waiting) return;
    archive_expect.waiting = 0;
    uint32_t object[READER_WORDS];
    archive_words(reader, object);
    if (reader != archive_expect.reader) archive_differs("the reader", reader, archive_expect.to, archive_expect.size);
    else if (memcmp(object, archive_expect.object, sizeof object)) archive_differs("the reader's words", reader, archive_expect.to, archive_expect.size);
    if (memcmp(GPTR(archive_expect.to), archive_expect.bytes, archive_expect.size)) archive_differs("the bytes", reader, archive_expect.to, archive_expect.size);
    archive_sum.bytes += archive_expect.size;
    if (!(++archive_sum.reads & 0xFFFFFu))
        void_log("[archive-read] mode 2: %llu reads compared, %llu bytes, different %u", archive_sum.reads, archive_sum.bytes, archive_sum.different);
}
