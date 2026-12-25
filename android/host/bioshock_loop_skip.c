#include "host.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
/* Three walks over every object of the level, each picture, in which most steps do nothing but wait for memory:
 *  - 10B59320  the actor tick loop (10B58E20). Most actors are deleted / static (flags C00) or dormant: 10B57070
 *              returns at once when 10B568A0 says "not drawn for 5 s" and only copies the tick parity bit.
 *  - 10BC2F48  "Update RigidBody TMs" (10BC2E50). 109BC4B0 does nothing for an actor without a moving body.
 *  - 10B95550 / 10B94E40  reset and collection of the visibility zones' light lists (10B95480, 10B94BA0).
 * The hooks stand at the loop heads. They step over the elements for which the lifted body has no effect (or apply
 * its one effect), and hand every other element to the lifted code, in the original order. On the way they prefetch
 * the lines that the lifted bodies read of the next elements. BIOSHOCK_LOOP_SKIP: 0 lifted only, 1 on (default),
 * 2 lifted code runs for every element and is compared with the prediction. */
#define PF(va) __builtin_prefetch((const void *)GPTR(va))
enum { AHEAD_FAR = 12, AHEAD_NEAR = 5 };
static int skip_mode = -1;
static struct { uint32_t loops, compared[4], different[4], skipped[4], handed[4]; } skip_n;
static const char *const skip_name[4] = { "actors", "bodies", "zone reset", "zone lists" };

static int skip_on(void)
{
    if (skip_mode < 0) {
        const char *env = getenv("BIOSHOCK_LOOP_SKIP");
        skip_mode = env && *env ? atoi(env) : 1;
        void_log("[void] loop skip: BIOSHOCK_LOOP_SKIP=%d", skip_mode);
    }
    return skip_mode;
}

static void skip_check(int kind, int ok, uint32_t object)
{
    ++skip_n.compared[kind];
    if (!ok && ++skip_n.different[kind] <= 8) void_log("[void] loop skip DIFFERENT: %s, object %08x", skip_name[kind], object);
}

static void skip_report(void)
{
    uint32_t n = ++skip_n.loops;
    if (n != 60 && n % 1800) return;
    for (int i = 0; i < 4; ++i)
        void_log("[void] loop skip compare: %s mode %d: %u compared, %u different, %u skipped, %u handed over", skip_name[i],
                 skip_mode, skip_n.compared[i], skip_n.different[i], skip_n.skipped[i], skip_n.handed[i]);
}

/* 10B568A0: the actor has not been drawn for more than 5 s and may sleep. */
static int actor_dormant(uint32_t a)
{
    if (!(MEM32(a + 0xC8u) & 0x400000u)) return 0;
    uint8_t kind = MEM8(a + 0x9Cu);
    if (kind > 1 && kind != 3 && kind != 10 && kind != 7) return 0;
    double now; float seen;
    memcpy(&now, GPTR(MEM32(a + 0x100u) + 0xBCu), 8); memcpy(&seen, GPTR(a + 0x130u), 4);
    if (!(now - (double)seen > 5.0)) return 0;
    return MEM8(MEM32(a + 0xFCu) + 0x70Cu) == 0;
}

static void actor_prefetch(uint32_t list, uint32_t j, uint32_t n)
{
    if (j + AHEAD_FAR < n) {
        uint32_t a = MEM32(list + (j + AHEAD_FAR) * 4u);
        if (a) { PF(a); PF(a + 0x9Cu); PF(a + 0xC8u); PF(a + 0x100u); PF(a + 0x130u); }
    }
    if (j + AHEAD_NEAR < n) {
        uint32_t a = MEM32(list + (j + AHEAD_NEAR) * 4u);
        if (a && !(MEM32(a + 0xC8u) & 0xC00u)) {        /* 10976DC0: state frame, else class */
            uint32_t frame = MEM32(a + 0xCu), cls = MEM32(a + 0x24u);
            PF(MEM32(a) + 0x14Cu);
            if (frame) PF(frame + 0x40u); else if (cls) PF(cls + 0xA8u);
        }
    }
}

/* Loop head 10B59320: world = esi, j = ebx (next index), changed = address of the loop's "ticked" sum [esp + 10h].
 * Returns the next index the lifted body has to handle, or the count. */
uint32_t void_bs2_skip_actors(uint32_t world, uint32_t j, uint32_t changed)
{
    static uint32_t old_j, old_actor, old_flags, old_sum;
    int mode = skip_on();
    if (mode != 1 && mode != 2) return j;
    uint32_t list = MEM32(world + 0x3Cu);
    int32_t count = (int32_t)MEM32(world + 0x40u);
    if (mode == 2 && old_actor) {
        if (j == old_j + 1u) skip_check(0, MEM32(old_actor + 0xC8u) == old_flags && MEM32(changed) == old_sum, old_actor);
        old_actor = 0;
    }
    for (; (int32_t)j < count; ++j) {
        actor_prefetch(list, j, (uint32_t)count);
        uint32_t a = MEM32(list + j * 4u), flags, next, sum = 0;
        if (!a) { if (mode == 2) return j; continue; }
        flags = next = MEM32(a + 0xC8u);
        if (!(flags & 0xC00u)) {
            if (flags & 0x1000u || MEM32(MEM32(a) + 0x14Cu) != 0x10B57070u || !actor_dormant(a)) { ++skip_n.handed[0]; return j; }
            next = flags ^ ((flags ^ (MEM32(MEM32(a + 0x100u) + 0x154u) << 15)) & 0x8000u);
            sum = 1;
        }
        if (mode == 2) { old_j = j; old_actor = a; old_flags = next; old_sum = MEM32(changed) + sum; return j; }
        if (next != flags) MEM32(a + 0xC8u) = next;
        if (sum) MEM32(changed) = MEM32(changed) + 1u;
        ++skip_n.skipped[0];
    }
    return j;
}

/* 109BC4B0 returns before its first effect: no body, no motion object, or 1118C2E0 = 0 (fixed). */
static int body_still(uint32_t a)
{
    uint32_t body = MEM32(a + 0x370u), rigid = body ? MEM32(body + 0x40u) : 0, motion = rigid ? MEM32(rigid + 0xC4u) : 0;
    return !motion || !(MEM8(motion + 0x26u) & 0xCu);
}

/* Loop head 10BC2F48: frame = esp ([+10h] byte offset, [+14h] elements left), total = ebx. Returns how many elements were
 * stepped over; the caller moves its index register. The list was copied to 11839A78 just before the loop. */
uint32_t void_bs2_skip_bodies(uint32_t frame, uint32_t total)
{
    static uint32_t old_actor, old_left; static uint8_t before[0x400];
    int mode = skip_on();
    if (mode != 1 && mode != 2) return 0;
    uint32_t list = MEM32(0x11839A78u), at = MEM32(frame + 0x10u), left = MEM32(frame + 0x14u), skipped = 0;
    if (mode == 2 && old_actor) {
        if (left + 1u == old_left) skip_check(1, !memcmp(before, GPTR(old_actor), sizeof before), old_actor);
        old_actor = 0;
    }
    if (!list || (MEM32(0x11839A7Cu) - list) >> 2 < total || at / 4u + left != total) return 0;   /* the lifted checks speak up */
    for (; left; --left, at += 4u, ++skipped) {
        if (left > AHEAD_FAR) { uint32_t b = MEM32(list + at + AHEAD_FAR * 4u); if (b) { PF(b); PF(b + 0xC8u); PF(b + 0x370u); } }
        if (left > AHEAD_NEAR) { uint32_t b = MEM32(list + at + AHEAD_NEAR * 4u); if (b && !(MEM32(b + 0xC8u) & 0x400u)) { b = MEM32(b + 0x370u); if (b) PF(b + 0x40u); } }
        uint32_t a = MEM32(list + at);
        if (a && !(MEM32(a + 0xC8u) & 0x400u) && (MEM32(MEM32(a) + 0x1FCu) != 0x109BC4B0u || !body_still(a))) { ++skip_n.handed[1]; break; }
        if (mode == 2) { if (a) { old_actor = a; old_left = left; memcpy(before, GPTR(a), sizeof before); } break; }
        ++skip_n.skipped[1];
    }
    if (skipped) { MEM32(frame + 0x10u) = at; MEM32(frame + 0x14u) = left; }
    return skipped;
}

/* 10B95544: for every zone record of the list, 10B90C30(record, 0) = clear "active" (bit 0 of +14h) and bit 1 of its
 * child's +10h; then +108h = 0. 1 = done. */
int void_bs2_zone_reset(uint32_t owner)
{
    if (skip_on() != 1) return 0;
    uint32_t list = MEM32(owner + 0x2Cu); int32_t n = (int32_t)MEM32(owner + 0x30u);
    for (int32_t i = 0; i < n; ++i) {
        if (i + 2 * AHEAD_FAR < n) PF(MEM32(list + (uint32_t)(i + 2 * AHEAD_FAR) * 4u) + 0x108u);
        if (i + AHEAD_FAR < n) { uint32_t r = MEM32(MEM32(list + (uint32_t)(i + AHEAD_FAR) * 4u) + 0x10Cu); if (r) PF(r + 4u); }
        uint32_t z = MEM32(list + (uint32_t)i * 4u), r = MEM32(z + 0x10Cu);
        if (r) {
            uint32_t child = MEM32(r + 4u), v;
            if (child && (v = MEM32(child + 0x10u)) & 2u) MEM32(child + 0x10u) = v & ~2u;
            if ((v = MEM32(r + 0x14u)) & 1u) MEM32(r + 0x14u) = v & ~1u;
        }
        if (MEM32(z + 0x108u)) MEM32(z + 0x108u) = 0;
    }
    skip_n.skipped[2] += (uint32_t)(n > 0 ? n : 0);
    return 1;
}

/* 10B95579, mode 2: the lifted loop has run; its result has to be the one above. */
void void_bs2_zone_reset_check(uint32_t owner)
{
    if (skip_mode != 2) return;
    uint32_t list = MEM32(owner + 0x2Cu); int32_t n = (int32_t)MEM32(owner + 0x30u);
    for (int32_t i = 0; i < n; ++i) {
        uint32_t z = MEM32(list + (uint32_t)i * 4u), r = MEM32(z + 0x10Cu), child = r ? MEM32(r + 4u) : 0;
        skip_check(2, !MEM32(z + 0x108u) && !(r && MEM32(r + 0x14u) & 1u) && !(child && MEM32(child + 0x10u) & 2u), z);
    }
}

/* Loop head 10B94E40: cell = ebx (the zone's object list), i = ebp, owner = [esp + 18h] (collected list at +20h: data,
 * count, capacity). Steps over objects without an active light record and appends the others while they fit. */
uint32_t void_bs2_zone_lists(uint32_t cell, uint32_t i, uint32_t owner)
{
    static uint32_t old_object, old_i, old_count;
    int mode = skip_on();
    if (mode != 1 && mode != 2) return i;
    uint32_t list = MEM32(cell); int32_t n = (int32_t)MEM32(cell + 4u);
    if (mode == 2 && old_object) {
        if (i == old_i + 1u) skip_check(3, MEM32(owner + 0x24u) == old_count, old_object);
        old_object = 0;
    }
    for (; (int32_t)i < n; ++i) {
        if ((int32_t)i + 2 * AHEAD_FAR < n) PF(MEM32(list + (i + 2 * AHEAD_FAR) * 4u) + 0xB4u);
        if ((int32_t)i + AHEAD_FAR < n) { uint32_t r = MEM32(MEM32(list + (i + AHEAD_FAR) * 4u) + 0xB4u); if (r) PF(r + 4u); }
        uint32_t object = MEM32(list + i * 4u), record = MEM32(object + 0xB4u);
        if (!record) { ++skip_n.handed[3]; return i; }                      /* the lifted code creates it */
        uint32_t count = MEM32(owner + 0x24u), add = 0;
        if (MEM32(record + 0x10u) & 1u && owner + 0x20u != record + 4u && (int32_t)(add = MEM32(record + 8u)) > 0) {
            if ((int64_t)(int32_t)count + (int32_t)add > (int32_t)MEM32(owner + 0x28u)) { ++skip_n.handed[3]; return i; }
            if (mode == 1) {
                memcpy(GPTR(MEM32(owner + 0x20u) + count * 4u), GPTR(MEM32(record + 4u)), (size_t)add * 4u);
                MEM32(owner + 0x24u) = count + add;
            }
        } else add = 0;
        if (mode == 2) { old_object = object; old_i = i; old_count = count + add; return i; }
        ++skip_n.skipped[3];
    }
    return i;
}

/* Once per picture, after the actor loop (10B5938C). */
void void_bs2_loop_skip_frame(void) { if (skip_mode == 1 || skip_mode == 2) skip_report(); }
