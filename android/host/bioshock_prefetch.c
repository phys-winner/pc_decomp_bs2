/*
 * BS2: the next objects of the engine's own loops are fetched into the cache while the current one is worked on.
 *
 *   BIOSHOCK_PREFETCH   1 = on (default), 0 = off
 *
 * In the profiles about 22 % of the samples of both guest threads sit on single loads that wait for memory: the first touch of the next actor,
 * primitive or list entry. The engine's console versions prefetched in the same loops; the PC build only kept the empty shells
 * ("for (j = 0; j < 2; ++j) if (j >= count) break;" in 10BD7770 and 109AC370). The actor, rigid body and zone loops: bioshock_loop_skip.c.
 *
 * Called by seams of tools/build_android.py at the head of a loop with the loop's own pointers. Nothing is written, no register or flag is
 * touched. A prefetch cannot fault; a pointer is only followed (a real read) where the loop itself follows it for every entry, or after the same
 * test the loop makes (null, flags). Distances: the object's first field early, what it points to a few entries later.
 */
#include "host.h"
#include <stdlib.h>

#ifndef PREFETCH                /* the test records them */
#define PREFETCH(a) __builtin_prefetch((const void *)GPTR(a), 0, 3)
#endif

static int prefetch_mode = -1;
static int prefetch_on(void)
{
    if (__builtin_expect(prefetch_mode < 0, 0)) {
        const char *e = getenv("BIOSHOCK_PREFETCH");
        prefetch_mode = !(e && *e == '0');
    }
    return prefetch_mode;
}
/* entry i + ahead of an array of pointers, 0 behind its end */
static inline uint32_t entry(uint32_t array, uint32_t i, uint32_t count, uint32_t ahead)
{
    return (int32_t)(i + ahead) < (int32_t)count ? MEM32(array + 4u * (i + ahead)) : 0;
}
/* 109AC370, AEmitter's tick, at its entry: its array of particle emitters, which it walks after 10B57070 */
void void_bs2_prefetch_emitters(uint32_t actor)
{
    if (!prefetch_on()) return;
    PREFETCH(actor + 0x490); PREFETCH(actor + 0x4C8);
    const int32_t n = (int32_t)MEM32(actor + 0x460);
    if (n <= 0) return;
    const uint32_t emitters = MEM32(actor + 0x45C);
    for (int32_t k = 0; k < n && k < 6; ++k) { const uint32_t e = MEM32(emitters + 4u * (uint32_t)k); if (e) { PREFETCH(e); PREFETCH(e + 0x38); } }
}

/* 10BD7770, the visible primitives of a leaf: byte [o + 408] 2 = rejected; [o + 400] = render object, [14] = number of the last picture that had it */
void void_bs2_prefetch_visible(uint32_t array, uint32_t i, uint32_t count)
{
    if (!prefetch_on()) return;
    uint32_t o = entry(array, i, count, 14), p;
    if (o) { PREFETCH(o + 0x400); PREFETCH(o + 0x410); }
    o = entry(array, i, count, 9);
    if (o && MEM8(o + 0x408) != 2 && (p = MEM32(o + 0x400))) PREFETCH(p + 0x4);
    o = entry(array, i, count, 5);
    if (o && MEM8(o + 0x408) != 2 && (p = MEM32(o + 0x400)) && MEM32(p + 0x14) != MEM32(0x11839928u)) {
        PREFETCH(p + 0x24); PREFETCH(p + 0x90); PREFETCH(p + 0x160); PREFETCH(p + 0x1F4); PREFETCH(p + 0x22C); PREFETCH(p + 0x2D0);
    }
}

/* 10BD7770 and 10C4B8A0: list of light actors that ends with 0; at = the entry about to be read. 10953CA0: [light + 404] = its render object.
 * 10C4B8A0's second list holds the render objects themselves, [p] = the actor. What an entry points to is fetched LIGHT_FAR entries ahead (at the
 * head of a list all of them together), what that points to LIGHT_NEAR ahead: its address is read from the first, which is there by then. The two
 * statics only save work: every address is used only inside the entries that this call has found in the list. */
enum { LIGHT_FAR = 9, LIGHT_NEAR = 4 };
static void light_fields(uint32_t a, int object)
{
    PREFETCH(a + 0x58); PREFETCH(a + 0x88); PREFETCH(a + 0xC8);
    if (!object) PREFETCH(a + 0x404);
}
static void light_object(uint32_t p) { PREFETCH(p + 0x4); PREFETCH(p + 0x28); PREFETCH(p + 0x98); PREFETCH(p + 0x100); }
static void lights_ahead(uint32_t at, int objects)
{
    static uint32_t expected, done;                         /* the entry that should come next; the second step is made up to here */
    uint32_t n = 0;                                         /* entries that are there from at on */
    if (!prefetch_on()) return;
    while (n <= LIGHT_FAR && MEM32(at + 4u * n)) ++n;
    const int head = at != expected;
    expected = at + 4u;
    if (head) done = at;
    for (uint32_t i = head ? 0 : LIGHT_FAR; i < n; ++i) {
        const uint32_t a = MEM32(at + 4u * i);
        if (objects) light_object(a); else light_fields(a, 0);
    }
    if (head) return;
    uint32_t i = done - at <= 4u * LIGHT_NEAR ? (done - at) / 4u + 1u : 1u;
    for (const uint32_t stop = i + 2u; i < n && i <= LIGHT_NEAR && i < stop; ++i) {
        const uint32_t a = MEM32(at + 4u * i), b = MEM32(objects ? a : a + 0x404u);
        done = at + 4u * i;
        if (!b) continue;
        if (objects) light_fields(b, 1); else light_object(b);
    }
}
void void_bs2_prefetch_lights(uint32_t at) { lights_ahead(at, 0); }
void void_bs2_prefetch_light_objects(uint32_t at) { lights_ahead(at, 1); }
/* 10C4BD00: list {primitive, next}; 10C4B8A0 reads the primitive and its owner */
void void_bs2_prefetch_lit(uint32_t node)
{
    if (!prefetch_on() || !(node = MEM32(node + 4u))) return;
    uint32_t p = MEM32(node);
    if (p && (p = MEM32(p))) { PREFETCH(p + 0x9D); PREFETCH(p + 0xC8); PREFETCH(p + 0x140); }
    if (!(node = MEM32(node + 4u)) || !(p = MEM32(node))) return;
    PREFETCH(p); PREFETCH(p + 0x90); PREFETCH(p + 0x160); PREFETCH(p + 0x1E8); PREFETCH(p + 0x210);
}

/* Render thread: lists {primitive, next}, the passes 10C52620 (kind 0), 10C05EA0 (1) and 10C056B0 (2) */
void void_bs2_prefetch_primitives(uint32_t node, int kind)
{
    if (!prefetch_on() || !(node = MEM32(node + 4u))) return;
    uint32_t p = MEM32(node);
    if (kind == 1 && p && (p = MEM32(p + 0x4C))) PREFETCH(p + 0x74);
    if (kind == 0 && p) {                                   /* 10C52620 reads [[p + 4C] + 74] under just these conditions */
        const uint32_t flags = MEM32(p + 0x90);
        if (!(flags & 0x18u) && (flags & 6u) && MEM8(p + 0x60) == 8 && MEM32(p + 0x64) && (p = MEM32(p + 0x4C))) PREFETCH(p + 0x74);
    }
    if (!(node = MEM32(node + 4u))) return;
    PREFETCH(node + 4u);
    if (!(p = MEM32(node))) return;
    PREFETCH(p + 0x60); PREFETCH(p + 0x90);
    if (kind == 1) { PREFETCH(p + 0x4C); return; }
    PREFETCH(p + 0x1E8);
    if (kind == 0) { PREFETCH(p + 0x50); PREFETCH(p + 0x21C); }
    else { PREFETCH(p + 0xF0); PREFETCH(p + 0xAC); }
}
/* 10B39220: list {primitive, 4: element, C: 0 for a static mesh, 10: section, next at 14}, nodes side by side. A mesh [p + 4C] has its sections at
 * [mesh + 88] (20 bytes) and their batches at [mesh + 7C] (38 bytes); the loop reads both of every node that 10B385B0 lets pass. One step of that chain
 * per node: the primitive 4 nodes ahead, its mesh 3, the section 2, the batch 1. */
static uint32_t element_mesh(uint32_t node)                 /* 10B385B0's simple case, 0: not looked at */
{
    const uint32_t p = MEM32(node);
    return !p || MEM32(node + 0xCu) || MEM32(p + 0x50u) == 0xFFFFFFFFu || MEM32(p + 0x21Cu) ? 0 : MEM32(p + 0x4Cu);
}
void void_bs2_prefetch_elements(uint32_t node)
{
    uint32_t mesh;
    if (!prefetch_on() || !(node = MEM32(node + 0x14u))) return;
    if ((mesh = element_mesh(node))) { const uint32_t batch = MEM32(mesh + 0x7Cu) + 0x38u * MEM32(MEM32(mesh + 0x88u) + 0x20u * MEM32(node + 0x10u) + 0x18u); PREFETCH(batch + 0x18); PREFETCH(batch + 0x34); }
    if (!(node = MEM32(node + 0x14u))) return;
    if ((mesh = element_mesh(node))) PREFETCH(MEM32(mesh + 0x88u) + 0x20u * MEM32(node + 0x10u) + 0x18u);
    if (!(node = MEM32(node + 0x14u))) return;
    if ((mesh = element_mesh(node))) { PREFETCH(mesh + 0x7C); PREFETCH(mesh + 0x88); }
    if (!(node = MEM32(node + 0x14u))) return;
    const uint32_t p = MEM32(node), next = MEM32(node + 0x14u);
    if (p) { PREFETCH(p + 0x4C); PREFETCH(p + 0x9C); PREFETCH(p + 0x1E8); PREFETCH(p + 0x21C); }
    if (next) PREFETCH(next);
}
/* The primitive that is drawn after this one: its two matrices and the fields around the draw. 10C523B0 (primitive at 0, next at 8), 10B38650 (C, 14) */
void void_bs2_prefetch_drawn(uint32_t node, uint32_t next_at, uint32_t primitive_at)
{
    if (!prefetch_on() || !(node = MEM32(node + next_at))) return;
    const uint32_t p = MEM32(node + primitive_at);
    if (!p) return;
    PREFETCH(p + 0xC0); PREFETCH(p + 0x100); PREFETCH(p + 0x13C); PREFETCH(p + 0x18C); PREFETCH(p + 0x1E0); PREFETCH(p + 0x21C); PREFETCH(p + 0x4C);
}
