package org.bioshock2.port;

/** Visibility policy for context-sensitive gameplay controls. */
final class TouchVisibility {
    static final int USE = 1 << 4, HACK = 1 << 5, VALID = 1 << 9;
    static final int MOVEMENT_ONLY = 1 << 14, TK_HOLDING = 1 << 19;
    static final long HIDE_DELAY_MS = 200;
    private TouchVisibility() {}

    static long keepUseUntil(int flags, long previousUntil, long now) {
        return (flags & (USE | HACK)) != 0 || (flags & VALID) == 0
            ? now + HIDE_DELAY_MS : previousUntil;
    }

    static boolean showUse(int flags, boolean editing, boolean held, long until, long now) {
        return editing || held || (flags & VALID) == 0 || (flags & (USE | HACK)) != 0 || now < until;
    }

    static boolean showShield(int flags, boolean telekinesis) {
        return telekinesis && (flags & (TK_HOLDING | MOVEMENT_ONLY)) == TK_HOLDING;
    }
}
