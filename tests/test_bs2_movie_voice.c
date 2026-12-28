/* Host regression for the Bink PCM adapter. No game files or sound output. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include "../android/host/bioshock_movie_voice.h"

enum { BIAS = 23, RATE = 44100 };
static uint8_t bytes[BIAS + 44 + 4 * RATE];
static int fail_reads;

static int movie_voice_read(const obb_file *file, uint64_t offset, void *target, size_t size)
{
    if (fail_reads || offset > file->size || size > file->size - offset) return 0;
    assert(file->bias + offset + size <= sizeof bytes);
    memcpy(target, bytes + file->bias + offset, size);
    return 1;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static obb_file wave(uint32_t channels)
{
    uint8_t *p = bytes + BIAS;
    uint32_t len = RATE * 2 * channels;
    memcpy(p, "RIFF", 4);
    put32(p + 4, len + 36);
    memcpy(p + 8, "WAVEfmt ", 8);
    put32(p + 16, 16);
    put32(p + 20, 1 + (channels << 16));
    put32(p + 24, RATE);
    put32(p + 28, len);
    put32(p + 32, channels * 2 + (16 << 16));
    memcpy(p + 36, "data", 4);
    put32(p + 40, len);
    for (uint32_t i = 0; i < len / 2; ++i) {
        int16_t v = (int16_t)(i % 30000);
        memcpy(p + 44 + 2*i, &v, 2);
    }
    return (obb_file){.bias = BIAS, .size = 44 + len};
}

int main(void)
{
    static int16_t out[2 * RATE + 10];
    static movie_voice voice;
    obb_file file = wave(1);
    assert(movie_voice_init(&voice, file, 30, 30, 1));
    assert(!movie_voice_fill(&voice, 0, out, 16, 2));
    assert(movie_voice_fill(&voice, 1, out, 7000, 2));
    assert(movie_voice_fill(&voice, 2, out + 14000, RATE - 7000 + 5, 2));
    for (int i = 0; i < RATE; ++i) assert(out[2*i] == i % 30000 && out[2*i+1] == out[2*i]);
    for (int i = 2 * RATE; i < 2 * RATE + 10; ++i) assert(!out[i]);
    assert(movie_voice_fill(&voice, 1, out, 3, 1));
    assert(out[0] == 0 && out[1] == 1 && out[2] == 2);

    file = wave(2);
    assert(movie_voice_init(&voice, file, 30, 30, 1));
    assert(movie_voice_fill(&voice, 1, out, 20, 1));
    assert(out[0] == 0 && out[1] == 2 && out[19] == 38);
    assert(movie_voice_fill(&voice, 3, out, RATE - 20, 2));
    for (int i = 0; i < 2 * (RATE - 20); ++i) assert(out[i] == (i + 40) % 30000);
    fail_reads = 1;
    assert(!movie_voice_fill(&voice, 1, out, 20, 2));
    fail_reads = 0;
    assert(!movie_voice_init(&voice, file, 60, 30, 1));
    assert(!movie_voice_init(&voice, file, 30, 0, 1));
    assert(!movie_voice_init(&voice, file, 30, 30, 0));
    put32(bytes + BIAS + 40, UINT32_MAX);
    assert(!movie_voice_init(&voice, file, 30, 30, 1));
    file = wave(1);
    bytes[BIAS + 20] = 3;
    assert(!movie_voice_init(&voice, file, 30, 30, 1));
    file = wave(1);
    --file.size;
    assert(!movie_voice_init(&voice, file, 30, 30, 1));
    puts("BS2 movie voice PASS");
    return 0;
}
