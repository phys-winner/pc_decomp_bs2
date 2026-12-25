/* A real mouse in BioShock 2's menus. The Flash cursor takes DirectInput motion only (1093FC50): neither WM_MOUSEMOVE nor GetCursorPos moves
 * it, and a new menu starts it in the centre. So the input pump steers it to the hover point with tagged records, and the movie's own axis
 * handler (10A1F120) gets the exact rest of the way for them, as for a touch. The counts alone do not do: between the two the game multiplies
 * them with MouseSensitivity and the picture's shape (pte78 on the realme: 2.77 times too far at 10, from edge to edge at 36). */
#ifndef BIOSHOCK_MOUSE_BS2_H
#define BIOSHOCK_MOUSE_BS2_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include "touch_tap.h"

#define MOUSE_STEER_NS UINT64_C(300000000)   /* a movie that never moves its cursor must not hold a click longer */

typedef struct {
    uint64_t context, frame, started;
    int active, sent, x, y, seen_x, seen_y;
    int width, height, reading;              /* reading: 1 + the axis of the record the game has just taken */
    uint32_t movie, seq[2];                  /* seq: the records on their way */
} mouse_steer;

static void mouse_steer_to(mouse_steer *m, uint64_t context, int x, int y, uint64_t now)
{
    if (m->active && m->context == context && m->x == x && m->y == y) return;
    if (!m->active || m->context != context) m->sent = 0;   /* a correction on its way stays counted while the mouse moves on */
    m->active = 1; m->context = context; m->x = x; m->y = y; m->started = now;
}

static int mouse_steer_clamp(int v, int limit) { return v < 0 ? 0 : v > limit ? limit : v; }

/* What the movie gets for one of our records, up is positive. 0 once steering has ended: the counts themselves never move the cursor. */
static float mouse_steer_rest(const mouse_steer *m, int axis, int current)
{
    int limit = axis ? m->height : m->width, target = mouse_steer_clamp(axis ? m->y : m->x, limit);
    if (!m->active || current < 0 || current > limit) return 0;
    return (float)(axis ? current - target : target - current);
}

/* 1: the cursor is there, or steering ended; 0: on its way. raw: the counts to send now. sample NULL: the machine is not ours to read.
 * unread: a record of ours still waits for the game; it will take the cursor to the newest point, so no other one is needed. */
static int mouse_steer_step(mouse_steer *m, const void_tap_sample *sample, int unread, uint64_t frame, uint64_t now, int raw[2])
{
    raw[0] = raw[1] = 0;
    if (!m->active) return 1;
    if (sample) {
        int at[2] = {sample->x, sample->y}, far = 0;
        m->movie = sample->movie; m->width = sample->width; m->height = sample->height;
        for (int axis = 0; axis < 2; ++axis) {
            float gain = sample->gain[axis];
            if (!isfinite(gain) || fabsf(gain) < .01f) gain = 1;
            int delta = axis ? mouse_steer_clamp(m->y, m->height) - at[1] : mouse_steer_clamp(m->x, m->width) - at[0];
            if (abs(delta) <= 1) continue;
            far = 1;
            raw[axis] = (int)lroundf((float)delta / gain);
            if (!raw[axis]) raw[axis] = delta > 0 ? 1 : -1;   /* the game drops a zero before the axis handler */
        }
        if (!far) { m->active = 0; raw[0] = raw[1] = 0; return 1; }
        if (unread || (m->sent && at[0] == m->seen_x && at[1] == m->seen_y && frame < m->frame + 3)) raw[0] = raw[1] = 0;
        else { m->sent = 1; m->seen_x = at[0]; m->seen_y = at[1]; m->frame = frame; }
    }
    if (now - m->started <= MOUSE_STEER_NS) return 0;
    raw[0] = raw[1] = 0;
    m->active = 0;
    return 1;
}
#endif
