package org.bioshock2.port;

import java.util.List;

/** Deterministic control placement and radial geometry, independent of Android for host checks. */
final class TouchLayout {
    private TouchLayout() {}
    /** Stable control ids; saved custom positions use NAMES, never these numbers. */
    static final int FIRE = 0, ALT = 1, JUMP = 2, DUCK = 3, USE = 4, WEAPON = 5, BOARD = 6, MORE = 7,
        PAUSE = 8, SCORES = 9, SETTINGS = 10, KEYBOARD = 11, MODE = 12, FIRE2 = 13, AIM = 14, RESCUE = 15, HARVEST = 16, REROLL = 17, HACK = 18, INVENTORY = 19, PREVIOUS = 20, NEXT = 21, BUTTON1 = 22, BUTTON2 = 23, BUTTON3 = 24, DIARY = 25,
        SWITCH = 26, ALT2 = 27, EVE = 28, MELEE = 29, TK_SHIELD = 30, COUNT = 31;
    static final String INVENTORY_OPACITY = "touchOpacityinventory";
    static final String[] NAMES = {"fire", "alt", "jump", "duck", "use", "weapon", "board", "more",
        "pause", "scores", "settings", "keyboard", "mode", "fire2", "aim", "rescue", "harvest", "reroll", "hack", "inventory", "previous", "next", "button1", "button2", "button3", "diary",
        "switch", "alt2", "eve", "melee", "tkshield"};
    static final int ON_SCREEN = 1, IN_RADIAL = 2;
    static boolean validDisplay(int mode) { return mode >= 0 && mode <= (ON_SCREEN | IN_RADIAL); }
    static boolean defaultRadial(int control) {
        return control == AIM || control == HACK || control == RESCUE || control == HARVEST;
    }
    /** Anchor corners of the safe area. */
    static final int BOTTOM_RIGHT = 0, BOTTOM_LEFT = 1, TOP_LEFT = 2, TOP_RIGHT = 3;
    static final int[] CORNER = {BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT,
        BOTTOM_LEFT, BOTTOM_LEFT, TOP_LEFT, TOP_LEFT, TOP_RIGHT, TOP_RIGHT, TOP_LEFT, BOTTOM_LEFT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, BOTTOM_RIGHT, TOP_RIGHT,
        BOTTOM_RIGHT, BOTTOM_LEFT, TOP_LEFT, BOTTOM_RIGHT, BOTTOM_LEFT};
    /**
     * Centres in dp from the anchor corner, and diameters: the scheme "Joint" (preset 0). Reload is under the
     * right thumb; the plasmid switch sits above the left stick. The other presets replace single rows (PRESETS).
     * EVE is placed under the health bar.
     */
    static final float[] DX = {158, 58, 150, 54, 250, 258, 128, 36, 30, 82, 34, 88, 30, 190, 330, 330, 420, 330, 330, 0, 330, 420, 400, 480, 560, 40, 236, 64, 80, 160, 139};
    static final float[] DY = {150, 204, 44, 102, 206, 118, 292, 248, 30, 30, 34, 34, 84, 180, 60, 230, 230, 230, 150, 0, 76, 76, 142, 142, 142, 40, 44, 186, 96, 258, 201};
    static final float[] SIZE = {96, 84, 70, 62, 62, 62, 50, 48, 44, 44, 44, 44, 44, 64, 56, 66, 66, 66, 62, 48, 62, 62, 62, 62, 62, 52, 64, 66, 46, 58, 54};
    /** Setting "touchPreset": 0 joint, 1 two hands (weapon right, plasmid left), 2 triggers (both at the top for the index fingers). */
    static final int JOINT = 0, TWO_HANDS = 1, TRIGGERS = 2;
    static int preset = JOINT;
    /** {control, corner, dx, dy, size}: what a preset changes. */
    private static final float[][][] PRESETS = {{}, {
        {FIRE, BOTTOM_RIGHT, 140, 142, 96}, {ALT, BOTTOM_LEFT, 84, 192, 88}, {JUMP, BOTTOM_RIGHT, 138, 44, 66},
        {DUCK, BOTTOM_RIGHT, 48, 88, 62}, {WEAPON, BOTTOM_RIGHT, 240, 112, 62}, {USE, BOTTOM_RIGHT, 236, 198, 62},
        {SWITCH, BOTTOM_RIGHT, 222, 40, 64}, {MELEE, BOTTOM_RIGHT, 56, 226, 58}, {AIM, BOTTOM_RIGHT, 316, 56, 56},
        {MORE, BOTTOM_LEFT, 34, 268, 48}, {BOARD, BOTTOM_LEFT, 162, 288, 50}, {TK_SHIELD, BOTTOM_RIGHT, 48, 158, 54}}, {
        {FIRE, BOTTOM_RIGHT, 70, 282, 92}, {ALT, BOTTOM_LEFT, 64, 228, 88}, {JUMP, BOTTOM_RIGHT, 132, 64, 68},
        {DUCK, BOTTOM_RIGHT, 53, 112, 62}, {USE, BOTTOM_RIGHT, 141, 150, 62}, {WEAPON, BOTTOM_RIGHT, 220, 84, 62},
        {SWITCH, BOTTOM_RIGHT, 304, 60, 64}, {AIM, BOTTOM_RIGHT, 226, 164, 56}, {MELEE, BOTTOM_RIGHT, 156, 295, 56},
        {MORE, BOTTOM_LEFT, 34, 150, 48}, {BOARD, BOTTOM_LEFT, 146, 292, 50}, {TK_SHIELD, BOTTOM_RIGHT, 53, 194, 54}}};
    private static float[] spec(int control) {
        if (preset > 0 && preset < PRESETS.length) for (float[] row : PRESETS[preset]) if (row[0] == control) return row;
        return new float[]{control, CORNER[control], DX[control], DY[control], SIZE[control]};
    }
    static float designSize(int control) { return spec(control)[4]; }
    /** Number of buttons on the screen by the setting "touchButtonCount". */
    static final int[] BUTTON_COUNTS = {8, 10, 13};
    /**
     * What stands on the screen without a choice of the player. Weapon and plasmid buttons carry their tap, hold,
     * and swipe actions; ten adds melee and aim, thirteen the diary and one free place for hacking.
     */
    static boolean defaultOnScreen(int control, int buttons, boolean twoSwitches) {
        switch (control) {
        case SWITCH: return twoSwitches; // opt-in legacy button; the integrated reload/plasmid controls are the default
        case BOARD: return true;
        case ALT2: return preset == JOINT;
        case MELEE: case AIM: return buttons >= 10;
        case DIARY: return buttons >= 13;
        case FIRE2: case PREVIOUS: case NEXT: return false;
        default: return true;
        }
    }
    /** {x, y, radius} of the zone between the weapon and the plasmid button that holds both; null when they lie apart. */
    static float[] joint(float fx, float fy, float fr, float ax, float ay, float ar, float dp) {
        float distance = (float)Math.hypot(ax - fx, ay - fy), gap = distance - fr - ar;
        if (!(distance > 1) || gap > 48 * dp || gap < -.5f * Math.min(fr, ar)) return null;
        float at = (fr + gap * .5f) / distance;
        return new float[]{fx + (ax - fx) * at, fy + (ay - fy) * at, Math.max(20 * dp, Math.min(26 * dp, gap * .5f + 11 * dp))};
    }
    /** Smallest finger target, whatever the player's control size. */
    static final float MIN_DP = 44;
    static final int MAX_DP = 200;
    /** The smallest designed combat control; below its scale the floor keeps the arc. */
    static final float SMALLEST_DP = 62;
    /** Combat controls follow the thumbs in left-handed mode; utilities keep their corner. */
    static boolean mirrored(int control) { return control <= MORE || control == FIRE2 || (control >= AIM && control < INVENTORY) || control == PREVIOUS || control == NEXT || control == SWITCH || control == ALT2 || control == MELEE || control == TK_SHIELD || (control >= BUTTON1 && control <= BUTTON3); }
    /** Order of placement: what the thumb uses most claims its place first. */
    static final int[] ORDER = {FIRE, ALT, JUMP, DUCK, WEAPON, USE, SWITCH, ALT2, MELEE, AIM, RESCUE, HARVEST, REROLL, HACK, PREVIOUS, NEXT, FIRE2, EVE, MORE, BOARD, PAUSE, SCORES, SETTINGS, KEYBOARD, MODE, BUTTON1, BUTTON2, BUTTON3, DIARY, TK_SHIELD};
    /** Height of the default cluster in dp; scale is limited so it fits the safe area. */
    static final float CLUSTER_DP = 290;

    /** Largest control scale at which the right cluster still fits a short screen. */
    static float fitScale(float scale, float safeHeightDp) {
        float limit = Math.max(.65f, (safeHeightDp - 40) / CLUSTER_DP);
        return Math.max(.65f, Math.min(Float.isFinite(scale) ? scale : 1, limit));
    }

    /** Default centre {x,y} in pixels for a control inside the safe rectangle. */
    static float[] anchor(int control, float left, float top, float right, float bottom, float density,
                          float scale, boolean leftHanded) {
        float[] spec = spec(control);
        int corner = (int)spec[1];
        if (leftHanded && mirrored(control))
            corner = corner == BOTTOM_RIGHT ? BOTTOM_LEFT : corner == BOTTOM_LEFT ? BOTTOM_RIGHT :
                corner == TOP_LEFT ? TOP_RIGHT : TOP_LEFT;
        // Below the smallest designed control the 44dp floor keeps sizes, so spacing stops shrinking too.
        float spacing = mirrored(control) ? Math.max(scale, MIN_DP / SMALLEST_DP) : 1;
        float dx = spec[2] * density * spacing;
        float dy = spec[3] * density * spacing;
        float x = corner == BOTTOM_RIGHT || corner == TOP_RIGHT ? right - dx : left + dx;
        float y = corner == BOTTOM_RIGHT || corner == BOTTOM_LEFT ? bottom - dy : top + dy;
        return new float[]{x, y};
    }
    static float size(int control, float density, float scale) {
        return Math.max(MIN_DP, designSize(control) * (mirrored(control) ? scale : 1)) * density;
    }

    /** Pause sits in the screen's own top-left corner; the health group begins to the right of it (hudLeftMin). The FPS counter lies under it. */
    static final float PAUSE_PAD_DP = 6;
    static float[] pauseCorner(float density) {
        float size = Math.max(MIN_DP, SIZE[PAUSE]) * density, pad = PAUSE_PAD_DP * density;
        return new float[]{pad, pad, pad + size, pad + size};
    }

    /** Interface scale: 150% on phones (smallest width below 600 dp), 100% on tablets. */
    static float defaultUiScale(int smallestWidthDp) { return smallestWidthDp > 0 && smallestWidthDp < 600 ? 1.5f : 1f; }
    static float clampUiScale(float uiScale) { return Float.isFinite(uiScale) ? Math.max(1, Math.min(1.5f, uiScale)) : 1; }

    /**
     * The health/EVE group of BioShock 2 (hypo gears to the end of the default health bar) on its
     * 1280x720 stage, with a margin for fingertips. void_bs2_flash_edges puts the group at the
     * screen's left edge, unscaled, and the stage maps uniformly at height/720.
     */
    static final float[] VITALS_STAGE = {36, 20, 300, 128};
    /** Setting "hudOffset" as a share of the screen width: the native side moves the HUD groups inward by the same. */
    static float hudOffset = .05f;
    /** The share the left HUD group needs at least, so that it begins to the right of the pause button. */
    static float hudLeftMin;
    static float leftMin(float width, float height, float density) {
        if (!(width > 0) || !(height > 0)) return 0;
        return Math.max(0, Math.min(.15f, (pauseCorner(density)[2] + 6 * density - VITALS_STAGE[0] * height / 720f) / width));
    }
    static float[] vitals(float width, float height) {
        if (!(width > 0) || !(height > 0)) return null;
        float k = height / 720f;
        float shift = width * Math.max(hudOffset, hudLeftMin);
        return new float[]{shift + VITALS_STAGE[0] * k, VITALS_STAGE[1] * k, shift + VITALS_STAGE[2] * k, VITALS_STAGE[3] * k};
    }

    /** Health/EVE at the top left. (The rectangle of BioShock 1's "new diary" hint is gone: it pushed the whole cluster 80 dp away.) */
    static void reserveHud(float left, float top, float right, float bottom, List<float[]> out) {
        float w = right - left, h = bottom - top;
        if (!(w > 0) || !(h > 0)) return;
        float[] gauge = vitals(w, h);
        if (gauge != null) out.add(new float[]{left + gauge[0], top, left + gauge[2], top + gauge[3]});
    }

    static boolean overlaps(float[] a, float[] b, float gap) {
        return a[0] < b[2] + gap && a[2] + gap > b[0] && a[1] < b[3] + gap && a[3] + gap > b[1];
    }
    private static boolean fits(float[] r, List<float[]> others, float gap) {
        if (others != null) for (float[] other : others) if (overlaps(r, other, gap)) return false;
        return true;
    }

    static float[] movementStick(float left, float top, float right, float bottom, float radius, float dp,
                                 boolean leftHanded, List<float[]> occupied, List<float[]> reserved) {
        float width = right - left, height = bottom - top, pad = 8 * dp;
        float zoneLeft = left + (leftHanded ? width * .6f : 0) + pad;
        float zoneRight = right - (leftHanded ? 0 : width * .6f) - pad;
        float zoneTop = top + height * .35f + pad, zoneBottom = bottom - pad;
        float minSize = Math.min(32 * dp, 2 * radius);
        for (float size = 2 * radius; ; size = Math.max(minSize, size - 8 * dp)) {
            float x = leftHanded ? zoneRight - size / 2 : zoneLeft + size / 2;
            float[] rect = place(x, zoneBottom - size / 2, size, zoneLeft, zoneTop, zoneRight, zoneBottom,
                4 * dp, 4 * dp, occupied, reserved);
            if (rect != null) return rect;
            if (size == minSize) return null;
        }
    }

    static float[] inventoryTab(float left, float top, float right, float bottom, float size, float dp,
                                List<float[]> occupied, List<float[]> reserved) {
        float center = (left + right) / 2, half = size / 2;
        if (right - left < size) return null;
        for (float y = bottom - 8 * dp; y - size >= top + 2 * size; y -= 4 * dp) {
            float[] rect = {center - half, y - size, center + half, y};
            if (fits(rect, occupied, 8 * dp) && fits(rect, reserved, 8 * dp)) return rect;
        }
        return null;
    }

    static float inventorySize(float dp, float scale, int customSize, float width, float height) {
        float preferred = dp * (customSize > 0 ? customSize : 48 * scale);
        // Leave room for two rows on at least one side of the tab.
        return Math.min(preferred, Math.min(width, height / 5));
    }

    static float stickAlpha(int visibility, boolean moving, float opacity) {
        if (visibility == 0 || (!moving && visibility != 2)) return 0;
        return moving ? Math.max(.45f, opacity) : opacity * .22f;
    }

    static int weaponSwipeStep(float dx, float dy, float dp) {
        return Math.abs(dx) >= Math.abs(dy) * 1.4f ? (int)(dx / (72 * dp)) : 0;
    }

    /**
     * Square {left,top,right,bottom} of the given size nearest to (cx,cy) inside
     * the area which overlaps neither occupied nor reserved rectangles; null
     * without room.
     */
    static float[] place(float cx, float cy, float size, float left, float top, float right, float bottom,
                         float step, float gap, List<float[]> occupied, List<float[]> reserved) {
        if (!(size > 0) || !(step > 0) || right - left < size || bottom - top < size) return null;
        cx = Math.max(left + size / 2, Math.min(right - size / 2, cx));
        cy = Math.max(top + size / 2, Math.min(bottom - size / 2, cy));
        float[] preferred = {cx - size / 2, cy - size / 2, cx + size / 2, cy + size / 2};
        if (fits(preferred, occupied, gap) && fits(preferred, reserved, gap)) return preferred;
        float[] best = null;
        float score = Float.POSITIVE_INFINITY;
        for (float y = top; y <= bottom - size + .01f; y += step) for (float x = left; x <= right - size + .01f; x += step) {
            float distance = (x + size / 2 - cx) * (x + size / 2 - cx) + (y + size / 2 - cy) * (y + size / 2 - cy);
            if (distance >= score) continue;
            float[] candidate = {x, y, x + size, y + size};
            if (fits(candidate, occupied, gap) && fits(candidate, reserved, gap)) { best = candidate; score = distance; }
        }
        return best;
    }

    /** The right thumb's combat cluster, moved as one group so muscle memory survives HUD clearance. */
    static final int[] CLUSTER = {FIRE, ALT, JUMP, DUCK, WEAPON, USE, SWITCH, MELEE, AIM};
    /** Largest shared cluster shift as a fraction of the safe area. */
    static final float MAX_SHIFT_X = .15f, MAX_SHIFT_Y = .30f;
    /** Index of the vehicle minimap in reserveHud's list: shown only in vehicle game types. */
    static final int HUD_MINIMAP = 3;
    static boolean clustered(int control) {
        if ((int)spec(control)[1] != BOTTOM_RIGHT) return false;
        for (int member : CLUSTER) if (member == control) return true;
        return false;
    }

    /**
     * Smallest shared shift {dx,dy} of the given squares which keeps them inside
     * the area and clear of reserved rectangles: a vertical correction first,
     * then sideways toward the screen centre. Null without a fitting shift.
     */
    static float[] clusterShift(List<float[]> squares, float left, float top, float right, float bottom,
                                List<float[]> reserved, float gap, float step, boolean leftHanded) {
        if (squares.isEmpty() || !(step > 0)) return new float[]{0, 0};
        float minX = Float.POSITIVE_INFINITY, minY = Float.POSITIVE_INFINITY;
        float maxX = Float.NEGATIVE_INFINITY, maxY = Float.NEGATIVE_INFINITY;
        for (float[] r : squares) { minX = Math.min(minX, r[0]); minY = Math.min(minY, r[1]); maxX = Math.max(maxX, r[2]); maxY = Math.max(maxY, r[3]); }
        float loX = left - minX, hiX = right - maxX, loY = top - minY, hiY = bottom - maxY;
        if (loX > hiX + .01f || loY > hiY + .01f) return null;
        // Inward only, and never so far that the cluster leaves its thumb.
        float maxDx = MAX_SHIFT_X * (right - left), maxDy = MAX_SHIFT_Y * (bottom - top);
        if (leftHanded) { loX = Math.max(loX, 0); hiX = Math.min(hiX, maxDx); }
        else { hiX = Math.min(hiX, 0); loX = Math.max(loX, -maxDx); }
        loY = Math.max(loY, -maxDy); hiY = Math.min(hiY, maxDy);
        if (loX > hiX + .01f || loY > hiY + .01f) return null;
        float dx0 = Math.max(loX, Math.min(hiX, 0)), dy0 = Math.max(loY, Math.min(hiY, 0));
        float[] best = null;
        float score = Float.POSITIVE_INFINITY;
        if (shiftFits(squares, dx0, dy0, reserved, gap)) return new float[]{dx0, dy0};
        for (float dy = loY; dy <= hiY + .01f; dy += step) {
            float s = dy * dy;
            if (s < score && shiftFits(squares, dx0, dy, reserved, gap)) { score = s; best = new float[]{dx0, dy}; }
        }
        if (best != null) return best;
        for (float dy = loY; dy <= hiY + .01f; dy += step) for (float dx = loX; dx <= hiX + .01f; dx += step) {
            float s = dx * dx * 4 + dy * dy;
            if (s < score && shiftFits(squares, dx, dy, reserved, gap)) { score = s; best = new float[]{dx, dy}; }
        }
        return best;
    }
    private static boolean shiftFits(List<float[]> squares, float dx, float dy, List<float[]> reserved, float gap) {
        if (reserved == null) return true;
        for (float[] r : squares) {
            float[] moved = {r[0] + dx, r[1] + dy, r[2] + dx, r[3] + dy};
            for (float[] other : reserved) if (overlaps(moved, other, gap)) return false;
        }
        return true;
    }

    /**
     * The original weapon bar (native UTHUD DisplayWeaponBar with UTHUD's
     * defaults): HUDScale is ClipX/1280, each card WeaponBarScale x
     * WeaponBoxWidth = 75 units wide and 0.75 x 64 = 48 tall, the selected one
     * SelectedWeaponScale 1.5 times, the row centred plus WeaponBarXOffset 70
     * with its bottom WeaponBarY 16 above the edge. The port's HUD scale
     * multiplies it from the top-left origin with the clip divided, so the
     * centre and bottom stay anchored.
     */
    static final float BAR_PITCH = 75f / 1280, BAR_OFFSET = 70f / 1280, BAR_BOTTOM = 16f / 1280,
        BAR_HEIGHT = 48f / 1280, BAR_SELECTED = 1.5f;
    /** {left, top, right, bottom, pitch} of the settled bar on the full game surface; null without cards. */
    static float[] weaponBar(float left, float top, float right, float bottom, float uiScale, int count) {
        float w = right - left;
        if (!(w > 0) || !(bottom - top > 0) || count < 2) return null;
        float s = Float.isFinite(uiScale) ? Math.max(1, Math.min(1.5f, uiScale)) : 1;
        float pitch = BAR_PITCH * w * s, total = (count - 1 + BAR_SELECTED) * pitch;
        float x = left + w * .5f + s * BAR_OFFSET * w - total * .5f, y = bottom - s * BAR_BOTTOM * w;
        return new float[]{x, y - s * BAR_HEIGHT * w * BAR_SELECTED, x + total, y, pitch};
    }
    /** Slots 0-9 present in the bar's bit mask, left to right. */
    static int[] weaponSlots(int mask) {
        int[] slots = new int[Integer.bitCount(mask & 1023)];
        for (int slot = 0, i = 0; slot < 10; ++slot) if ((mask & (1 << slot)) != 0) slots[i++] = slot;
        return slots;
    }
    /** The card a swipe reaches: it starts on the selected card and moves one card per step. */
    static int weaponIndex(int start, float dx, float step, int count) {
        if (count < 1 || !(step > 0) || !Float.isFinite(dx)) return Math.max(0, Math.min(count - 1, start));
        return Math.max(0, Math.min(count - 1, start + Math.round(dx / step)));
    }

    /** Pie sector of a drag direction, 0 at twelve o'clock and clockwise; -1 when shorter than dead. */
    static int sector(float dx, float dy, int count, float dead) {
        if (count < 1 || !Float.isFinite(dx) || !Float.isFinite(dy) || Math.hypot(dx, dy) < dead) return -1;
        double width = Math.PI * 2 / count;
        double angle = Math.atan2(dx, -dy) + width / 2;
        if (angle < 0) angle += Math.PI * 2;
        return (int)Math.floor(angle / width) % count;
    }

    /** Absolute pie hit: CENTER inside the inner disc, -1 outside the pie, else the sector. */
    static final int CENTER = -2;
    static int pieHit(float x, float y, float cx, float cy, float inner, float outer, int count) {
        float dx = x - cx, dy = y - cy;
        double distance = Math.hypot(dx, dy);
        if (!Double.isFinite(distance) || distance > outer) return -1;
        if (distance < inner) return CENTER;
        return sector(dx, dy, count, 0);
    }

    /** Centre angle of a sector in radians, measured like sector(). */
    static double sectorAngle(int index, int count) { return Math.PI * 2 * index / count; }
}
