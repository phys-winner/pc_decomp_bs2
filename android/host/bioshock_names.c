/*
 * BS2: FName from a string (10D15900) without walking its hash bucket name by name.
 *
 * The engine keeps the names in 4,096 chains (119A9360) and compares each entry of the chain with _wcsicmp (msvcr80 1001485B): about 19 calls
 * for a lookup, every one on another cache line. void_bs2_name_skip runs behind the load of the chain's head and moves on to the first
 * entry that has this name (0: none); the engine's own loop goes on from there, compares that entry itself and takes it.
 *
 *   BIOSHOCK_NAME_FIND   1 = walk and memo (default), 2 = memo and walk, a difference is logged and the walk counts, 0 = off
 *
 * Only guest memory is read, nothing written. 10D15B50 holds the engine's lock for the names around the whole lookup.
 */
#include "host.h"
#include <stdlib.h>
#include <string.h>

#define NAME_ENTRIES 0x119AD368u        /* FNameEntry *Names[], 0 where a name was removed (10D18CD0) */
#define NAME_COUNT   0x119AD36Cu
#define CRT_LOCALE   0x1009406Cu        /* set by setlocale: _wcsicmp then asks the locale */
#define ENTRY_NEXT   0x0Cu              /* { index, flags, .., next, text } */
#define ENTRY_TEXT   0x10u

typedef uint16_t __attribute__((may_alias, aligned(1))) name_char;
typedef struct { uint32_t node, index, hash; } name_memo;
static name_memo name_memos[4096];

static inline uint32_t name_lower(uint32_t c) { return c - 'A' < 26u ? c + 32u : c; }

/* _wcsicmp(a, b) == 0, reading no character it would not read */
static inline int name_equal(uint32_t a, uint32_t b)
{
    const name_char *p = GPTR(a), *q = GPTR(b);
    for (;; ++p, ++q) {
        const uint32_t c = name_lower(*p);
        if (c != name_lower(*q)) return 0;
        if (!c) return 1;
    }
}

static uint32_t name_walk(uint32_t node, uint32_t text)
{
    while (node && !name_equal(node + ENTRY_TEXT, text)) node = MEM32(node + ENTRY_NEXT);
    return node;
}

uint32_t void_bs2_name_skip(uint32_t node, uint32_t text)
{
    static int mode = -1;
    if (__builtin_expect(mode < 0, 0)) {
        const char *e = getenv("BIOSHOCK_NAME_FIND");
        mode = e && *e >= '0' && *e <= '2' ? *e - '0' : 1;
    }
    if (!mode || !node || !text || MEM32(CRT_LOCALE)) return node;
    uint32_t hash = 2166136261u;
    for (const name_char *p = GPTR(text); *p; ++p) hash = (hash ^ name_lower(*p)) * 16777619u;
    name_memo *m = &name_memos[hash >> 20];
    uint32_t known = 0;
    /* The entry is only touched when the table of names still holds it: then it is alive, and with the same text it hangs in this chain. It is
     * still the first one with this text: new entries are only appended. */
    if (m->node && m->hash == hash && m->index < MEM32(NAME_COUNT) && MEM32(MEM32(NAME_ENTRIES) + 4u * m->index) == m->node &&
        MEM32(m->node) == m->index && name_equal(m->node + ENTRY_TEXT, text)) {
        known = m->node;
        if (mode == 1) return known;
    }
    const uint32_t found = name_walk(node, text);
    if (known && known != found) {
        static unsigned told;
        if (told++ < 16) void_log("[bs2] name memo: %08X, chain %08X (text %08X)", known, found, text);
    }
    if (found) *m = (name_memo){ found, MEM32(found), hash };
    return found;
}
