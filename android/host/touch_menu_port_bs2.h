/* The port's own settings page: root frame 25, which tools/patch_native_settings.py adds to pausePC.swf (the original has
 * 24 frames). Stage pixels, the same geometry as the constants at the top of that file (tests/test_port_menu_hits.py).
 * The page reports its rows with fscommand("PortSettings", "layout=COUNT|MASK"); bit N of MASK: row N is a slider. */
#ifndef VOID_TOUCH_MENU_PORT_BS2_H
#define VOID_TOUCH_MENU_PORT_BS2_H
#define PORT_MENU_FRAME 25
#define PORT_MENU_ROWS 12
#define PORT_MENU_TARGETS (PORT_MENU_ROWS + 5 + 1) /* rows, tabs, Back */
#define PORT_MENU_LAYOUT(count, mask) ((count) | (mask) << 8)
/* Returns 0 when the target is not on the page, 1 for a button, -1 for a slider. rect: left, top, right, bottom. */
static inline int port_menu_target(int layout, int target, float rect[4])
{
    int count = layout & 255, kind = 1;
    float x, y, half_width, half_height;
    if (target < 0 || target >= PORT_MENU_TARGETS || count < 1 || count > PORT_MENU_ROWS) return 0;
    if (target < PORT_MENU_ROWS) {
        int split = (count + 1) / 2;
        if (target >= count) return 0;
        x = target < split ? 412.f : 870.f;
        y = 212.f + 61.f * (float)(target < split ? target : target - split);
        half_width = 222.f; half_height = 29.f;
        if (layout >> (8 + target) & 1) kind = -1;
    } else if (target < PORT_MENU_ROWS + 5) {
        x = 641.f + 176.f * (float)(target - PORT_MENU_ROWS - 2);
        y = 152.f;
        half_width = 84.f; half_height = 22.f;
    } else {
        x = 633.f; y = 676.8f; half_width = 73.f; half_height = 16.f;
    }
    rect[0] = x - half_width; rect[1] = y - half_height; rect[2] = x + half_width; rect[3] = y + half_height;
    return kind;
}
static inline int port_menu_inside(const float rect[4], float x, float y)
{
    return x >= rect[0] && x <= rect[2] && y >= rect[1] && y <= rect[3];
}
#endif
