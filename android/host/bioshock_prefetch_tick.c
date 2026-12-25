/*
 * BS2: more prefetches in the manner of bioshock_prefetch.c, for loads of the main thread that still wait for memory (profiles k26).
 *
 *   BIOSHOCK_PREFETCH_TICK   1 = on (default), 0 = off
 *
 * Nothing is written, no register or flag is touched. A prefetch cannot fault; a pointer is only followed (a real read) where the engine
 * follows it as well for the same object, or after the same test (null, count).
 */
#include "host.h"
#include <stdlib.h>
#include <string.h>

#ifndef PREFETCH                /* the test records them */
#define PREFETCH(a) __builtin_prefetch((const void *)GPTR(a), 0, 3)
#endif

static int tick_mode = -1;
static int tick_on(void)
{
    if (__builtin_expect(tick_mode < 0, 0)) {
        const char *e = getenv("BIOSHOCK_PREFETCH_TICK");
        tick_mode = !(e && *e == '0');
    }
    return tick_mode;
}

/* 10B57070, AActor::Tick, at its entry: what the tick reads after the script event. [a + 2E4] 10B588D5, [frame + C] 10B5036A, [a + 64], [a + 80]
 * 10B58946, [a + 164] 10B56A93; [class + 1F8], [state + 1F8]: hash bucket of the event "Tick" (name 150) in 10CF8AF0. */
void void_bs2_prefetch_tick(uint32_t a)
{
    if (!tick_on() || !a) return;
    PREFETCH(a + 0x2E4); PREFETCH(a + 0x64); PREFETCH(a + 0x80); PREFETCH(a + 0x164);
    const uint32_t frame = MEM32(a + 0xC), cls = MEM32(a + 0x24);
    if (frame) PREFETCH(frame + 0xC);
    if (cls) PREFETCH(cls + 0x1F8);
}

/* The same for the actors that the tick loop 10B59320 reaches next; for actor_prefetch in bioshock_loop_skip.c, which has already fetched
 * the lines 0, 9C, C8, 100 and 130 of these actors. Stages: 6 ahead the object's lines, 4 ahead what frame and class point to, 2 ahead the function. */
static uint32_t ticks(uint32_t list, uint32_t j, uint32_t n)
{
    if (j >= n) return 0;
    const uint32_t a = MEM32(list + 4u * j);
    if (!a) return 0;
    const uint32_t flags = MEM32(a + 0xC8);
    if (flags & 0xC00u) return 0;
    const uint32_t kind = MEM8(a + 0x9C), level = MEM32(a + 0x100);
    if (flags & 0x400000u && level && (kind <= 1 || kind == 3 || kind == 7 || kind == 10)) {    /* 10B568A0: may sleep, not drawn for 5 s */
        double now; float seen;
        memcpy(&now, GPTR(level + 0xBCu), 8); memcpy(&seen, GPTR(a + 0x130u), 4);
        if (now - (double)seen > 5.0) return 0;                 /* its last test, [[a + FC] + 70C], would be one more line to wait for */
    }
    return a;
}
void void_bs2_prefetch_tick_ahead(uint32_t list, uint32_t j, uint32_t n)
{
    if (!tick_on()) return;
    uint32_t a = ticks(list, j + 6, n), frame, cls, p;
    if (a) {
        PREFETCH(a + 0x2E4); PREFETCH(a + 0x64); PREFETCH(a + 0x80); PREFETCH(a + 0x164);
        if ((frame = MEM32(a + 0xC))) { PREFETCH(frame + 0xC); PREFETCH(frame + 0x58); }
        if ((cls = MEM32(a + 0x24))) PREFETCH(cls + 0x1F8);
    }
    if ((a = ticks(list, j + 4, n))) {
        if ((frame = MEM32(a + 0xC)) && (p = MEM32(frame + 0x58))) PREFETCH(p + 0x1F8);
        if ((cls = MEM32(a + 0x24)) && (p = MEM32(cls + 0x1F8))) PREFETCH(p + 0x1C);
        if (MEM32(MEM32(a) + 0x14C) == 0x10D55750u) { PREFETCH(a + 0x54C); PREFETCH(a + 0x52C); PREFETCH(a + 0x594); }     /* pawns: 10D50686 */
    }
    if ((a = ticks(list, j + 2, n)) && (frame = MEM32(a + 0xC)) && (p = MEM32(frame + 0x58)) && (p = MEM32(p + 0x1F8))) PREFETCH(p + 0x1C);
}

/* Flash (HUD, menus): a movie clip's children, {.., character} of 8 bytes. Hit test 10D82AC0 (from the last to the first), display 10D99A50 and
 * advance 10D999E6 (both forward; count = the loop's own bound). */
static uint32_t clip_child(uint32_t array, uint32_t i) { return MEM32(array + 8u * i + 4u); }
void void_bs2_prefetch_flash_hit(uint32_t array, uint32_t i)
{
    if (!tick_on() || (int32_t)i < 3) return;
    const uint32_t c = clip_child(array, i - 3u);
    if (c) { PREFETCH(c); PREFETCH(c + 0x50); PREFETCH(c + 0x8C); }
}
void void_bs2_prefetch_flash_show(uint32_t array, uint32_t i, uint32_t count)
{
    if (!tick_on() || (int32_t)(i + 3u) >= (int32_t)count) return;
    const uint32_t c = clip_child(array, i + 3u);
    if (c) { PREFETCH(c); PREFETCH(c + 0x6C); PREFETCH(c + 0x80); }
}
void void_bs2_prefetch_flash_advance(uint32_t array, uint32_t i, uint32_t count)
{
    if (!tick_on() || (int32_t)(i + 4u) >= (int32_t)count) return;
    const uint32_t c = clip_child(array, i + 4u);
    if (c) { PREFETCH(c); PREFETCH(c + 0x6E); }
}
