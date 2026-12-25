package org.bioshock2.port;

/** Brings the touch settings of a saved profile to the meaning they have now. Positions the player set stay as they are. */
final class ControlsMigration {
    static final int VERSION = 4;
    private ControlsMigration() {}

    /** False: the profile is up to date. */
    static boolean run(PortPreferences p) {
        int version = p.getInt("controlsVersion", 1);
        if (version >= VERSION) return false;
        // Version 2 (build E): the switch "Look with Fire" became a choice.
        if (version < 2 && !p.getBoolean("touchFireLook", true)) p.put("touchFireCamera", "2");
        // Version 3: holding the health gauge opens "More", so its own button leaves the screen; the setting can bring it back.
        if (version < 3 && p.getBoolean("touchVitals", true)) { p.put("touchMore", "false"); p.put("touchDisplayMore", ""); }
        // Version 4: the reload and plasmid buttons switch by swipes. "touchSwitch" said 0 = one switch button, 1 = none; now 1 shows that
        // old button. It stays only where the player had placed or enabled it himself.
        p.put("touchSwitch", ownSwitch(p) ? "1" : "0");
        p.put("controlsVersion", VERSION);
        return true;
    }

    private static boolean ownSwitch(PortPreferences p) {
        String name = TouchLayout.NAMES[TouchLayout.SWITCH];
        int display = p.getInt("touchDisplay" + name, -1);
        if (TouchLayout.validDisplay(display)) return (display & TouchLayout.ON_SCREEN) != 0;
        if (p.getInt("touchSwitch", 0) == 1) return false; // it was not on the screen
        float x = p.getFloat("touchX" + name, Float.NaN), y = p.getFloat("touchY" + name, Float.NaN);
        int size = p.getInt("touchSize" + name, 0), opacity = p.getInt("touchOpacity" + name, 0);
        return x >= 0 && x <= 1 && y >= 0 && y <= 1 || size >= TouchLayout.MIN_DP && size <= TouchLayout.MAX_DP || opacity >= 10 && opacity <= 100;
    }
}
