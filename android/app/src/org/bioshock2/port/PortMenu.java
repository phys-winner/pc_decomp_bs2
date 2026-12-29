package org.bioshock2.port;

import java.util.LinkedHashMap;
import java.util.Map;

/**
 * The settings page inside the game's own pause menu (android/flash/port_settings_bs2.as). The movie sends one text per
 * request; the answer is a list of lines "key TAB value", which bioshock_settings.c hands back to the movie.
 * TABLE is the only list of the settings that this page may read and write. Defaults and effects are those of the
 * Android page (ControlsSettings); tests/test_port_menu.py compares the two and the movie script.
 */
final class PortMenu {
    interface Host {
        /** GameActivity.portSetting: null when the setting has no special case there or the value is refused. */
        String portSetting(String key, String value);
        PortPreferences preferences();
        boolean hdrAvailable();
        /** The same work as after a change on the Android page. */
        void changed();
        void openSettings();
    }

    private static final int SWITCH = 0, WHOLE = 1, NUMBER = 2, RATE = 3;
    private static final class Entry {
        final int type;
        final float low, high, fallback;
        Entry(int type, float low, float high, float fallback) {
            this.type = type; this.low = low; this.high = high; this.fallback = fallback;
        }
        /** The value as it is stored and shown, or null when this setting cannot have it. */
        String normal(String value) {
            float number;
            try { number = Float.parseFloat(value); } catch (NumberFormatException | NullPointerException error) { return null; }
            if (Float.isNaN(number) || number < low || number > high) return null;
            return type == NUMBER || type == RATE ? Float.toString(number) : Integer.toString(Math.round(number));
        }
    }
    static final Map<String, Entry> TABLE = new LinkedHashMap<>();
    private static void add(String key, int type, float low, float high, float fallback) {
        TABLE.put(key, new Entry(type, low, high, fallback));
    }
    private static void onOff(String key, boolean fallback) { add(key, SWITCH, 0, 1, fallback ? 1 : 0); }
    static {
        add("fpsLimit", RATE, 0, 1000, 0);
        add("renderResolution", WHOLE, 50, 100, 75); // NativeProfile.RENDER_DEFAULT
        add("renderScale", WHOLE, 50, 100, 100);
        add("upscaler", WHOLE, 0, 3, 0);
        add("anisotropy", WHOLE, 1, 16, 16);
        add("playerFov", WHOLE, 55, 120, 75);
        add("weaponFov", WHOLE, 40, 100, 60);
        add("helmetMode", WHOLE, 0, 2, 0);
        onOff("hdr", true);
        onOff("hdrOutput", false);
        onOff("pcColors", false);
        onOff("shadowDetail", false);
        add("touchSensitivity", NUMBER, .04f, 3, .22f);
        add("touchGyro", WHOLE, 0, 4, 0);
        add("touchGyroSensitivity", NUMBER, .1f, 5, 1);
        onOff("touchAcceleration", true);
        onOff("steadyLook", false);
        onOff("touchInvertY", false);
        onOff("touchAimAssist", true);
        onOff("padAimAssist", true);
        onOff("padLookAcceleration", false);
        add("touchScale", NUMBER, .65f, 1.6f, 1);
        add("touchOpacity", NUMBER, .2f, 1, .5f);
        onOff("touchEnabled", true);
        onOff("touchLeftHanded", false);
        onOff("touchMore", false);
        add("touchPreset", WHOLE, 0, 2, 0);
        add("touchButtonCount", WHOLE, 0, 2, 0);
        add("touchSwitch", WHOLE, 0, 1, 0);
        add("touchFireCamera", WHOLE, 0, 2, 0);
        onOff("touchUse", true);
        onOff("touchDiary", false);
        onOff("touchPrompts", true);
        onOff("touchVitals", true);
        add("hudOffset", WHOLE, 0, 15, 5);
        add("touchStickVisibility", WHOLE, 0, 2, 1);
        add("touchStickDeadZone", WHOLE, 0, 40, 12);
        onOff("touchStaticStick", false);
        onOff("haptic", true);
        add("hapticStrength", NUMBER, 0, 1, 1);
        for (int slot = 1; slot <= 3; slot++) add("touchButton" + slot, WHOLE, 0, AssignableActions.EN.length - 1, 0);
        add("touchDuckMode", WHOLE, 0, 1, 1); // 0 = hold, 1 = toggle, stored as a number
        add("touchAimMode", WHOLE, 0, 1, 1);
        onOff("physics60", false);
        onOff("fixScrounger", true);
        onOff("videoFill", false);
        onOff("cheats", false);
        onOff("communityEve", true);
        onOff("communityFov", true);
        onOff("communityContainer", true);
    }

    private PortMenu() {}

    /** The answer to one request of the movie; null refuses it. Runs on the thread of the movie, so it never waits. */
    static String answer(Host host, String request) {
        int equals = request == null ? -1 : request.indexOf('=');
        if (equals <= 0) return null;
        String key = request.substring(0, equals), value = request.substring(equals + 1);
        switch (key) {
        case "open": return open(host);
        case "get": {
            if ("language".equals(value)) return line(value, language(host));
            Entry entry = TABLE.get(value);
            return entry == null ? null : line(value, read(host, value, entry));
        }
        case "resetLayout":
            if (host.portSetting(key, "1") == null) return null;
            host.changed();
            return "";
        case "editLayout": return host.portSetting(key, "1") == null ? null : "";
        case "openSettings": host.openSettings(); return "";
        default: {
            Entry entry = TABLE.get(key);
            if (entry == null) return null;
            write(host, key, entry, value);
            return line(key, read(host, key, entry)); // what is stored now, also after a refused value
        }
        }
    }

    private static String line(String key, String value) { return key + '\t' + value + '\n'; }

    private static String language(Host host) {
        return "RUS".equalsIgnoreCase(host.preferences().getString("language", "RUS")) ? "rus" : "int";
    }

    private static String open(Host host) {
        String language = language(host), rates = host.portSetting("fpsChoices", null);
        StringBuilder answer = new StringBuilder(line("language", language));
        answer.append(line("fpsChoices", rates == null || rates.isEmpty() ? "0" : rates.replace(',', '|')));
        answer.append(line("hdrAvailable", host.hdrAvailable() ? "1" : "0"));
        // One line per name: the player's indexOf counts bytes, so a list with Russian text cannot be split there.
        String[] names = "rus".equals(language) ? AssignableActions.RU : AssignableActions.EN;
        StringBuilder numbers = new StringBuilder();
        for (int i = 0; i < names.length; i++) {
            numbers.append(i == 0 ? "" : "|").append(i);
            answer.append(line("actionName" + i, names[i]));
        }
        return answer.append(line("actions", numbers.toString())).toString();
    }

    private static String read(Host host, String key, Entry entry) {
        String value = host.portSetting(key, null);
        if (value == null) {
            PortPreferences prefs = host.preferences();
            if (entry.type == SWITCH) value = prefs.getBoolean(key, entry.fallback != 0) ? "1" : "0";
            else value = Float.toString(prefs.getFloat(key, entry.fallback));
        }
        value = entry.normal(value);
        return value != null ? value : entry.normal(Float.toString(entry.fallback));
    }

    private static void write(Host host, String key, Entry entry, String value) {
        String normal = entry.normal(value);
        if (normal == null) return;
        if (host.portSetting(key, null) != null) { // it has a special case, which also checks the value
            if (host.portSetting(key, normal) == null) return;
        } else host.preferences().put(key, entry.type == SWITCH ? (Object) "1".equals(normal) : normal);
        host.changed();
    }
}
