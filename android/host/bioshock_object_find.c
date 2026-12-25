/* BS2: StaticFindObject's table lookup (10CF8C40): 4096 chains over all objects, about 80 steps per call in a level load, and each step waits for the memory of the
 * next object. Here the same walk with the same tests on the same fields in the same order, only the objects to come are asked for ahead of time.
 *
 * The walk ends at the first object that passes everything but the class test (or behind the last one). There the original goes on: it tests that object again,
 * does the class test (which may call the class) and walks on by itself if it fails. So the native part only skips objects that the original would skip.
 * Any object the walk has not passed yet is a correct place to go on, therefore it may also stop early (WALK_LIMIT).
 *
 * Where the next objects are comes from the last walk over the same chain: a list of addresses, oldest object first, because new ones are put in at the head.
 * It is only used for prefetches. Those never fault and change nothing, so a wrong or old address (object gone, chain changed, a second thread) costs time only.
 *
 *   BIOSHOCK_OBJECT_FIND   1 = native (default), 2 = the original does the whole walk and is compared, 0 = off
 *
 * The seams (tools/build_android.py) pass arguments only: nothing here may touch the guest registers. */
#include "host.h"
#include <stdlib.h>
#include <string.h>

#define O_NEXT 0x08u
#define O_OUTER 0x18u
#define O_NAME 0x1Cu
#define O_NUMBER 0x20u
#define O_FLAGS 0x30u
#define CHAINS 4096u
#define HINTS 256u              /* per chain, a power of 2 */
#define AHEAD 16u
#define WALK_LIMIT 1000000u

static int find_mode = -1;
static uint32_t find_hint[CHAINS][HINTS];
static uint32_t find_hints[CHAINS];
static _Thread_local struct { int waiting; uint32_t at, class; } find_expect;
static struct { unsigned long long searches, nothing; unsigned different; } find_sum;

static inline void find_ahead(uint32_t object)
{
    __builtin_prefetch(GPTR(object + O_NEXT));
    __builtin_prefetch(GPTR(object + O_NUMBER));
}

/* The first object from `object` on that passes the tests before the class test, 0 = none. */
static uint32_t find_walk(uint32_t object, uint32_t name, uint32_t number, uint32_t outer, uint32_t any_outer, uint32_t without, uint32_t without_high)
{
    const uint32_t chain = (name ^ number) & (CHAINS - 1u);
    uint32_t *const hint = find_hint[chain];
    uint32_t hints = __atomic_load_n(&find_hints[chain], __ATOMIC_RELAXED);
    if (hints > HINTS) hints = HINTS;
    uint32_t seen[HINTS], steps = 0, fresh = 0, left = hints;
    int changed = 0;
    for (uint32_t i = 1; i <= AHEAD && i <= hints; ++i) find_ahead(hint[hints - i]);
    for (; object; object = MEM32(object + O_NEXT)) {
        if (MEM32(object + O_NAME) == name && MEM32(object + O_NUMBER) == number &&
            !((MEM32(object + O_FLAGS) & without) | (MEM32(object + O_FLAGS + 4u) & without_high)) &&
            ((!outer && any_outer) || MEM32(object + O_OUTER) == outer))
            return object;
        if (steps == WALK_LIMIT) return object;
        seen[steps++ & (HINTS - 1u)] = object;
        if (left && hint[left - 1u] == object) {
            if (--left >= AHEAD) find_ahead(hint[left - AHEAD]);
        } else if (left == hints) {
            ++fresh;                                    /* put in since the last walk */
        } else {
            changed = 1;                                /* one or more were taken out: find the place again */
            for (uint32_t i = 2; i <= 4u && i <= left; ++i) if (hint[left - i] == object) { left -= i; break; }
        }
    }
    /* The whole chain has been walked: remember it for the next time. */
    if (changed || left || (!hints && fresh)) {
        const uint32_t n = steps < HINTS ? steps : HINTS;
        for (uint32_t i = 0; i < n; ++i) hint[i] = seen[(steps - 1u - i) & (HINTS - 1u)];
        __atomic_store_n(&find_hints[chain], n, __ATOMIC_RELAXED);
    } else if (fresh && hints + fresh <= HINTS) {
        for (uint32_t i = 0; i < fresh; ++i) hint[hints + i] = seen[fresh - 1u - i];
        __atomic_store_n(&find_hints[chain], hints + fresh, __ATOMIC_RELAXED);
    }
    return 0;
}

/* 10CF8C40 before its walk, with the head of the chain. Returns the object at which the original goes on, 0 = nothing found. */
uint32_t void_bs2_find_walk(uint32_t head, uint32_t name, uint32_t number, uint32_t outer, uint32_t any_outer, uint32_t without, uint32_t without_high, uint32_t class)
{
    if (__builtin_expect(find_mode != 1, 0)) {
        if (find_mode < 0) {
            const char *value = getenv("BIOSHOCK_OBJECT_FIND");
            find_mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
        }
        if (!find_mode) return head;
        if (find_mode == 2) {
            find_expect.at = find_walk(head, name, number, outer, any_outer, without, without_high);
            find_expect.class = class;
            find_expect.waiting = 1;
            return head;
        }
    }
    return find_walk(head, name, number, outer, any_outer, without, without_high);
}

/* Both ends of 10CF8C40 with its result. Mode 2: without a class the result is the object itself, with one it is that object or one behind it, or nothing. */
void void_bs2_find_done(uint32_t found)
{
    if (__builtin_expect(find_mode != 2, 1) || !find_expect.waiting) return;
    find_expect.waiting = 0;
    uint32_t at = find_expect.at;
    if (find_expect.class && at && found) while (at && at != found) at = MEM32(at + O_NEXT);
    if (at != found && !(find_expect.class && !found) && ++find_sum.different <= 32)
        void_log("[object-find] DIFFERENT: %08X, the original found %08X, class %08X", find_expect.at, found, find_expect.class);
    find_sum.nothing += !found;
    if (!(++find_sum.searches & 0xFFFFu))
        void_log("[object-find] mode 2: %llu searches compared, %llu found nothing, different %u", find_sum.searches, find_sum.nothing, find_sum.different);
}
