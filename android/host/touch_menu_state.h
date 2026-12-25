#ifndef VOID_TOUCH_MENU_STATE_H
#define VOID_TOUCH_MENU_STATE_H
#include <math.h>
#include "touch_tap.h"
typedef struct {
    uint32_t movie;
    int frame, pause, clear, delete_visible;
    /* Frame 3 only: visible row -> SlotN + 1 and display-list identity.
     * Zero means no existing save. Selection comes from SaveLoadHighlight. */
    int save_snapshot, save_selected;
    int save_rows[18];
    uint32_t save_slots[18];
    int port_layout; /* frame 25 only: rows of the port's page (touch_menu_port_bs2.h) */
} void_menu_sample;
int void_bioshock_menu_sample(uint32_t movie, void_menu_sample *out);

#include "touch_menu_hits.h"
#include "touch_menu_port_bs2.h"
#include "touch_save_hits.h"
static inline int void_menu_save_row(const void_tap_sample *tap, const void_menu_sample *menu,
                                      int x, int y)
{
    if (!menu->pause || !menu->clear || menu->movie != tap->movie || menu->frame != 3 ||
        !menu->save_snapshot || !isfinite(tap->stage_scale[0]) ||
        !isfinite(tap->stage_scale[1]) || !isfinite(tap->stage_y_offset) || fabsf(tap->stage_y_offset)>32768 ||
        tap->stage_scale[0] <= 0 || tap->stage_scale[1] <= 0 ||
        tap->stage_scale[0] > 64 || tap->stage_scale[1] > 64) return -1;
    int sx = (int)((double)x * tap->stage_scale[0]);
    int sy = (int)((double)y * tap->stage_scale[1] + tap->stage_y_offset);
    for (unsigned row = 0; row < 18; ++row)
        if (menu->save_rows[row] > 1 && sx >= menu_save_hits[row][0] &&
            sx <= menu_save_hits[row][2] && sy >= menu_save_hits[row][1] &&
            sy <= menu_save_hits[row][3]) return (int)row;
    return -1;
}
/* Return -1 for a native slider track, or a bound VK for a drawn hint.
 * W79's cursor is PRE-Notify. Reproduce 10A1F620's truncation and transform
 * once, rather than assuming the viewport itself is a 1280x720 stage. */
static inline int void_menu_hit(const void_tap_sample *tap, const void_menu_sample *menu,
                                int x, int y, float min_raw_height)
{
    if (!menu->pause || !menu->clear || menu->movie != tap->movie ||
        !isfinite(tap->stage_scale[0]) || !isfinite(tap->stage_scale[1]) ||
        !isfinite(tap->stage_y_offset) || fabsf(tap->stage_y_offset) > 32768 || tap->stage_scale[0] <= 0 ||
        tap->stage_scale[1] <= 0 || tap->stage_scale[0] > 64 || tap->stage_scale[1] > 64) return 0;
    float sx = (int)((double)x * tap->stage_scale[0]);
    float sy = (int)((double)y * tap->stage_scale[1] + tap->stage_y_offset);
    for (unsigned i = 0; i < sizeof menu_slider_hits / sizeof *menu_slider_hits; ++i)
        if (menu->frame == menu_slider_hits[i].frame &&
            sx >= menu_slider_hits[i].left && sx <= menu_slider_hits[i].right &&
            sy >= menu_slider_hits[i].top && sy <= menu_slider_hits[i].bottom) return -1;
    if (menu->frame == PORT_MENU_FRAME) for (int row = 0; row < PORT_MENU_ROWS; ++row) {
        float rect[4];
        if (port_menu_target(menu->port_layout, row, rect) < 0 && port_menu_inside(rect, sx, sy)) return -1;
    }
    if (menu->frame != 3 && menu->frame != 4 && menu->frame != 19) return 0;
    float half = fmaxf(11.5f, min_raw_height * tap->stage_scale[1] * .5f);
    if (menu->delete_visible && sx >= 199 && sx <= 1090 && fabsf(sy - 602.5f) <= half) return 0x2E;
    /* Plain BACK text overlays the transparent stock button. Include all of
     * the drawn text and enlarge its vertical zone, using Pause's Escape. */
    half = fmaxf(11, min_raw_height * tap->stage_scale[1] * .5f);
    if (sx >= 529 && sx <= 745 && fabsf(sy - 675.5f) <= half) return 0x1B;
    return 0;
}
#endif
