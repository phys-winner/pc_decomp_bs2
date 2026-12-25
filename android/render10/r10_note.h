/* The log of cache lines behind the draw hints (r10_ahead.c), apart from r10.h so that the host's call path can write to it as well. */
#ifndef R10_NOTE_H
#define R10_NOTE_H
#include <stdint.h>

#define R10_AHEAD_LINES (1u << 16)
#define R10_AHEAD_RECENT 256u
extern struct r10_ahead_notes { uint32_t *line, used, room, recent[R10_AHEAD_RECENT]; } r10_ahead_notes;
static inline int r10_noting(void) { return r10_ahead_notes.used < r10_ahead_notes.room; }
static inline void r10_note(const void *p)
{
    struct r10_ahead_notes *n = &r10_ahead_notes;
    const uint32_t used = n->used, line = (uint32_t)((uintptr_t)p >> 6);
    if (used >= n->room || n->recent[line % R10_AHEAD_RECENT] == line) return;      /* off or full; or it was touched a moment ago */
    n->recent[line % R10_AHEAD_RECENT] = line;
    n->line[used] = line;
    n->used = used + 1u;
}
#endif
