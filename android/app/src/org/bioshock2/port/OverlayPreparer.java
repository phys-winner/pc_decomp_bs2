package org.bioshock2.port;

import android.content.res.AssetManager;
import android.os.StatFs;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Copies the APK content overlay into <game>/overlays/<tree> before native start.
 *  Stamp <tree>/.port-overlay-stamp is the manifest sha256, written only after success.
 *  A game played from a stored ZIP (GameArchive): the big files that the archive has as well stay there. */
final class OverlayPreparer {
    private static final long FREE_MARGIN = 50L * 1024L * 1024L;
    private static final String MANIFEST = "overlays/manifest.json";
    private static final String MANIFEST_SHA = "overlays/manifest.sha256";
    private static final String SOUNDS = "SP/Content/Sounds_Windows";
    private static final String RUSSIAN_MANIFEST_SHA = "7c8882747b20943e573d3ed60b6221572a22b75687e8c074f656b273b58b5124";
    /** Smaller files are always unpacked: Java reads some of them, and the game must see SoundMixStates.ini as part of
     *  the overlay (files.c overlay_hidden). */
    private static final long ARCHIVE_MIN = 1L << 20;

    interface Progress { void percent(int value); }

    static final class Result {
        final String action;
        final int files;
        final long bytes;
        final long milliseconds;
        /** Overlay files that stay in the archive, by their path in the overlay; empty for a game folder. */
        final Map<String, GameArchive.Item> archived;

        Result(String action, int files, long bytes, long milliseconds, Map<String, GameArchive.Item> archived) {
            this.archived = archived;
            this.action = action;
            this.files = files;
            this.bytes = bytes;
            this.milliseconds = milliseconds;
        }
    }

    /** The Russian files of the owner's game data: links to files of an unpacked pack, or entries of the game ZIP. */
    static final class RussianData {
        final Map<String, File> files = new TreeMap<>();
        final Map<String, GameArchive.Item> archived = new TreeMap<>();
    }

    private OverlayPreparer() { }

    /** The Russian pack is no part of the APK: it lies in the game data as "overlays/combined". In a game folder these are files. Of a ZIP
     * the game is played from, the stored entries stay in the archive, and game is the folder where the launcher has unpacked the compressed
     * ones: each file is taken from the archive, else from that folder. null: the pack is not complete, or not the one this port knows.
     * Nothing is written into the game folder. */
    static RussianData russianData(android.content.Context context, File game, GameArchive archive) {
        return russianData(context.getFilesDir(), game, archive, RUSSIAN_MANIFEST_SHA);
    }

    static RussianData russianData(File privateFolder, File game, GameArchive archive, String pack) {
        // The second try only finds something else when a file lies in both places and the archive's is damaged.
        Set<String> tried = new TreeSet<>();
        for (int attempt = 0; attempt < (archive == null ? 1 : 2); ++attempt) {
            try { return checkedRussian(privateFolder, new File(game, "overlays/combined"), archive, attempt == 0, pack, tried); }
            catch (IOException error) { android.util.Log.w("BioShock2", "[port-overlay] Russian files not used: " + error); }
        }
        android.util.Log.w("BioShock2", "[port-overlay] no Russian files in the game data");
        return null;
    }

    /** One file of the pack into result, from the first place that has it with its size (size < 0: any). */
    private static boolean findRussian(RussianData result, File root, GameArchive archive, boolean archiveFirst, String relative, long size)
            throws IOException {
        GameArchive.Item item = archive == null ? null : archive.stored("overlays/combined/" + relative);
        if (item != null && size >= 0 && item.size != size) item = null;
        File file = destination(root, relative);
        boolean unpacked = file.isFile() && (size < 0 || file.length() == size);
        if (item != null && (archiveFirst || !unpacked)) result.archived.put(relative, item);
        else if (unpacked) result.files.put(relative, file);
        else return false;
        return true;
    }

    /** Sizes at every start, SHA-256 of all 490 MB once: the stamp names for every file where it was read (CRC-32 of the ZIP entry, or path
     * and time of the file), so a file that comes from another place is read again. */
    private static RussianData checkedRussian(File privateFolder, File root, GameArchive archive, boolean archiveFirst, String pack,
            Set<String> tried) throws IOException {
        long started = System.nanoTime();
        RussianData result = new RussianData(), index = new RussianData();
        if (!findRussian(index, root, archive, archiveFirst, "manifest.json", -1)) throw new IOException("no manifest");
        byte[] manifest = index.archived.isEmpty() ? java.nio.file.Files.readAllBytes(index.files.get("manifest.json").toPath())
            : GameArchive.read(index.archived.get("manifest.json"));
        if (!pack.equals(sha256(manifest))) throw new IOException("another pack than this port knows");
        Map<String, String> sums = new TreeMap<>();
        StringBuilder identity = new StringBuilder(pack);
        try {
            JSONObject files = new JSONObject(new String(manifest, StandardCharsets.UTF_8)).getJSONObject("files");
            for (java.util.Iterator<String> paths = files.keys(); paths.hasNext(); ) {
                String relative = paths.next();
                JSONObject spec = files.getJSONObject(relative);
                sums.put(relative, spec.getString("sha256"));
                if (!findRussian(result, root, archive, archiveFirst, relative, spec.getLong("size")))
                    throw new IOException("missing: " + relative);
            }
        } catch (JSONException error) { throw new IOException("damaged manifest", error); }
        for (Map.Entry<String, GameArchive.Item> file : result.archived.entrySet())
            identity.append("\narchive ").append(file.getKey()).append(' ').append(file.getValue().crc);
        for (Map.Entry<String, File> file : result.files.entrySet())
            identity.append("\nfile ").append(file.getValue()).append(' ').append(file.getValue().lastModified());
        String expected = sha256(identity.toString().getBytes(StandardCharsets.UTF_8));
        if (!tried.add(expected)) throw new IOException("no other files");
        File stamp = new File(privateFolder, "russian-data.stamp");
        boolean known = expected.equals(readStamp(stamp));
        if (!known) {
            for (Map.Entry<String, String> sum : sums.entrySet()) {
                GameArchive.Item item = result.archived.get(sum.getKey());
                String actual = item != null ? GameArchive.sha256(item) : sha256(result.files.get(sum.getKey()));
                if (!sum.getValue().equals(actual)) throw new IOException("damaged: " + sum.getKey());
            }
            writeStamp(stamp, expected);
        }
        android.util.Log.i("BioShock2", "[port-overlay] Russian files: " + result.archived.size() + " in the archive, "
            + result.files.size() + " unpacked" + (known ? ", checked before" : ", checked now") + ", ms=" + (System.nanoTime() - started) / 1_000_000L);
        return result;
    }

    /** A private, disposable view: links reuse prepared assets; no speech bank is copied.
     * Language.ini selects BS2's native text locale. Russian deliberately uses int.
     * Map each existing dialogue bank name (including locale prefixes) to the chosen voice.
     * Missing translated DLC banks fall back to their original English bank.
     * What lies in an archive (null for a game folder) cannot be linked: it gets an alias in a copy of the archive's
     * index, and the native file layer reads that copy (PORT_MOUNT_GAME). */
    static File languageView(android.content.Context context, File game, String text, String voice,
            boolean nativeMenu, GameArchive archive, Map<String, GameArchive.Item> archived, RussianData russian) throws IOException {
        File view = new File(context.getFilesDir(), "language-view");
        deleteTree(view);
        if (!view.mkdirs()) throw new IOException("Cannot create language view");
        File base = new File(game, "overlays/fixes");
        linkOverlay(base, base, view, "rus".equals(text), "rus".equals(voice));
        for (Map.Entry<String, GameArchive.Item> file : archived.entrySet())
            if (shown(file.getKey(), "rus".equals(text), "rus".equals(voice))) archive.alias(file.getKey(), file.getValue());
        if (russian != null) {
            // The pack also holds an older copy of the port's own fixes: what the APK brought stays.
            for (Map.Entry<String, File> file : russian.files.entrySet())
                if (russianShown(view, file.getKey(), text, voice)) link(file.getValue(), new File(view, file.getKey()));
            for (Map.Entry<String, GameArchive.Item> file : russian.archived.entrySet()) {
                if (!russianShown(view, file.getKey(), text, voice)) continue;
                if (file.getValue().size >= ARCHIVE_MIN) archive.alias(file.getKey(), file.getValue());
                else writePrivate(view, file.getKey(), GameArchive.read(file.getValue()));
            }
        }
        File selector = new File(view, "SP/Content/System/Language.ini");
        if (selector.exists() && !selector.delete()) throw new IOException("Cannot replace language selector");
        if (!selector.getParentFile().isDirectory() && !selector.getParentFile().mkdirs())
            throw new IOException("Cannot create language selector directory");
        String engine = "rus".equals(text) ? "int" : text;
        try (FileOutputStream out = new FileOutputStream(selector)) {
            out.write(("[Engine.Language]\r\nLanguage=" + engine + "\r\n").getBytes(StandardCharsets.US_ASCII));
        }
        android.util.Log.i("BioShock2", "[port-menu] " + (nativeMenu ? nativeMenu(context, game, view, archive) : "off, original pause menu"));
        File sounds = new File(game, SOUNDS);
        Set<String> banks = new TreeSet<>();
        String[] listed = sounds.list();
        if (listed != null) java.util.Collections.addAll(banks, listed);
        if (archive != null) banks.addAll(archive.names(SOUNDS));
        if (banks.isEmpty() && !text.equals(voice)) throw new IOException("No dialogue banks in " + sounds);
        for (String name : banks) {
            if (!name.startsWith("Bio2_DX_") || !name.endsWith(".fsb")) continue;
            String source = "int".equals(voice) || "rus".equals(voice) ? name : voice + "_" + name;
            if (!hasBank(sounds, archive, source)) source = name; // Untranslated DLC remains English.
            File file = new File(sounds, source);
            GameArchive.Item item = archive == null ? null : archive.stored(SOUNDS + "/" + source);
            if ("rus".equals(voice)) {
                File own = russian == null ? null : russian.files.get(SOUNDS + "/" + name);
                GameArchive.Item packed = russian == null ? null : russian.archived.get(SOUNDS + "/" + name);
                if (own != null) { file = own; item = null; }
                else if (packed != null) item = packed;
            }
            for (String prefix : new String[]{"", "deu_", "fra_", "esp_", "ita_"}) {
                // Only expose real engine bank names, never invent event-bank entries.
                if (!hasBank(sounds, archive, prefix + name)) continue;
                if (item != null) archive.alias(SOUNDS + "/" + prefix + name, item);
                else link(file, new File(view, SOUNDS + "/" + prefix + name));
            }
        }
        if (archive != null) {
            File index = new File(context.getFilesDir(), "language-view.zmi");
            archive.write(index);
            try { android.system.Os.setenv("PORT_MOUNT_GAME", index.getAbsolutePath(), true); }
            catch (android.system.ErrnoException error) { throw new IOException("Cannot name " + index, error); }
        }
        android.util.Log.i("BioShock2", "[language] text=" + text + " voice=" + voice + " view=" + view
            + (archive == null ? "" : " archive aliases=" + archive.aliases()));
        return view;
    }

    private static boolean hasBank(File sounds, GameArchive archive, String name) {
        return new File(sounds, name).isFile() || archive != null && archive.stored(SOUNDS + "/" + name) != null;
    }

    /** Puts the pause menu with the port's settings page into the view (both languages). The patch belongs to exactly one
     * original file: with any other one the game keeps its own menu. A failure here never stops the game. */
    private static String nativeMenu(android.content.Context context, File game, File view, GameArchive archive) {
        File target = new File(view, NATIVE_MENU_TARGET), stock = new File(game, NATIVE_MENU_TARGET);
        try {
            if (target.exists() || archive != null && archive.aliased(NATIVE_MENU_TARGET))
                return "the localization brings its own pause menu";
            AssetManager assets = context.getAssets();
            String expected = new String(readAsset(assets, NATIVE_MENU + ".source.sha256"), StandardCharsets.US_ASCII).trim();
            GameArchive.Item packed = archive == null ? null : archive.stored(NATIVE_MENU_TARGET);
            byte[] original = stock.isFile() ? java.nio.file.Files.readAllBytes(stock.toPath())
                : packed != null ? GameArchive.read(packed) : null;
            if (original != null && !expected.equals(sha256(original)))
                return "this game has another pausePC.swf, original pause menu";
            byte[] movie = readAsset(assets, NATIVE_MENU);
            File parent = target.getParentFile();
            if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
            try (FileOutputStream out = new FileOutputStream(target)) { out.write(movie); }
            return "settings page in the pause menu, " + movie.length + " bytes, original file checked=" + (original != null);
        } catch (IOException error) {
            target.delete();
            return "original pause menu: " + error;
        }
    }
    private static final String NATIVE_MENU = "native-menu/pausePC.swf",
        NATIVE_MENU_TARGET = "SP/Content/FlashMovies/pausePC.swf";

    private static void linkOverlay(File root, File source, File view, boolean russianText,
            boolean russianVoice) throws IOException {
        File[] files = source.listFiles();
        if (files == null) throw new IOException("Cannot list " + source);
        for (File file : files) {
            if (file.isDirectory()) { linkOverlay(root, file, view, russianText, russianVoice); continue; }
            String relative = root.toPath().relativize(file.toPath()).toString().replace('\\', '/');
            if (relative.startsWith(".") || relative.equals("manifest.json")) continue;
            if (shown(relative, russianText, russianVoice)) link(file, new File(view, relative));
        }
    }

    private static boolean russianShown(File view, String relative, String text, String voice) {
        return relative.startsWith("SP/") && !new File(view, relative).exists() && shown(relative, "rus".equals(text), "rus".equals(voice));
    }

    /** Whether the game gets this overlay file with the chosen text and voice. */
    private static boolean shown(String relative, boolean russianText, boolean russianVoice) {
        if (relative.startsWith(SOUNDS + "/")) return russianVoice;
        return russianText || !(relative.startsWith("SP/Content/FlashMovies/") ||
            relative.startsWith("SP/Content/BinkMovies/") || relative.equals("SP/Content/Localizedint.lbf"));
    }

    private static void link(File source, File target) throws IOException {
        File parent = target.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
        try {
            if (target.exists() && !target.delete()) throw new IOException("Cannot replace " + target);
            android.system.Os.symlink(source.getAbsolutePath(), target.getAbsolutePath());
        } catch (android.system.ErrnoException error) { throw new IOException("Cannot link " + target, error); }
    }

    /** archive: the ZIP the game is played from, null for a game folder or to leave its overlay files alone. */
    static Result prepare(android.content.Context context, File game, String tree, GameArchive archive, Progress progress)
            throws IOException {
        AssetManager assets = context.getAssets();
        if (!"fixes".equals(tree))
            throw new IOException("APK overlay tree is not available: " + tree);
        long started = System.nanoTime();
        byte[] manifestBytes = readAsset(assets, MANIFEST);
        String expected = new String(readAsset(assets, MANIFEST_SHA), StandardCharsets.UTF_8).trim();
        if (!expected.equals(sha256(manifestBytes)))
            throw new IOException("Манифест оверлея в сборке не совпадает со своей суммой.");
        JSONArray list = filesOf(manifestBytes, tree);
        Map<String, GameArchive.Item> archived = new TreeMap<>();
        if (archive != null) {
            list = archivedOut(context, archive, tree, list, archived);
            // A partial tree has a stamp of its own.
            if (!archived.isEmpty()) expected = sha256((expected + archived.keySet()).getBytes(StandardCharsets.UTF_8));
        }
        int count = list.length();
        long total = 0L;
        for (int i = 0; i < count; i++) total += sizeOf(entry(list, i));

        File overlays = new File(game, "overlays");
        File target = new File(overlays, tree);
        File stamp = new File(target, ".port-overlay-stamp");
        String current = readStamp(stamp);
        if (expected.equals(current))
            return finish("fast", tree, count, total, started, archived);

        if (current == null && sizesMatch(target, list) && sumsMatch(context, tree, target, list)) {
            writeStamp(stamp, expected);
            return finish("adopt", tree, count, total, started, archived);
        }

        long need = total + FREE_MARGIN;
        long free = available(game);
        if (free < need) {
            throw new IOException("Недостаточно места для локализации: нужно "
                + megabytes(need) + " МБ, свободно " + megabytes(free) + " МБ.");
        }
        if (!overlays.isDirectory() && !overlays.mkdirs())
            throw new IOException("Не удалось создать " + overlays.getAbsolutePath());
        File partial = new File(overlays, "." + tree + ".partial");
        deleteTree(partial);
        if (!partial.isDirectory() && !partial.mkdirs())
            throw new IOException("Не удалось создать " + partial.getAbsolutePath());
        boolean committed = false;
        try {
            report(progress, 0);
            long done = 0L;
            int lastPercent = 0;
            byte[] buffer = new byte[1024 * 1024];
            for (int i = 0; i < count; i++) {
                JSONObject item = entry(list, i);
                String relative = pathOf(item);
                long size = sizeOf(item);
                File dest = destination(partial, relative);
                File parent = dest.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs())
                    throw new IOException("Не удалось создать " + parent.getAbsolutePath());
                long written = 0L;
                try (InputStream input = openAsset(assets, "overlays/" + tree + "/" + relative);
                     FileOutputStream output = new FileOutputStream(dest)) {
                    for (int n; (n = input.read(buffer)) >= 0; ) {
                        output.write(buffer, 0, n);
                        written += n;
                        done += n;
                        int percent = total == 0 ? 100 : (int) Math.min(100L, done * 100L / total);
                        if (percent != lastPercent) {
                            lastPercent = percent;
                            report(progress, percent);
                        }
                    }
                }
                if (written != size || dest.length() != size)
                    throw new IOException("Размер не совпал: " + relative + " (" + written + " вместо " + size + ").");
            }
            report(progress, 100);
            File previous = new File(overlays, "." + tree + ".old");
            if (previous.exists()) deleteTree(previous);
            if (target.exists() && !target.renameTo(previous))
                throw new IOException("Не удалось отложить прежний оверлей " + tree + ".");
            if (!partial.renameTo(target)) {
                if (!target.exists() && previous.exists()) previous.renameTo(target);
                throw new IOException("Не удалось установить оверлей " + tree + ".");
            }
            if (previous.exists()) deleteTree(previous);
            writeStamp(new File(target, ".port-overlay-stamp"), expected);
            committed = true;
        } finally {
            if (!committed && partial.exists()) deleteQuietly(partial);
        }
        return finish("extract", tree, count, total, started, archived);
    }

    /** Moves the overlay files that the archive holds with the same bytes (size and CRC-32 as in this APK) into archived and
     *  returns the others. An older or newer pack in the archive never gets mixed in. */
    private static JSONArray archivedOut(android.content.Context context, GameArchive archive, String tree, JSONArray list,
            Map<String, GameArchive.Item> archived) throws IOException {
        JSONArray rest = new JSONArray();
        try (java.util.zip.ZipFile apk = new java.util.zip.ZipFile(context.getPackageCodePath())) {
            for (int i = 0; i < list.length(); i++) {
                JSONObject file = entry(list, i);
                String path = pathOf(file);
                GameArchive.Item item = sizeOf(file) < ARCHIVE_MIN ? null : archive.stored("overlays/" + tree + "/" + path);
                if (item != null && item.size == sizeOf(file) && item.crc == packagedSum(apk, tree, path)) archived.put(path, item);
                else rest.put(file);
            }
        }
        return rest;
    }

    /** The CRC-32 of an overlay file in this APK, from the APK's own directory. */
    private static long packagedSum(java.util.zip.ZipFile apk, String tree, String path) throws IOException {
        java.util.zip.ZipEntry entry = apk.getEntry("assets/overlays/" + tree + "/" + path);
        if (entry == null) throw new IOException("Нет файла оверлея в сборке: " + path);
        return entry.getCrc();
    }

    /** Once, before a tree without a stamp is taken over: a game data ZIP unpacked by the launcher can hold the pack of
     *  another build with files of the same size. */
    private static boolean sumsMatch(android.content.Context context, String tree, File target, JSONArray list) throws IOException {
        byte[] buffer = new byte[1024 * 1024];
        try (java.util.zip.ZipFile apk = new java.util.zip.ZipFile(context.getPackageCodePath())) {
            for (int i = 0; i < list.length(); i++) {
                String path = pathOf(entry(list, i));
                java.util.zip.CRC32 sum = new java.util.zip.CRC32();
                try (InputStream input = new FileInputStream(destination(target, path))) {
                    for (int n; (n = input.read(buffer)) >= 0; ) sum.update(buffer, 0, n);
                }
                if (sum.getValue() != packagedSum(apk, tree, path)) return false;
            }
        }
        return true;
    }

    private static Result finish(String action, String tree, int files, long bytes, long started,
            Map<String, GameArchive.Item> archived) {
        long ms = (System.nanoTime() - started) / 1_000_000L;
        android.util.Log.i("BioShock2", "[port-overlay] tree=" + tree + " action=" + action
            + " files=" + files + " bytes=" + bytes + " ms=" + ms + " in archive=" + archived.size());
        return new Result(action, files, bytes, ms, archived);
    }

    private static void report(Progress progress, int percent) {
        if (progress != null) progress.percent(percent);
    }

    private static JSONArray filesOf(byte[] manifestBytes, String tree) throws IOException {
        try {
            JSONObject manifest = new JSONObject(new String(manifestBytes, StandardCharsets.UTF_8));
            if (manifest.optInt("version") != 1)
                throw new IOException("Неподдерживаемая версия оверлея.");
            JSONArray list = manifest.getJSONObject("trees").optJSONArray(tree);
            if (list == null) throw new IOException("В манифесте нет дерева " + tree + ".");
            return list;
        } catch (JSONException error) {
            throw new IOException("Манифест оверлея повреждён.", error);
        }
    }

    private static JSONObject entry(JSONArray list, int index) throws IOException {
        try {
            return list.getJSONObject(index);
        } catch (JSONException error) {
            throw new IOException("Манифест оверлея повреждён.", error);
        }
    }

    private static String pathOf(JSONObject item) throws IOException {
        try {
            return item.getString("path");
        } catch (JSONException error) {
            throw new IOException("Манифест оверлея повреждён.", error);
        }
    }

    private static long sizeOf(JSONObject item) throws IOException {
        try {
            return item.getLong("size");
        } catch (JSONException error) {
            throw new IOException("Манифест оверлея повреждён.", error);
        }
    }

    private static boolean sizesMatch(File target, JSONArray list) throws IOException {
        for (int i = 0; i < list.length(); i++) {
            JSONObject item = entry(list, i);
            File file = destination(target, pathOf(item));
            if (!file.isFile() || file.length() != sizeOf(item)) return false;
        }
        return true;
    }

    private static File destination(File root, String relative) throws IOException {
        if (relative == null || relative.isEmpty() || relative.charAt(0) == '/' || relative.indexOf('\\') >= 0
            || relative.indexOf(':') >= 0)
            throw new IOException("Недопустимый путь оверлея: " + relative);
        File dest = root;
        int start = 0;
        while (start <= relative.length()) {
            int slash = relative.indexOf('/', start);
            String part = slash < 0 ? relative.substring(start) : relative.substring(start, slash);
            if (part.isEmpty() || ".".equals(part) || "..".equals(part))
                throw new IOException("Недопустимый путь оверлея: " + relative);
            dest = new File(dest, part);
            if (slash < 0) break;
            start = slash + 1;
        }
        return dest;
    }

    private static String readStamp(File stamp) throws IOException {
        if (!stamp.isFile()) return null;
        int length = (int) Math.min(stamp.length(), 80);
        byte[] data = new byte[length];
        try (InputStream input = new FileInputStream(stamp)) {
            int n = input.read(data);
            if (n <= 0) return "";
            return new String(data, 0, n, StandardCharsets.UTF_8).trim();
        }
    }

    private static void writeStamp(File stamp, String sha) throws IOException {
        File dir = stamp.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs())
            throw new IOException("Не удалось создать " + dir.getAbsolutePath());
        File temporary = new File(dir, ".port-overlay-stamp.tmp");
        try (FileOutputStream output = new FileOutputStream(temporary)) {
            output.write((sha + "\n").getBytes(StandardCharsets.UTF_8));
            output.getFD().sync();
        }
        if (stamp.exists() && !stamp.delete())
            throw new IOException("Не удалось обновить штамп оверлея.");
        if (!temporary.renameTo(stamp))
            throw new IOException("Не удалось записать штамп оверлея.");
    }

    private static long available(File directory) throws IOException {
        File probe = directory;
        while (probe != null && !probe.exists()) probe = probe.getParentFile();
        if (probe == null) throw new IOException("Не удалось проверить свободное место.");
        return new StatFs(probe.getAbsolutePath()).getAvailableBytes();
    }

    private static long megabytes(long bytes) {
        return (bytes + (1024L * 1024L) - 1L) / (1024L * 1024L);
    }

    private static byte[] readAsset(AssetManager assets, String path) throws IOException {
        try (InputStream input = openAsset(assets, path)) {
            byte[] buffer = new byte[8192];
            java.io.ByteArrayOutputStream output = new java.io.ByteArrayOutputStream();
            for (int n; (n = input.read(buffer)) >= 0; ) output.write(buffer, 0, n);
            return output.toByteArray();
        }
    }

    private static InputStream openAsset(AssetManager assets, String path) throws IOException {
        try {
            return assets.open(path);
        } catch (IOException error) {
            throw new IOException("Нет файла оверлея в сборке: " + path, error);
        }
    }

    private static void writePrivate(File root, String relative, byte[] data) throws IOException {
        File target = destination(root, relative), parent = target.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
        try (FileOutputStream output = new FileOutputStream(target)) { output.write(data); }
    }

    private static String sha256(File file) throws IOException {
        try {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            try (InputStream input = new FileInputStream(file)) {
                byte[] buffer = new byte[65536];
                for (int n; (n = input.read(buffer)) >= 0; ) digest.update(buffer, 0, n);
            }
            StringBuilder text = new StringBuilder(64);
            for (byte value : digest.digest()) text.append(String.format("%02x", value & 0xff));
            return text.toString();
        } catch (NoSuchAlgorithmException error) { throw new IOException("SHA-256 недоступен.", error); }
    }

    private static String sha256(byte[] data) throws IOException {
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder text = new StringBuilder(digest.length * 2);
            for (byte value : digest) text.append(String.format("%02x", value & 0xff));
            return text.toString();
        } catch (NoSuchAlgorithmException error) {
            throw new IOException("SHA-256 недоступен.", error);
        }
    }

    private static void deleteTree(File file) throws IOException {
        if (file == null || !java.nio.file.Files.exists(file.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS)) return;
        if (!java.nio.file.Files.isSymbolicLink(file.toPath()) && file.isDirectory()) {
            File[] children = file.listFiles();
            if (children == null) throw new IOException("Не удалось прочитать " + file.getAbsolutePath());
            for (File child : children) deleteTree(child);
        }
        if (!file.delete() && file.exists())
            throw new IOException("Не удалось удалить " + file.getAbsolutePath());
    }

    private static void deleteQuietly(File file) {
        try {
            deleteTree(file);
        } catch (IOException ignored) { }
    }
}
