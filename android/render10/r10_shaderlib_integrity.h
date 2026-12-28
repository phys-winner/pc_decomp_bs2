/* Packaged integrity receipt: little-endian magic, size, CRC32. Not authentication. */
#ifndef R10_SHADERLIB_INTEGRITY_H
#define R10_SHADERLIB_INTEGRITY_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t (*r10_lib_crc_fn)(const uint8_t *, uint32_t);
typedef int (*r10_lib_read_fn)(void *, uint8_t *, uint32_t);
static inline uint32_t r10_lib_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
/* 1: original mapping valid; 2: recovered owned read; 0: invalid receipt/source.
 * No allocation or second read on the normal path. Caller retains recovered bytes. */
static inline int r10_lib_verify(const uint8_t **data, uint32_t size, const uint8_t *receipt,
                          size_t receipt_size, r10_lib_crc_fn crc, r10_lib_read_fn read, void *ctx)
{
    if (!receipt || receipt_size != 16 || memcmp(receipt, "BS10CRC1", 8) ||
        !size || r10_lib_le32(receipt + 8) != size) return 0;
    uint32_t expected = r10_lib_le32(receipt + 12);
    if (*data && crc(*data, size) == expected) return 1;
    if (!read) return 0;
    uint8_t *copy = (uint8_t *)malloc(size);
    if (!copy) return 0;
    if (!read(ctx, copy, size) || crc(copy, size) != expected) { free(copy); return 0; }
    *data = copy;
    return 2;
}
#endif
