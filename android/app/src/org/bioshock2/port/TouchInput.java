package org.bioshock2.port;

import android.os.Handler;
import android.os.Looper;

/** Pointer ownership and sampling, independent of Android and the render rate. */
final class TouchInput {
    static final int FIRE = 1, ALT = 2, JUMP = 4, DUCK = 8, USE = 16;
    static final int PREVIOUS = 32, NEXT = 64, PAUSE = 128, SCORES = 256, MAP = 512;
    static final int BOARD = 1024, HORN = 2048, BEST = 1 << 21;
    static final int WEAPON1 = 1 << 13, HERO = 1 << 23, FEIGN = 1 << 24, COMMAND = 1 << 12;
    /** Left Alt (TKShield) is a keyboard hold, independent of right-click plasmid fire (ALT). */
    static final int TK_SHIELD = 1 << 26, PICKER = 1 << 27;
    /** BioShock's native key map; legacy bit names above keep the JNI mask stable. */
    static final int RELOAD = HERO, HEAL = FEIGN, HACK = 1 << 25, RESCUE = HORN,
        HELP = COMMAND, LOG = 1 << 20, MELEE = 1 << 22, AMMO_UP = BOARD, AMMO_DOWN = 1 << 19;
    static final int EVE = 1 << 28, FOV = 1 << 29, CONTAINER2 = 1 << 30,
        CONTAINER3 = 1 << 31, CONTAINER1 = 1 << 18;
    /* F8/F9, Q/L/M, F1..F6, B/T/Z/Ctrl, R/F/V, H, Shift; two reserved bits each side. */

    /** What a contact does: drive the stick, turn the camera, or only hold its action. */
    static final int MOVEMENT = 1, LOOK = 2, BUTTON = 3, PASSIVE = 4;
    static final int LOOK_BUTTONS = FIRE | ALT | JUMP | DUCK;
    /**
     * Look acceleration: a drag slower than ACCEL_SLOW dp/ms turns linearly; the
     * gain then rises evenly to ACCEL_MAX at ACCEL_FAST, so a quick swipe across
     * half the screen turns around while slow aiming keeps its precision.
     */
    static final float ACCEL_SLOW = .5f, ACCEL_FAST = 2.5f, ACCEL_MAX = 2.5f;
    /** Speed smoothing time constant; touch samples arrive every 4-8 ms. */
    static final float ACCEL_SMOOTH_MS = 30;
    interface Sink {
        void submit(float moveX, float moveY, float lookX, float lookY, int held);
        default void gyroLook(float moveX,float moveY,float lookX,float lookY,int held) {
            submit(moveX,moveY,lookX,lookY,held);
        }
        /** Neutral auxiliary stick for BioShock; weapon selection uses the original UI. */
        boolean stick(float x, float y);
        void reset();
    }
    private final Sink sink;
    private final Handler releaseHandler = new Handler(Looper.getMainLooper());
    private final int[] ids = new int[10], actions = new int[10], roles = new int[10];
    private final float[] x = new float[10], y = new float[10], speed = new float[10], untimed = new float[10];
    private final long[] times = new long[10];
    private final boolean[] looks = new boolean[10];
    private int movement = -1;
    private int latched, pendingPulses, generation;
    // Both actions use R. A normal reload must be able to interrupt a timed ADAM search.
    private final Runnable endSearch = () -> {
        if (latched(RELOAD)) toggle(RELOAD);
    };
    private float anchorX, anchorY, moveX, moveY, stickX, stickY;
    private float radius = 60, gain = 2.2f, altGain = 1, density = 1;
    private float movementRadius = 60, deadZone = .12f, fixedX, fixedY;
    private boolean fixedStick, fixedLookZone;
    private long lastWeaponStep;
    private boolean steppedWeapon;
    private boolean invertY, acceleration = true;
    /** FIRE and ALT bits whose dragged button also turns the camera. */
    private int fireLook = FIRE | ALT;

    TouchInput(Sink sink) { this.sink = sink; clear(); }

    void configure(float radiusPixels, float countsPerPixel, float alternativeGain, boolean invert) {
        radius = Math.max(1, finite(radiusPixels, 60));
        movementRadius = radius;
        gain = Math.max(0.001f, finite(countsPerPixel, 2.2f));
        altGain = Math.max(0.1f, Math.min(3, finite(alternativeGain, 1)));
        invertY = invert;
    }
    void density(float value) { density = Math.max(.5f, Math.min(8, finite(value, 1))); }
    void acceleration(boolean enabled) { acceleration = enabled; }
    static final int CAMERA_BOTH = 0, CAMERA_WEAPON = 1, CAMERA_NONE = 2;
    /** Which fire buttons turn the camera while dragged. The others hold their action and contribute no look, including the UP sample. */
    void fireCamera(int mode) { fireLook = mode == CAMERA_NONE ? 0 : mode == CAMERA_WEAPON ? FIRE : FIRE | ALT; }
    /** A contact that only fires and must not look. */
    private boolean still(int action) {
        int fire = action & (FIRE | ALT);
        return fire != 0 && action == fire && (fire & fireLook) == 0;
    }
    boolean allowWeaponStep(long nanos) {
        if (steppedWeapon && nanos - lastWeaponStep < 150_000_000L) return false;
        lastWeaponStep = nanos;
        steppedWeapon = true;
        return true;
    }
    void deadZone(int percent) { deadZone = Math.max(0, Math.min(40, percent)) / 100f; }
    void movementStick(boolean fixed, float centerX, float centerY, float fixedRadius, boolean allowLookZone) {
        fixedStick = fixed;
        fixedX = centerX;
        fixedY = centerY;
        fixedLookZone = allowLookZone;
        movementRadius = fixed ? Math.max(1, fixedRadius) : radius;
    }

    private void sampleMovement(float px, float py) {
        float nx = (px - anchorX) / movementRadius, ny = (anchorY - py) / movementRadius;
        float length = (float)Math.hypot(nx, ny);
        float factor = length <= deadZone ? 0 : Math.min(1, (length - deadZone) / (1 - deadZone)) / length;
        moveX = factor == 0 ? 0 : nx * factor;
        moveY = factor == 0 ? 0 : ny * factor;
    }

    private static float finite(float value, float fallback) {
        return Float.isNaN(value) || Float.isInfinite(value) ? fallback : value;
    }
    /** Camera gain at a smoothed finger speed in dp/ms (1 when slow). */
    static float accelerationGain(float dpPerMs) {
        float t = (dpPerMs - ACCEL_SLOW) / (ACCEL_FAST - ACCEL_SLOW);
        return 1 + (ACCEL_MAX - 1) * (Float.isFinite(t) ? Math.max(0, Math.min(1, t)) : 0);
    }

    private int find(int id) {
        for (int i = 0; i < ids.length; ++i) if (ids[i] == id) return i;
        return -1;
    }

    /** Legacy form: a contact outside buttons drives the stick in its zone, else looks. */
    boolean down(int id, float px, float py, int action, boolean movementZone) {
        return down(id, px, py, action, action != 0 ? BUTTON : movementZone ? MOVEMENT : LOOK, -1);
    }

    /** time: MotionEvent time in ms for look acceleration, -1 when unknown. */
    boolean down(int id, float px, float py, int action, int role, long time) {
        if (id < 0 || find(id) >= 0 || !valid(px, py)) return false;
        int slot = find(-1);
        if (slot < 0) return false;
        if (fixedStick && (role == MOVEMENT || (role == LOOK && fixedLookZone))) {
            boolean near = Math.hypot(px - fixedX, py - fixedY) <= movementRadius * 1.5f;
            role = near ? MOVEMENT : action == 0 ? LOOK : BUTTON;
        }
        // The stick holds one finger. A second one there looks, except lone Fire with view-drag off:
        // that contact keeps FIRE and must not become a look drag (its UP sample included).
        if (role == MOVEMENT && movement >= 0)
            role = still(action) ? BUTTON : LOOK;
        ids[slot] = id; actions[slot] = action; roles[slot] = role; x[slot] = px; y[slot] = py;
        if (action == RELOAD) latched &= ~RELOAD; // hand the key over to this contact without a key-up
        times[slot] = time; speed[slot] = untimed[slot] = 0;
        if (role == MOVEMENT) {
            movement = slot;
            anchorX = fixedStick ? fixedX : px;
            anchorY = fixedStick ? fixedY : py;
            sampleMovement(px, py);
        }
        // Each aiming contact owns its delta, so a held trigger never blocks the other thumb.
        looks[slot] = !still(action) && (role == LOOK ||
            (role == BUTTON && action != 0 && (action & ~LOOK_BUTTONS) == 0));
        send(0, 0);
        return true;
    }

    void move(int id, float px, float py) { move(id, px, py, -1); }

    /** Call for every historical sample, then the current sample. */
    void move(int id, float px, float py, long time) {
        int slot = find(id);
        if (slot < 0 || !valid(px, py)) return;
        float dx = 0, dy = 0;
        if (slot == movement) sampleMovement(px, py);
        if (looks[slot]) {
            float multiplier = ((held() & ALT) != 0 ? altGain : 1) * lookGain(slot, px - x[slot], py - y[slot], time);
            dx = (px - x[slot]) * gain * multiplier;
            dy = (py - y[slot]) * gain * multiplier * (invertY ? -1 : 1);
        }
        x[slot] = px; y[slot] = py;
        send(dx, dy);
    }

    /** Acceleration from the smoothed finger speed; untimed samples stay linear. */
    private float lookGain(int slot, float dx, float dy, long time) {
        if (!acceleration || time < 0) return 1;
        if (times[slot] < 0 || time < times[slot]) { times[slot] = time; untimed[slot] = speed[slot] = 0; return 1; }
        // Samples sharing a millisecond are timed together with the next one.
        untimed[slot] += (float)Math.hypot(dx, dy) / density;
        long dt = time - times[slot];
        if (dt > 0) {
            speed[slot] += (untimed[slot] / dt - speed[slot]) * (float)(1 - Math.exp(-dt / ACCEL_SMOOTH_MS));
            times[slot] = time; untimed[slot] = 0;
        }
        return accelerationGain(speed[slot]);
    }

    void relativeLook(float dx, float dy) {
        if (!valid(dx, dy)) return;
        float multiplier = (held() & ALT) != 0 ? altGain : 1;
        sink.gyroLook(moveX,moveY,dx * multiplier,dy * multiplier * (invertY ? -1 : 1),held());
    }

    void up(int id, float px, float py) { up(id, px, py, -1); }

    void up(int id, float px, float py, long time) {
        int slot = find(id);
        if (slot < 0) return;
        move(id, px, py, time);
        boolean picker = (actions[slot] & PICKER) != 0;
        ids[slot] = -1; actions[slot] = roles[slot] = 0;
        if (movement == slot) { movement = -1; moveX = moveY = 0; }
        looks[slot] = false;
        if (picker && (held() & PICKER) == 0) stickX = stickY = 0;
        send(0, 0);
    }

    /** Change what an owned contact holds, e.g. the weapon button entering the picker. */
    boolean hold(int id, int action) {
        int slot = find(id);
        if (slot < 0) return false;
        if (actions[slot] == action) return true;
        boolean picker = (actions[slot] & PICKER) != 0;
        actions[slot] = action;
        if (picker && (held() & PICKER) == 0) stickX = stickY = 0;
        send(0, 0);
        return true;
    }

    /** Picker direction while some contact holds PICKER; neutral otherwise. */
    boolean stick(float sx, float sy) {
        if (!valid(sx, sy) || (held() & PICKER) == 0) sx = sy = 0;
        float length = (float)Math.hypot(sx, sy);
        if (length > 1) { sx /= length; sy /= length; }
        if (sx == stickX && sy == stickY) return true;
        stickX = sx; stickY = sy;
        return sink.stick(sx, sy);
    }

    void pulse(int action) {
        if (action == RELOAD) endSearch.run();
        int base = held();
        if ((base & action) != 0) return;
        sink.submit(moveX, moveY, 0, 0, base | action);
        send(0, 0);
    }

    void pulseDelayed(int action, long delayMs) {
        if (action == RELOAD) endSearch.run();
        int base = held();
        if ((base & action) != 0) return;
        pendingPulses |= action;
        sink.submit(moveX, moveY, 0, 0, held());
        final int pulseGeneration = generation;
        releaseHandler.postDelayed(new Runnable() {
            @Override public void run() {
                if (pulseGeneration != generation) return;
                pendingPulses &= ~action;
                send(0, 0);
            }
        }, delayMs);
    }

    /** Start the full DaddySense hold after the radial selection. Re-selecting
     * renews the deadline without issuing another reload or lifting R. */
    void startAdamSearch() {
        releaseHandler.removeCallbacks(endSearch);
        if (!latched(RELOAD)) {
            latched |= RELOAD;
            send(0, 0);
        }
        // A stale native context can synchronously cancel the submission.
        if (latched(RELOAD)) releaseHandler.postDelayed(endSearch, 2000);
    }

    void toggle(int action) { latched ^= action; send(0, 0); }
    boolean latched(int action) { return (latched & action) != 0; }

    int held() {
        int mask = latched | pendingPulses;
        for (int i = 0; i < ids.length; ++i) if (ids[i] >= 0) mask |= actions[i];
        return mask;
    }
    boolean owns(int id) { return find(id) >= 0; }
    /** The shield button disappears on a plasmid switch. Keep all other contacts and their roles. */
    void releaseShield() {
        if ((held() & TK_SHIELD) == 0) return;
        for (int i = 0; i < actions.length; ++i) actions[i] &= ~TK_SHIELD;
        latched &= ~TK_SHIELD;
        send(0, 0);
    }
    int action(int id) { int slot = find(id); return slot < 0 ? 0 : actions[slot]; }
    float anchorX() { return anchorX; }
    float anchorY() { return anchorY; }
    float moveX() { return moveX; }
    float moveY() { return moveY; }
    float stickX() { return stickX; }
    float stickY() { return stickY; }
    boolean moving() { return movement >= 0; }
    boolean looking() {
        for (boolean value : looks) if (value) return true;
        return false;
    }
    boolean hasContacts() {
        for (int id : ids) if (id >= 0) return true;
        return false;
    }
    private void send(float dx, float dy) { sink.submit(moveX, moveY, dx, dy, held()); }
    private static boolean valid(float x, float y) {
        return !Float.isNaN(x) && !Float.isNaN(y) && !Float.isInfinite(x) && !Float.isInfinite(y);
    }
    private void clear() {
        for (int i = 0; i < ids.length; ++i) { ids[i] = -1; actions[i] = roles[i] = 0; looks[i] = false; }
        movement = -1; moveX = moveY = stickX = stickY = 0; latched = pendingPulses = 0;
    }
    void cancel() { releaseHandler.removeCallbacks(endSearch); clear(); ++generation; sink.reset(); }
}
