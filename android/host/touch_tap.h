#ifndef VOID_TOUCH_TAP_H
#define VOID_TOUCH_TAP_H
#include <stdint.h>
/* VM-owned, read-only BS2 Flash/WindowsClient diagnostics. */
typedef struct {
    uint32_t movie;
    int width, height, x, y, gain_known;
    /* -1 unavailable/unsupported; 0 pending Notify; 1 consumed hover. */
    int hover_ready;
    float gain[2];
    /* Forward Notify transform, diagnostic only: x/y above are PRE-transform. */
    float stage_scale[2], stage_y_offset;
} void_tap_sample;
int void_bioshock_tap_sample(void_tap_sample *out);
#endif
