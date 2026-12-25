#include "host.h"
#include <stdlib.h>
/* Near fade of the soft sprites (ground mist, smoke). The particle vertex shader multiplies the alpha by
 * saturate(view depth / FadeInDistance), but sprite emitters always pass 0 = no fade (struct [[pass + 8]] + 0x1C, vertex
 * parameter setter 10C9D2B0). A mist sprite is 400-600 units wide, so one that drifts through the camera plane covered or
 * uncovered the whole screen in a single frame: the picture jumped between clear and milky with nobody touching it.
 * Sprites with the wall fade on (type +0x28 >= 1, distance +0x2C, 64 or 150 units) now fade in front of the camera over
 * NEAR_FACTOR times that distance: a mist sprite fills the screen up to a depth of about 250 units. Sprites without the
 * wall fade (hands, sparks, muzzle flashes) keep the game's value. BIOSHOCK_NEAR_FADE=<factor>, 0 = off (QA). */
#define NEAR_FACTOR 3.0f
#define NEAR_MAX 256.0f
/* Soft sprites with a short wall fade (glows): only what is nearer than the near plane (10 units). Depth clipping is off for
 * sprites, and one that stands exactly in the camera plane (w = +-0.004) reached from the middle of the screen to its
 * corner: the glow of a Vita-Chamber was a teal rectangle after the player had stepped out. */
#define NEAR_SMALL 16.0f
/* The same setter also tells render10 that the next draw is a soft sprite (void_bs2_soft_sprite_take). With "PC colours" off
 * the *_SRGB textures are read undecoded; two such textures are multiplied in the mist, which made it a milky veil.
 * BIOSHOCK_SOFT_SRGB=0 (QA) turns it off. */
static _Thread_local int soft_sprite = -1;
int void_bs2_soft_sprite_take(void) /* 1 soft, 0 another sprite, -1 no sprite was set up since the last call */
{
    int now = soft_sprite;
    soft_sprite = -1;
    return now;
}
uint32_t void_bs2_sprite_near_fade(uint32_t info)
{
    static int decode = -1;
    if (decode < 0) { const char *v = getenv("BIOSHOCK_SOFT_SRGB"); decode = !v || atoi(v) != 0; }
    soft_sprite = decode && (int32_t)MEM32(info + 0x28) >= 1;
    static float factor = -1.0f;
    if (factor < 0.0f) {
        const char *v = getenv("BIOSHOCK_NEAR_FADE");
        float f = v ? strtof(v, NULL) : NEAR_FACTOR;
        factor = f > 0.0f ? f : 0.0f;
        void_log("[near-fade] %.2f\n", (double)factor);
    }
    union { uint32_t u; float f; } own = { MEM32(info + 0x1C) }, wall = { MEM32(info + 0x2C) };
    if (factor == 0.0f || own.f != 0.0f || (int32_t)MEM32(info + 0x28) < 1) return own.u;
    wall.f = wall.f >= 32.0f ? wall.f * factor : NEAR_SMALL;
    if (wall.f > NEAR_MAX) wall.f = NEAR_MAX;
    return wall.u;
}
