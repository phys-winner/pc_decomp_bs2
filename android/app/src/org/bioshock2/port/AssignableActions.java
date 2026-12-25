package org.bioshock2.port;

/** Stable preference indices; masks belong to the BS2 touch protocol, not layout ids. */
final class AssignableActions {
    private AssignableActions() {}
    static final int[] MASKS = {0, TouchInput.EVE, TouchInput.FOV, TouchInput.CONTAINER1,
        TouchInput.CONTAINER2, TouchInput.CONTAINER3, TouchInput.HEAL, TouchInput.HACK,
        TouchInput.LOG, TouchInput.DUCK};
    static final String[] EN = {"None", "EVE hypo (F9)", "FOV: one-shot 105° (F10)", "Container item 1 (F6)",
        "Container item 2 (F7)", "Container item 3 (F8)", "Heal (Ctrl)", "Hack (B)", "Aim (T)", "Crouch (C)"};
    static final String[] RU = {"Нет", "EVE-гипо (F9)", "Обзор: разово 105° (F10)", "Предмет контейнера 1 (F6)",
        "Предмет контейнера 2 (F7)", "Предмет контейнера 3 (F8)", "Лечение (Ctrl)", "Взлом (B)", "Прицел (T)", "Присесть (C)"};
    static int index(PortPreferences prefs, int slot) {
        return Math.max(0, Math.min(MASKS.length - 1, prefs == null ? 0 : prefs.getInt("touchButton" + slot, 0)));
    }
    static final int KEY_EVE = 1, KEY_FOV = 2, KEY_CONTAINER = 4;
    /** Community key bindings to write into User.ini: switched on in the settings, or needed by an assigned touch button. */
    static int communityKeys(PortPreferences prefs) {
        int keys = (prefs.getBoolean("communityEve", true) ? KEY_EVE : 0) | (prefs.getBoolean("communityFov", true) ? KEY_FOV : 0) |
            (prefs.getBoolean("communityContainer", true) ? KEY_CONTAINER : 0);
        if (prefs.getInt("touchDisplayeve", 1) != 0) keys |= KEY_EVE; // the EVE button under the health bar
        for (int slot = 1; slot <= 3; slot++) {
            int mask = MASKS[index(prefs, slot)];
            if (mask == TouchInput.EVE) keys |= KEY_EVE;
            else if (mask == TouchInput.FOV) keys |= KEY_FOV;
            else if (mask == TouchInput.CONTAINER1 || mask == TouchInput.CONTAINER2 || mask == TouchInput.CONTAINER3) keys |= KEY_CONTAINER;
        }
        return keys;
    }
    static boolean pulse(int mask) {
        return mask == TouchInput.EVE || mask == TouchInput.FOV || mask == TouchInput.CONTAINER1 ||
            mask == TouchInput.CONTAINER2 || mask == TouchInput.CONTAINER3;
    }
    /** Existing library has no bits 28..31 mapping. Java uses nativeKey for those four keys. */
    static int extraVk(int mask) {
        if (mask == TouchInput.EVE) return 0x78;
        if (mask == TouchInput.FOV) return 0x79;
        if (mask == TouchInput.CONTAINER2) return 0x76;
        if (mask == TouchInput.CONTAINER3) return 0x77;
        return 0;
    }
    static String glyph(int mask) {
        if (mask == TouchInput.EVE) return "F9";
        if (mask == TouchInput.FOV) return "F10";
        if (mask == TouchInput.CONTAINER1) return "F6";
        if (mask == TouchInput.CONTAINER2) return "F7";
        if (mask == TouchInput.CONTAINER3) return "F8";
        return "";
    }
}
