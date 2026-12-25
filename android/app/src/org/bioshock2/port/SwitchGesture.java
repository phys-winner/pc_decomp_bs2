package org.bioshock2.port;

/**
 * The three selector buttons without Android. WEAPON (the reload button): tap = reload; a swipe changes the weapon (left/right) or
 * the plasmid (up/down) by one item after FIRST_DP and one more for every STEP_DP; held for HOLD_MS it vibrates and then a swipe up
 * opens the weapon wheel, down the plasmid wheel, and the same touch chooses. PLASMID: tap = next, swipe up/down = as above, hold =
 * the plasmid wheel. SWITCH (the old separate button): one item per swipe, the wheels as WEAPON, a tap explains it.
 */
final class SwitchGesture {
    static final int WEAPON = 0, PLASMID = 1, SWITCH = 2;
    static final int HOLD_MS = 300;
    static final float TAP_DP = 24, SWIPE_DP = 24, OPEN_DP = 26, STILL_DP = 14, FIRST_DP = 36, STEP_DP = 60;
    /** Results of up(). */
    static final int NONE = 0, TAP = 1, SELECT = 2, NEXT_PLASMID = 3, PREVIOUS_PLASMID = 4, NEXT_WEAPON = 5, PREVIOUS_WEAPON = 6;

    private int pointer = -1, kind, category = -1, selected = -1;
    private int swipeAxis = -1, swipeCategory = -1, swipeStep, swipeDelta;
    private boolean armed, moved, aimed;
    private float startX, startY, originX, originY;
    /** The screen and the wheel's radius with its margin; 0 = the wheel fits everywhere. */
    private float areaWidth, areaHeight, areaRadius;

    boolean owns(int id) { return pointer >= 0 && pointer == id; }
    boolean active() { return pointer >= 0; }
    boolean pressed(int button) { return pointer >= 0 && kind == button; }
    /** The held button waits for the direction. */
    boolean armed() { return pointer >= 0 && armed && category < 0; }
    /** The open wheel (0 weapons, 1 plasmids) or -1. */
    int category() { return pointer >= 0 ? category : -1; }
    int selected() { return selected; }
    int swipeCategory() { return swipeCategory; }
    int takeSwipeDelta() { int result = swipeDelta; swipeDelta = 0; return result; }
    float originX() { return originX; }
    float originY() { return originY; }
    void area(float width, float height, float radius) { areaWidth = width; areaHeight = height; areaRadius = radius; }
    /** Centre of the drawn wheel: where the finger opened it, moved inward until it fits on the screen. The choice is measured from here. */
    float centerX() { return inside(originX, areaWidth, areaRadius); }
    float centerY() { return inside(originY, areaHeight, areaRadius); }
    private static float inside(float at, float size, float radius) { return size > 0 ? Math.max(radius, Math.min(size - radius, at)) : at; }

    boolean down(int id, int button, float x, float y) {
        if (pointer >= 0) return false;
        pointer = id; kind = button; category = selected = swipeCategory = -1; swipeAxis = -1; swipeStep = swipeDelta = 0; armed = moved = aimed = false;
        startX = originX = x; startY = originY = y;
        return true;
    }
    /** HOLD_MS after down: true when the hold counts (vibrate), false when the finger already swipes. */
    boolean hold() {
        if (pointer < 0 || armed || moved) return false;
        armed = true;
        if (kind == PLASMID) category = PLASMID;
        return true;
    }
    /** items: how many sectors the open wheel has, for both categories. Returns true when something visible changed. */
    boolean move(float x, float y, float dp, int[] items) {
        if (pointer < 0) return false;
        if (Math.hypot(x - startX, y - startY) > STILL_DP * dp) moved = true;
        if (!armed && kind != SWITCH) {
            float dx = x - startX, dy = y - startY;
            if (swipeAxis < 0) {
                if (Math.abs(dx) >= Math.abs(dy) * 1.4f && Math.abs(dx) >= FIRST_DP * dp) {
                    if (kind == WEAPON) { swipeAxis = 0; swipeCategory = Loadout.WEAPONS; }
                } else if (Math.abs(dy) >= Math.abs(dx) * 1.4f && Math.abs(dy) >= FIRST_DP * dp) {
                    swipeAxis = 1; swipeCategory = Loadout.PLASMIDS;
                }
            }
            if (swipeAxis >= 0) {
                float way = (swipeAxis == 0 ? dx : -dy) / dp, far = Math.abs(way) - FIRST_DP;
                int next = far < 0 ? 0 : (int)Math.signum(way) * (1 + (int)(far / STEP_DP));
                if (next != swipeStep) { swipeDelta += next - swipeStep; swipeStep = next; return true; }
            }
        }
        if (!armed) return false;
        if (category < 0) {
            float dy = y - startY;
            if (Math.abs(dy) < OPEN_DP * dp || Math.abs(dy) < Math.abs(x - startX)) return false;
            category = dy < 0 ? WEAPON : PLASMID;
            originX = x; originY = y; selected = -1;
            return true;
        }
        // A wheel that was moved inward may open with an item already under the finger: nothing is chosen before the finger moves.
        if (Math.hypot(x - originX, y - originY) >= 12 * dp) aimed = true;
        int next = aimed ? TouchLayout.sector(x - centerX(), y - centerY(), items[category], 24 * dp) : -1;
        if (next == selected) return false;
        selected = next;
        return true;
    }
    int up(float x, float y, float dp, int[] items) {
        if (pointer < 0) return NONE;
        move(x, y, dp, items);
        int result = NONE;
        float dx = x - startX, dy = y - startY;
        if (category >= 0) result = selected >= 0 ? SELECT : NONE;
        else if (armed) result = NONE;
        else if (kind != SWITCH) result = swipeAxis < 0 && Math.hypot(dx, dy) < TAP_DP * dp ? TAP : NONE;
        else if (Math.max(Math.abs(dx), Math.abs(dy)) < SWIPE_DP * dp) result = TAP;
        else if (Math.abs(dx) >= Math.abs(dy)) result = dx > 0 ? NEXT_WEAPON : PREVIOUS_WEAPON;
        else result = dy < 0 ? NEXT_PLASMID : PREVIOUS_PLASMID;
        pointer = -1;
        return result;
    }
    /** The wheel and the choice stay readable after up() until the next down(). */
    int lastCategory() { return category; }
    int kind() { return kind; }
    void cancel() { pointer = -1; armed = false; category = selected = swipeCategory = -1; swipeAxis = -1; swipeStep = swipeDelta = 0; }
}
