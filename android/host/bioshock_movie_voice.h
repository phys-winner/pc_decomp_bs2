/* Optional PC movie dubbing, streamed into Bink's own locked audio spans.
 * The clock, seeks, pause, volume and lifetime still belong to Bink. */
#ifndef BIOSHOCK_MOVIE_VOICE_H
#define BIOSHOCK_MOVIE_VOICE_H

#include "data_obb.h"
#include <string.h>

typedef struct {
    obb_file file;
    uint32_t channels, frames, position, last_frame;
    double samples_per_frame;
    uint32_t cached_start, cached_frames;
    int16_t samples[32768];
} movie_voice;

/* Read an exact range, including the offset of a stored ZIP entry. */
static int movie_voice_read(const obb_file *file, uint64_t offset, void *target, size_t size);

static uint32_t voice_u32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int movie_voice_init(movie_voice *voice, obb_file file, uint32_t frames, uint32_t fps, uint32_t divisor)
{
    uint8_t h[16];
    if (!frames || !fps || !divisor || file.size < 44 || file.size > 256u * 1024u * 1024u ||
        !movie_voice_read(&file, 0, h, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4) ||
        voice_u32(h + 4) != file.size - 8) return 0;
    uint32_t channels = 0;
    for (uint32_t at = 12; at <= file.size - 8 && at < 65536; ) {
        if (!movie_voice_read(&file, at, h, 8)) return 0;
        uint32_t bytes = voice_u32(h + 4);
        at += 8;
        if (bytes > file.size - at) return 0;
        if (!memcmp(h, "fmt ", 4)) {
            if (channels || bytes < 16 || !movie_voice_read(&file, at, h, 16)) return 0;
            channels = h[2];
            if (h[0] != 1 || h[1] || h[3] || (channels != 1 && channels != 2) ||
                voice_u32(h + 4) != 44100 || voice_u32(h + 8) != 88200 * channels ||
                h[12] != 2 * channels || h[13] || h[14] != 16 || h[15]) return 0;
        } else if (!memcmp(h, "data", 4)) {
            if (!channels || !bytes || bytes % (channels * 2)) return 0;
            uint32_t samples = bytes / (channels * 2);
            double step = 44100.0 * divisor / fps;
            /* The supplied localization trims up to 57 ms of trailing silence. */
            double delta = samples - frames * step;
            if (delta < -11025.0 || delta > 11025.0) return 0;
            voice->file = file;
            voice->file.bias += at;
            voice->file.size = bytes;
            voice->channels = channels;
            voice->frames = samples;
            voice->samples_per_frame = step;
            voice->position = voice->last_frame = voice->cached_frames = 0;
            return 1;
        }
        at += bytes + (bytes & 1u);
    }
    return 0;
}

/* Count only the PCM bytes Bink actually copied, never the unused part of a
 * DirectSound lock. Ordinary frame skips and pauses keep a continuous cursor. */
static int movie_voice_fill(movie_voice *v, uint32_t frame, int16_t *out, uint32_t count, uint32_t channels)
{
    if (!frame || (channels != 1 && channels != 2)) return 0;
    if (frame < v->last_frame || frame - v->last_frame > 60) {
        double position = (frame - 1) * v->samples_per_frame;
        v->position = position < v->frames ? (uint32_t)position : v->frames;
        v->cached_frames = 0;
    }
    v->last_frame = frame;
    while (count && v->position < v->frames) {
        if (!v->cached_frames || v->position - v->cached_start >= v->cached_frames) {
            uint32_t room = sizeof v->samples / sizeof *v->samples / v->channels;
            uint32_t n = v->frames - v->position;
            if (n > room) n = room;
            if (!movie_voice_read(&v->file, v->position * v->channels * 2, v->samples, n * v->channels * 2)) return 0;
            v->cached_start = v->position;
            v->cached_frames = n;
        }
        uint32_t start = v->position - v->cached_start;
        uint32_t n = v->cached_frames - start;
        if (n > count) n = count;
        const int16_t *in = v->samples + start * v->channels;
        if (channels == v->channels) memcpy(out, in, n * channels * 2);
        else if (channels == 2) for (uint32_t i = 0; i < n; ++i) out[2*i] = out[2*i+1] = in[i];
        else for (uint32_t i = 0; i < n; ++i) out[i] = (int16_t)(((int)in[2*i] + in[2*i+1]) / 2);
        v->position += n;
        out += n * channels;
        count -= n;
    }
    if (count) memset(out, 0, count * channels * 2);
    return 1;
}

#endif
