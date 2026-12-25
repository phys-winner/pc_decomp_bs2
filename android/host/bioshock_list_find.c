/* BS2: append if absent on a list of words (10973720). A level load searches the list of the level's actors from its start for every actor, about 18600 words each time.
 * The same search, 16 words at a time; appending stays with the original.
 *   BIOSHOCK_LIST_FIND     1 = native (default), 2 = the original runs and is compared, 0 = off
 * The seams (tools/build_android.py) pass arguments only: nothing here may touch the guest registers. */
#include "host.h"
#include <stdlib.h>
#include <string.h>

typedef uint32_t list_four __attribute__((vector_size(16)));
static int list_mode = -1;
static _Thread_local struct { int waiting; uint32_t at; } list_expect;
static struct { unsigned long long searches; unsigned different; } list_sum;

static uint32_t list_search(uint32_t data, uint32_t count, uint32_t item)
{
    const uint8_t *from = GPTR(data);
    const list_four want = { item, item, item, item };
    uint32_t i = 0;
    for (; count - i >= 16u; i += 16u) {
        list_four v[4];
        memcpy(v, from + (size_t)i * 4u, sizeof v);
        const list_four hit = (list_four)(v[0] == want) | (list_four)(v[1] == want) | (list_four)(v[2] == want) | (list_four)(v[3] == want);
        uint64_t half[2];
        memcpy(half, &hit, sizeof half);
        if (half[0] | half[1]) break;
    }
    for (; i < count; ++i) {
        uint32_t v;
        memcpy(&v, from + (size_t)i * 4u, 4);
        if (v == item) break;
    }
    return i;
}

/* 10973720 before its loop, count > 0: the index of the first match, count = none, UINT32_MAX = the original searches. */
uint32_t void_bs2_list_find(uint32_t data, uint32_t count, uint32_t item)
{
    if (__builtin_expect(list_mode < 0, 0)) {
        const char *value = getenv("BIOSHOCK_LIST_FIND");
        list_mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
    }
    if (!list_mode) return UINT32_MAX;
    const uint32_t at = list_search(data, count, item);
    if (list_mode == 1) return at;
    list_expect.at = at; list_expect.waiting = 1;
    return UINT32_MAX;
}

/* Where the original's loop comes out, found or not. */
void void_bs2_list_done(uint32_t at)
{
    if (!list_expect.waiting) return;
    list_expect.waiting = 0;
    if (at != list_expect.at && ++list_sum.different <= 32) void_log("[list-find] DIFFERENT: %u instead of %u", list_expect.at, at);
    if (!(++list_sum.searches & 0x3FFu)) void_log("[list-find] mode 2: %llu searches compared, different %u", list_sum.searches, list_sum.different);
}
