package org.bioshock2.port;

import android.content.Context;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.HashMap;
import java.util.Map;
import java.util.List;
import org.bioshock2.port.launcher.Launch;
import org.bioshock2.port.launcher.MovieVoicePack;
import org.bioshock2.port.launcher.PortHooks;

public final class LauncherHooks implements PortHooks {
    private final MovieVoicePack movieVoices = new MovieVoicePack();

    @Override public void addLauncherActions(android.app.Activity activity, android.widget.LinearLayout parent) {
        movieVoices.add(activity, parent);
    }

    @Override public boolean showLauncherActions(Context context, String distribution) {
        File game = Launch.folder(context, distribution, "game");
        if (game == null) return false;
        try {
            // Remember the contents even if the player currently uses a different language.
            boolean installed = MovieVoices.installed(new File(context.getFilesDir(), "launcher"), game,
                profile(context, game), null);
            return !installed && "rus".equals(voiceLanguage(context));
        } catch (IOException e) {
            android.util.Log.w("BioShock2", "Cannot check movie audio", e);
            return false;
        }
    }

    @Override public boolean optionResult(android.app.Activity activity, int request, int result, android.content.Intent data) {
        return movieVoices.result(activity, request, result, data);
    }

    static String textLanguage(Context context) {
        String value = Launch.option(context, "game_language");
        return value != null && value.matches("int|deu|fra|esp|ita|rus") ? value : "rus";
    }

    static String voiceLanguage(Context context) {
        String value = Launch.option(context, "voice_language");
        return MovieVoices.language(value, textLanguage(context));
    }

    static void configurePanvk(Context context, String mode) throws android.system.ErrnoException {
        if (!"vulkan-panvk".equals(mode)) return;
        // Fixed since playtest F (the launcher has no switches for them any more; a value saved by an older build is not
        // read): the values that work on every GPU. Linear window buffers: some gralloc implementations cannot display
        // PanVK's compressed ones. The option mask 0: its paths were made for one GPU of the BioShock 1 port.
        // A test can still set BIOSHOCK_PANVK_OPTS.
        android.system.Os.setenv("MESA_GRALLOC_LINEAR", "1", true);
        android.system.Os.setenv("PORT_PANVK_OPTS", "0x0", true);
    }

    static void configureVulkan(Context context, String mode) throws android.system.ErrnoException {
        if (!mode.startsWith("vulkan")) return;
        android.system.Os.setenv("BIOSHOCK_R10_NATIVE_R32F", "1", true);
        android.system.Os.setenv("BIOSHOCK_R10_PIPE_REUSE", "1", true);
    }

    /** The renderer decodes DXT textures itself where the driver has no BC formats (Mali). */
    @Override public boolean decodesOriginalTextures(String mode) { return true; }

    @Override public String optionProblem(Context context, String key, String value) {
        if (!"game_language".equals(key) && !"voice_language".equals(key)) return null;
        String code = "same".equals(value) ? textLanguage(context) : value;
        // The player must be able to choose Russian before connecting a movie-only ZIP.
        if ("voice_language".equals(key) && "rus".equals(code)) return null;
        File game = Launch.folder(context, "bioshock2", "game");
        if (game == null) game = savedFolder(context);
        if ("rus".equals(code)) { // Part of the game data (OverlayPreparer.russianData); without it the game starts in English.
            if (hasFile(game, "overlays/combined/manifest.json")) return null;
            return "ru".equals(Launch.language(context)) ? "Нет русских файлов (overlays/combined) в данных игры"
                : "No Russian files (overlays/combined) in the game data";
        }
        if (!hasFile(game, "SP/Content/Localized" + code + ".lbf"))
            return "ru".equals(Launch.language(context)) ? "Нет файлов языка в папке игры" : "Language files missing from game folder";
        if ("voice_language".equals(key) && !"int".equals(code) &&
                !hasFile(game, "SP/Content/Sounds_Windows/" + code + "_Bio2_DX_01-PRE_SPC_Stream.fsb"))
            return "ru".equals(Launch.language(context)) ? "Нет файлов озвучки" : "Voice files missing";
        return null;
    }

    /** In the game folder, or in the stored ZIP the game is played from. */
    private static boolean hasFile(File game, String path) {
        if (new File(game, path).isFile()) return true;
        GameArchive archive = GameArchive.of(game);
        return archive != null && archive.stored(path) != null;
    }

    @Override public List<String> missing(Context context, String distribution, String part, File folder) {
        return java.util.Collections.emptyList();
    }
    private static File savedFolder(Context context) {
        String folder = context.getSharedPreferences("bioshock2_paths", Context.MODE_PRIVATE)
            .getString("gameFolder", "/sdcard/BioShock2/game");
        File selected = new File(folder);
        if (selected.equals(new File(context.getFilesDir(), "launcher/mount-bioshock2-game")))
            return new File("/sdcard/BioShock2/game");
        return selected;
    }

    private static File profile(Context context) {
        return new File(savedFolder(context), "userdata");
    }

    /** The profile lies in the game folder. A game played from a stored ZIP has no folder of its own: it goes on with the
     *  profile of the last folder (default /sdcard/BioShock2/game); its saves stay when the ZIP is moved or deleted. */
    static File profile(Context context, File game) {
        File sidecar = new File(context.getFilesDir(), "launcher/mount-bioshock2-game");
        return game == null || sidecar.equals(game) ? profile(context) : new File(game, "userdata");
    }

    /** Resolve current renderer IDs and migrate saved IDs to the corresponding Vulkan driver. */
    static String rendererMode(String mode) {
        return RendererSelection.mode(mode);
    }

    @Override public String renderer(Context context) {
        try {
            PortPreferences preferences = new PortPreferences(profile(context, Launch.folder(context, "bioshock2", "game")));
            String mode = rendererMode(preferences.getString("renderer", null));
            if (mode == null) {
                // Preserve choices saved by launcher versions before profile mirroring.
                File choices = new File(context.getFilesDir(), "launcher/choices.properties");
                if (choices.isFile()) {
                    java.util.Properties saved = new java.util.Properties();
                    try (InputStream input = new FileInputStream(choices)) { saved.load(input); }
                    mode = rendererMode(saved.getProperty("renderer.bioshock2"));
                }
            }
            if (mode == null || "auto".equals(mode)) {
                mode = RendererSelection.resolve(context, null, null);
                preferences.put("renderer", mode);
                preferences.save();
            }
            return mode;
        } catch (IOException error) {
            return null;
        }
    }

    @Override public void setRenderer(Context context, String mode) {
        try {
            PortPreferences preferences = new PortPreferences(profile(context, Launch.folder(context, "bioshock2", "game")));
            preferences.put("renderer", mode);
            preferences.save();
        } catch (IOException error) {
            android.util.Log.w("BioShock2", "launcher renderer setting: " + error);
        }
    }

    @Override public String rendererWarning(Context context, String mode, String gpu, String driver) {
        boolean gles = "gles".equals(mode) && ((gpu.equals("Mali-G51") && driver.contains("r18p0")) ||
            (gpu.equals("Mali-T830") && driver.contains("r28p0")) ||
            (gpu.startsWith("Mali-G76") && driver.contains("r26p0")));
        if (!gles) return null;
        return "ru".equals(Launch.language(context))
            ? "Этот драйвер может показывать чёрный кадр. Выберите системный Vulkan."
            : "This driver can show a black frame. Select system Vulkan.";
    }

    private static void copyIfAbsent(File source, File target) throws IOException {
        if (source.getName().equals("bioshock.log") || source.getName().startsWith("bioshock.log.")) return;
        if (!source.exists()) return;
        if (source.isDirectory()) {
            if (target.exists() && !target.isDirectory()) return;
            if (!target.isDirectory() && !target.mkdirs()) throw new IOException("cannot create " + target);
            File[] children = source.listFiles();
            if (children == null) throw new IOException("cannot list " + source);
            for (File child : children) copyIfAbsent(child, new File(target, child.getName()));
            return;
        }
        if (target.exists()) return;
        File parent = target.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot create " + parent);
        try (InputStream input = new FileInputStream(source); OutputStream output = new FileOutputStream(target)) {
            byte[] buffer = new byte[65536];
            for (int count; (count = input.read(buffer)) != -1;) output.write(buffer, 0, count);
            ((FileOutputStream) output).getFD().sync();
        }
    }

    private static void ensureLayout(Context context) {
        ensureLayout(context, null);
    }

    static void ensureLayout(Context context, File selected) {
        File previous = profile(context);
        File profile = selected != null ? profile(context, selected) : previous;
        File game = profile.getParentFile();
        for (File directory : new File[]{game, profile}) {
            if (!directory.isDirectory() && !directory.mkdirs())
                android.util.Log.w("BioShock2", "cannot create " + directory);
        }
        try {
            File external = context.getExternalFilesDir(null);
            File previousGame = previous.getParentFile();
            copyIfAbsent(previous, profile);
            copyIfAbsent(new File(external, "userdata"), profile);
            copyIfAbsent(new File(external, "bioshock-port.properties"), new File(profile, "bioshock-port.properties"));
            android.util.Log.i("BioShock2", "profile: " + profile.getAbsolutePath());
        } catch (IOException error) {
            android.util.Log.w("BioShock2", "userdata migration: " + error);
        }
    }

    @Override public void migrate(Context context) {
        ensureLayout(context);
        if (Launch.savedOption(context, "game_language") == null) {
            String old = Launch.savedOption(context, "overlay_language");
            if (old != null) {
                Map<String, String> choices = new HashMap<>();
                choices.put("option.game_language", "en".equals(old) ? "int" : "rus");
                Launch.adopt(context, choices);
            }
        }
    }

    /** "Crash monitoring" on (port.json crash_monitoring): the game starts under GameWatchActivity, a separate
     *  process that saves a report and offers to copy it when the game process dies (Frostpunk's watcher). */
    @Override public void prepare(Context context, String distribution, android.content.Intent intent) {
        if ("0".equals(Launch.option(context, "crash_monitoring"))) return;
        intent.setClassName(context.getPackageName(), "org.bioshock2.port.GameWatchActivity");
        intent.putExtra("crash.language", Launch.language(context));   // CrashReport.EXTRA_LANGUAGE
    }
}
