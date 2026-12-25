#include "host.h"
#include <stdlib.h>
#include <string.h>

/* BS2: how often a water volume asks Havok which bodies are inside it.
 * AFluidVolume's tick (109A00A0) runs that query when the level time passes
 * +5ECh and then sets the next time (1099B450): a volume that was drawn in the
 * last second gets "now", so it asks again on every tick; any other one waits
 * its CheckInterval (+600h) plus up to 50 ms. On the owner's place after the
 * cutscene nine volumes in view cost 1.06 ms per picture that way. Volumes in
 * view now ask at a fixed interval too. BIOSHOCK_FLUID_CHECK_MS (perf-flags):
 * milliseconds of level time, 0 = the original "every tick". */
void void_bs2_fluid_next_check(uint32_t volume)
{
    static float interval = -1.0f;
    if (interval < 0.0f) {
        const char *env = getenv("BIOSHOCK_FLUID_CHECK_MS");
        int ms = env && *env ? atoi(env) : 50;
        interval = ms < 0 || ms > 500 ? 0.0f : (float)ms / 1000.0f;
        void_log("[void] water volumes in view look for bodies every %.0f ms", interval * 1000.0f);
    }
    uint32_t level = MEM32(volume + 0xFCu);
    if (interval == 0.0f || !level) return;
    float now, next;
    memcpy(&now, GPTR(level + 0x54Cu), 4);
    memcpy(&next, GPTR(volume + 0x5ECu), 4);
    if (next != now) return;
    next = now + interval + (float)((volume >> 6) & 7u) * 0.001f;   /* neighbours do not all ask in the same picture */
    memcpy(GPTR(volume + 0x5ECu), &next, 4);
}
