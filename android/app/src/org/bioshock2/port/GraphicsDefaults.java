package org.bioshock2.port;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** Graphics settings a NEW profile starts with on one weak class of phones: GPU Mali-G51 with ARM driver release r18 or older
 *  (RendererSelection.maliG51R18, GL_RENDERER and GL_VERSION; measured on Huawei POT-LX1, Kirin 710). Written once, when the
 *  profile's ini is made; every other GPU and every profile that already has an ini are left alone. All of them are ordinary
 *  settings: the pages of the port and of the game show them, and what the player changes there stays.
 *  BIOSHOCK_WEAK_DEFAULTS=0 in the profile's perf-flags.env: a new profile as on any other phone. */
final class GraphicsDefaults {
    private static final int RESOLUTION = 50;

    /** The game's own graphics options, section / key / value in Bioshock2SP.ini. Measured one by one: these pay, the other low
     *  settings of the launcher's "Potato graphics" gain nothing on this GPU. UseRippleSystem off also takes away a wrong bright
     *  light that this GPU draws behind glass with it on. */
    private static final String[][] KEYS = {
        {"Engine.RenderConfig", "UseDistortion", "False"},
        {"Engine.RenderConfig", "TextureDetail", "Medium"},
        {"Engine.RenderConfig", "UseRippleSystem", "False"},
    };

    private GraphicsDefaults() {}

    /** After NativeProfile.initialize has made the ini, before anything else reads it. */
    static void newProfile(Context context, File profile, PortPreferences preferences) throws IOException {
        // The menu shows a tenth of it (ShockPlayerController: MouseSensitivity * 0.1): 3.6, the owner's choice for every device.
        NativeProfile.seedKeys(profile, new String[][]{{"ShockGame.ShockUserSettings", "MouseSensitivity", "36.000000"}});
        String[] gpu = RendererSelection.gpu(context);
        if (!RendererSelection.maliG51R18(gpu[0], gpu[1])) return;
        if (switchedOff(profile, "BIOSHOCK_WEAK_DEFAULTS")) {
            android.util.Log.i("BioShock2", "[weak-defaults] " + gpu[0] + ", " + gpu[1] + ": off (BIOSHOCK_WEAK_DEFAULTS=0)");
            return;
        }
        // A choice the player made before the first start wins.
        if (preferences.getInt("renderResolution", 0) == 0) preferences.put("renderResolution", RESOLUTION);
        NativeProfile.seedKeys(profile, KEYS);
        android.util.Log.i("BioShock2", "[weak-defaults] " + gpu[0] + ", " + gpu[1] + ": new profile, game resolution "
            + preferences.getInt("renderResolution", 0) + " %, " + KEYS.length + " graphics keys of the game low");
    }

    /** A switch of Java code: the line <name>=0 in the profile's perf-flags.env. */
    static boolean switchedOff(File profile, String name) {
        File flags = new File(profile, "perf-flags.env");
        if (!flags.isFile()) return false;
        try {
            for (String line : new String(Files.readAllBytes(flags.toPath()), StandardCharsets.UTF_8).split("[\r\n]+"))
                if (line.equals(name + "=0")) return true;
        } catch (IOException unreadable) { /* as if there were none */ }
        return false;
    }
}
