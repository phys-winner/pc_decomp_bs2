/* Draws left out while their pipeline compiles (r10_vulkan.c async_request): what else must go, and how long to wait. Tested by
 * tests/test_r10_reuse.c.
 *
 * The scene draws a mesh in several passes: one that writes depth and the ambient light, then one per light that adds to it with the
 * same vertices and no depth write. Without the first the others would add light to whatever lies behind the mesh. */
#ifndef R10_PARTNERS_H
#define R10_PARTNERS_H
#include <stdint.h>

#define R10_PARTNERS 256u
typedef struct r10_partners { uint64_t picture; uint32_t count; uint64_t key[R10_PARTNERS]; } r10_partners;

static inline uint64_t r10_partner_key(const uint64_t *word, uint32_t words)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < words; ++i) { h = (h ^ word[i]) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
    return h ? h : 1;
}

/* The base pass of this mesh is missing in picture `picture` (never 0). A full table forgets the rest: as without it. */
static inline void r10_partners_add(r10_partners *t, uint64_t picture, uint64_t key)
{
    if (t->picture != picture) {
        t->picture = picture; t->count = 0;
        for (uint32_t i = 0; i < R10_PARTNERS; ++i) t->key[i] = 0;
    }
    if (t->count >= R10_PARTNERS / 2) return;
    uint32_t at = (uint32_t)key % R10_PARTNERS;
    while (t->key[at] && t->key[at] != key) at = (at + 1) % R10_PARTNERS;
    if (!t->key[at]) { t->key[at] = key; ++t->count; }
}

static inline int r10_partners_has(const r10_partners *t, uint64_t picture, uint64_t key)
{
    if (t->picture != picture) return 0;
    for (uint32_t at = (uint32_t)key % R10_PARTNERS; t->key[at]; at = (at + 1) % R10_PARTNERS) if (t->key[at] == key) return 1;
    return 0;
}

/* Time to wait for the pipelines of moving meshes: at most `limit` a picture, four times that in a row, and a twentieth of the time that
 * passes comes back. So a new character costs one hitch and never a slide show. */
typedef struct r10_wait_bank { uint64_t limit, saved, at, picture, left; } r10_wait_bank;

static inline uint64_t r10_wait_left(r10_wait_bank *b, uint64_t picture, uint64_t now)
{
    if (!b->limit) return 0;
    if (b->picture != picture) {
        const uint64_t back = b->at ? (now - b->at) / 20u : 4u * b->limit;
        b->saved = b->saved + back > 4u * b->limit ? 4u * b->limit : b->saved + back;
        b->at = now;
        b->picture = picture;
        b->left = b->saved < b->limit ? b->saved : b->limit;
    }
    return b->left;
}

static inline void r10_wait_spent(r10_wait_bank *b, uint64_t ns)
{
    b->left = ns < b->left ? b->left - ns : 0;
    b->saved = ns < b->saved ? b->saved - ns : 0;
}

/* Pictures with draws left out are not shown: the last whole picture (after a load: the loading screen) stays while the pipelines
 * compile. `play`: ns in a row at most, a tenth of the time that passes comes back; `scene`: the same for the first picture of a scene,
 * that is after half a second or more without one. Then the picture is shown with its holes. 0 = off. */
typedef struct r10_hold { uint64_t play, scene, left, at, scene_at; int fresh, settle, held; } r10_hold;
#define R10_HOLD_SCENE_GAP 500000000ull

/* At the end of a picture. `scene`: it drew the 3D scene; `missing`: draws were left out. 1: do not show it; h->left is the time that
 * may be spent on waiting. The picture after one with holes is not shown either: what the game knows about visibility is from the holes. */
static inline int r10_hold_picture(r10_hold *h, uint64_t now, int scene, int missing)
{
    if (!h->play && !h->scene) return 0;
    const uint64_t passed = h->at ? now - h->at : 0;
    h->at = now;
    if (h->held) h->left = passed < h->left ? h->left - passed : 0;
    else if (h->left < h->play) h->left = h->left + passed / 10u < h->play ? h->left + passed / 10u : h->play;
    if (scene || missing) {
        if (!h->scene_at || now - h->scene_at > R10_HOLD_SCENE_GAP + (h->held ? passed : 0)) {
            h->fresh = 1;
            h->left = h->scene > h->play ? h->scene : h->play;
        }
        h->scene_at = now;
    }
    if (missing && (h->held ? h->left != 0 : h->left > h->play / 4u)) { h->settle = 1; return h->held = 1; }   /* no stutter on an empty account */
    if (!missing && scene && h->settle && h->left) { h->settle = 0; return h->held = 1; }
    h->settle = h->held = 0;
    if (scene || missing) {
        h->fresh = 0;
        if (h->left > h->play) h->left = h->play;
    }
    return 0;
}
#endif
