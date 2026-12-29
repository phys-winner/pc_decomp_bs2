package org.bioshock2.port;

import java.io.File;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Runs PortMenu on real PortPreferences without Android. args: folder, then key=default=hasCase for every setting. */
public final class PortMenuHarness {
    static int changes, opened;
    static void check(boolean good, String text) { if (!good) throw new AssertionError(text); }
    public static void main(String[] args) throws Exception {
        File folder = new File(args[0]);
        new File(folder, "bioshock-port.properties").delete();
        final PortPreferences prefs = new PortPreferences(folder);
        final Map<String, String> defaults = new HashMap<>();
        final Set<String> cases = new HashSet<>();
        for (int i = 1; i < args.length; i++) {
            String[] part = args[i].split("=");
            defaults.put(part[0], part[1]);
            if (part[2].equals("1")) cases.add(part[0]);
        }
        PortMenu.Host host = new PortMenu.Host() {
            @Override public String portSetting(String key, String value) {
                if (key.equals("fpsChoices")) return "0,60.0,90.0,120.0";
                if (key.equals("resetLayout") || key.equals("editLayout")) return "1".equals(value) ? "1" : null;
                if (!cases.contains(key)) return null;
                if (key.equals("fpsLimit") && value != null && !"0.0 60.0 90.0 120.0".contains(value)) return null;
                if (value != null) prefs.put(key, value);
                return prefs.getString(key, defaults.get(key));
            }
            @Override public PortPreferences preferences() { return prefs; }
            @Override public boolean hdrAvailable() { return true; }
            @Override public void changed() { changes++; }
            @Override public void openSettings() { opened++; }
        };
        check(PortMenu.TABLE.keySet().equals(defaults.keySet()), "table " + PortMenu.TABLE.keySet() + " against " + defaults.keySet());
        for (String key : defaults.keySet()) {
            String first = value(PortMenu.answer(host, "get=" + key), key);
            check(Float.parseFloat(first) == Float.parseFloat(defaults.get(key)), key + ": default " + first + ", expected " + defaults.get(key));
        }
        check(changes == 0, "reading must not write");
        check(prefs.helmetMode() == 0, "missing helmet preference defaults to off");
        for (String mode : new String[]{"1", "2", "0"}) {
            check(value(PortMenu.answer(host, "helmetMode=" + mode), "helmetMode").equals(mode), "helmet menu");
            prefs.save();
            check(new PortPreferences(folder).helmetMode() == Integer.parseInt(mode), "persisted helmet mode");
        }
        String[][] writes = {{"hdr", "0"}, {"physics60", "1"}, {"steadyLook", "1"}, {"communityEve", "0"}, {"playerFov", "90"},
            {"touchSensitivity", "0.5"}, {"touchButton2", "9"}, {"touchDuckMode", "0"}, {"anisotropy", "4"}, {"fpsLimit", "90"},
            {"hapticStrength", "0.25"}, {"touchStickDeadZone", "0"}, {"padLookAcceleration", "1"}};
        for (String[] write : writes) {
            int before = changes;
            String now = value(PortMenu.answer(host, write[0] + "=" + write[1]), write[0]);
            check(Float.parseFloat(now) == Float.parseFloat(write[1]) && changes == before + 1, write[0] + " -> " + now);
            check(now.equals(value(PortMenu.answer(host, "get=" + write[0]), write[0])), write[0] + " is not kept");
        }
        // What the rest of the port reads from the same store.
        check(prefs.getBoolean("physics60", false) && !prefs.getBoolean("communityEve", true) && prefs.getBoolean("steadyLook", false) &&
            prefs.getBoolean("padLookAcceleration", false) && prefs.getInt("touchDuckMode", 1) == 0 && prefs.getInt("touchButton2", 0) == 9 &&
            prefs.getInt("playerFov", 0) == 90 && prefs.getFloat("playerFov", 0) == 90 && prefs.getInt("anisotropy", 0) == 4, "stored types");
        int before = changes;
        for (String bad : new String[]{"helmetMode=-1", "helmetMode=3", "playerFov=300", "touchButton1=10", "hdr=2", "steadyLook=-1", "touchScale=NaN", "fpsLimit=61", "touchOpacity="})
            value(PortMenu.answer(host, bad), bad.substring(0, bad.indexOf('=')));
        check(changes == before, "a refused value must not write");
        for (String bad : new String[]{null, "", "=1", "language", "unknown=1", "get=unknown", "renderer=gles"})
            check(PortMenu.answer(host, bad) == null, "accepted: " + bad);
        String open = PortMenu.answer(host, "open=1");
        check(open.startsWith("language\trus\nfpsChoices\t0|60.0|90.0|120.0\nhdrAvailable\t1\nactionName0\tНет\n") &&
            open.endsWith("actions\t0|1|2|3|4|5|6|7|8|9\n"), open);
        check(open.getBytes("UTF-8").length < 2048, "answer too long for bioshock_settings.c");
        check(value(PortMenu.answer(host, "get=language"), "language").equals("rus"), "language");
        prefs.put("language", "int");
        check(PortMenu.answer(host, "open=1").contains("language\tint\n") && PortMenu.answer(host, "open=1").contains("actionName1\tEVE hypo (F9)\n"), "English");
        check("".equals(PortMenu.answer(host, "resetLayout=1")) && changes == before + 1, "reset");
        check("".equals(PortMenu.answer(host, "editLayout=1")) && "".equals(PortMenu.answer(host, "openSettings=1")) && opened == 1, "actions");
        padAim(host, folder);
        System.out.println("port menu table: ok (" + defaults.size() + " settings, " + cases.size() + " with a special case)");
    }
    /** Aim assist for a gamepad: on in a new profile and in one from pte70 that never named it; what the player chose stays. */
    static void padAim(PortMenu.Host host, File folder) throws Exception {
        String old = "#BioShock Android port\ncontrolsversion=3\ntouchmore=false\nrenderer=vulkan\nlanguage=rus\n";
        String[][] profiles = {{"", "1"}, {old, "1"}, {old + "padaimassist=false\n", "0"}, {old + "padaimassist=true\n", "1"},
            {old + "touchaimassist=false\n", "1"}};
        for (String[] profile : profiles) {
            File sub = new File(folder, "pad-aim");
            sub.mkdirs();
            java.nio.file.Files.write(new File(sub, "bioshock-port.properties").toPath(), profile[0].getBytes("UTF-8"));
            final PortPreferences saved = new PortPreferences(sub);
            // The switch in the game's menu goes through GameActivity.portSettingValue, which reads it with the same default as GameControls.
            check(saved.getBoolean("padAimAssist", true) == profile[1].equals("1"), "gamepad aim assist of: " + profile[0]);
            for (String now : new String[]{"0", "1", "0"}) {
                saved.put("padaimassist", "1".equals(now)); saved.save();
                check(new PortPreferences(sub).getBoolean("padAimAssist", true) == now.equals("1"), "gamepad aim assist switched to " + now);
            }
            check(saved.getBoolean("touchAimAssist", true) == !profile[0].contains("touchaimassist"), "the touch switch is another one");
        }
        for (String now : new String[]{"0", "1"}) check(value(PortMenu.answer(host, "padAimAssist=" + now), "padAimAssist").equals(now), "menu: " + now);
    }
    static String value(String answer, String key) {
        check(answer != null && answer.startsWith(key + "\t") && answer.endsWith("\n") && answer.indexOf('\n') == answer.length() - 1, key + ": " + answer);
        return answer.substring(key.length() + 1, answer.length() - 1);
    }
}
