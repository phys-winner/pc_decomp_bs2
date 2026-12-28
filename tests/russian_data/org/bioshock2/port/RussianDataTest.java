package org.bioshock2.port;

import android.system.Os;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/** Where the port finds the Russian pack: a game folder, a stored ZIP, and a ZIP of which the launcher has unpacked the compressed files. */
public class RussianDataTest {
    static final String AT = "overlays/combined/", LBF = "SP/Content/Localizedint.lbf", BANK = "SP/Content/Sounds_Windows/Bio2_DX_01.fsb",
        MOVIE = "SP/Content/FlashMovies/sharedlibrary.swf", MANIFEST = "manifest.json";
    static final Map<String, byte[]> pack = new TreeMap<>();
    static String sum;
    static File root, home, game;
    static int checks, failures;

    static void check(String what, boolean ok) { ++checks; if (!ok) { ++failures; System.out.println("FAIL " + what + "\n" + Log.text); } Log.text.setLength(0); }
    static byte[] bytes(int size, int seed) { byte[] data = new byte[size]; new java.util.Random(seed).nextBytes(data); return data; }
    static String sha(byte[] data) throws Exception {
        StringBuilder text = new StringBuilder();
        for (byte b : MessageDigest.getInstance("SHA-256").digest(data)) text.append(String.format("%02x", b & 255));
        return text.toString();
    }
    static void put(File at, byte[] data) throws IOException { at.getParentFile().mkdirs(); Files.write(at.toPath(), data); }
    static void clear(File at) throws IOException {
        File[] inside = at.listFiles();
        if (inside != null) for (File file : inside) clear(file);
        Files.deleteIfExists(at.toPath());
    }
    static void number(ByteArrayOutputStream out, long value, int size) { for (int i = 0; i < size; ++i) out.write((int) (value >>> 8 * i)); }

    /** A new game: files of the archive that are stored, and those the launcher unpacks. Null for stored: a plain folder. */
    static void start(Set<String> stored, Set<String> unpacked) throws Exception {
        if (Os.archive != null) Os.archive.close();
        Os.archive = null;
        clear(game); Files.deleteIfExists(new File(game + ".zmi").toPath());
        game.mkdirs();
        for (String name : unpacked) put(new File(game, AT + name), pack.get(name));
        if (stored == null) return;
        ByteArrayOutputStream index = new ByteArrayOutputStream(), data = new ByteArrayOutputStream();
        Set<String> all = new java.util.TreeSet<>(stored); all.addAll(unpacked);
        index.write("ZMI1".getBytes()); number(index, all.size() + 1, 4); index.write(new byte[40]);
        byte[] english = bytes(5000, 99);
        for (String name : all) {
            byte[] content = pack.get(name), path = (AT + name).getBytes(StandardCharsets.UTF_8);
            java.util.zip.CRC32 crc = new java.util.zip.CRC32(); crc.update(content);
            boolean inside = stored.contains(name);
            number(index, inside ? data.size() : 0, 8); number(index, content.length, 8); number(index, crc.getValue(), 4); number(index, inside ? 0 : 1, 4);
            number(index, 0, 8); number(index, path.length, 2); index.write(path);
            if (inside) data.write(content);
        }
        byte[] path = BANK.getBytes(StandardCharsets.UTF_8); // the English bank of the game itself
        number(index, data.size(), 8); number(index, english.length, 8); number(index, 7, 4); number(index, 0, 4); number(index, 0, 8); number(index, path.length, 2);
        index.write(path); data.write(english);
        put(new File(game + ".zmi"), index.toByteArray()); put(new File(root, "game.zip"), data.toByteArray());
        Os.archive = new java.io.RandomAccessFile(new File(root, "game.zip"), "rw");
        Os.env.put("PORT_MOUNT_FD_GAME", "5");
    }
    static OverlayPreparer.RussianData find() { return OverlayPreparer.russianData(home, game, GameArchive.of(game), sum); }
    static boolean counts(OverlayPreparer.RussianData data, int archived, int files) {
        return data != null && data.archived.size() == archived && data.files.size() == files;
    }
    static Set<String> all() { Set<String> names = new HashSet<>(pack.keySet()); return names; }
    static Set<String> without(String... names) { Set<String> rest = all(); rest.removeAll(Arrays.asList(names)); return rest; }
    static Set<String> only(String... names) { return new HashSet<>(Arrays.asList(names)); }
    static boolean has(OverlayPreparer.RussianData data, GameArchive archive, File view, String name) throws Exception {
        File shown = new File(view, name);
        return shown.isFile() ? Arrays.equals(Files.readAllBytes(shown.toPath()), pack.get(name))
            : archive != null && archive.aliased(name) && data.archived.containsKey(name);
    }

    public static void main(String[] args) throws Exception {
        root = new File(args[0]); home = new File(root, "files"); game = new File(root, "mount-game"); home.mkdirs();
        pack.put(LBF, bytes(3000, 1)); pack.put(BANK, bytes((1 << 20) + 5, 2)); pack.put(MOVIE, bytes(70000, 3));
        StringBuilder text = new StringBuilder("{\"version\": 1, \"files\": {");
        for (Map.Entry<String, byte[]> file : pack.entrySet()) text.append(text.toString().endsWith("{") ? "" : ", ").append('"').append(file.getKey())
            .append("\": {\"size\": ").append(file.getValue().length).append(", \"sha256\": \"").append(sha(file.getValue())).append("\"}");
        byte[] manifest = text.append("}}").toString().getBytes(StandardCharsets.UTF_8);
        pack.put(MANIFEST, manifest); sum = sha(manifest);

        start(null, all());
        check("a folder", counts(find(), 0, 3));
        File lbf = new File(game, AT + LBF); long time = lbf.lastModified();
        byte[] damaged = pack.get(LBF).clone(); damaged[7] ^= 1;
        put(lbf, damaged); lbf.setLastModified(time);
        check("the sums are read once", counts(find(), 0, 3));
        lbf.setLastModified(time + 5000);
        check("and again when a file has changed: damaged", find() == null);
        put(lbf, pack.get(LBF)); check("repaired", counts(find(), 0, 3));
        Files.delete(lbf.toPath()); check("a file is missing in the folder", find() == null);

        start(all(), only());
        Os.read = 0; check("a stored ZIP", counts(find(), 3, 0)); long first = Os.read;
        Os.read = 0; check("the same ZIP again", counts(find(), 3, 0)); check("only its manifest is read", first > 1 << 20 && Os.read == manifest.length);

        for (String name : pack.keySet()) {
            start(without(name), only(name));
            int unpacked = MANIFEST.equals(name) ? 0 : 1;
            check("compressed in the ZIP: " + name, counts(find(), 3 - unpacked, unpacked));
        }
        start(only(BANK), without(BANK));
        OverlayPreparer.RussianData mixed = find();
        check("only the bank is stored", counts(mixed, 1, 2));
        for (String voice : new String[] {"rus", "int"}) {
            GameArchive archive = GameArchive.of(game);
            File fixes = new File(home, "apk-overlays/fixes-test");
            put(new File(fixes, "profile-arguments.txt"), new byte[]{1, 2, 3});
            put(new File(game, "overlays/fixes/profile-arguments.txt"), new byte[]{4});
            OverlayPreparer.Result prepared = new OverlayPreparer.Result(fixes, "fast", 0, 0, 0, Collections.emptyMap());
            File view = OverlayPreparer.languageView(new android.content.Context(home), game, "rus", voice, false, archive, prepared, mixed);
            check("view uses the current private APK fixes", Arrays.equals(
                Files.readAllBytes(new File(view, "profile-arguments.txt").toPath()), new byte[]{1, 2, 3}));
            check("the game sees text and movies, voice=" + voice, has(mixed, archive, view, LBF) && has(mixed, archive, view, MOVIE));
            check("the Russian bank only with the Russian voice", "rus".equals(voice) == (GameArchive.of(new File(home, "language-view")).stored(BANK).size == pack.get(BANK).length));
        }
        start(without(LBF), only(LBF));
        Files.delete(new File(game, AT + LBF).toPath());
        check("the unpacked file is gone", find() == null);

        // The stamp of one place says nothing about the other: same names, sizes and pack.
        start(all(), only()); check("checked in the archive", find() != null);
        start(without(LBF), only(LBF)); put(new File(game, AT + LBF), damaged);
        check("a damaged unpacked file after a good archive", find() == null);
        start(without(LBF), only(LBF)); check("checked with an unpacked file", find() != null);
        start(all(), only()); Os.archive.seek(offset(BANK) + (1 << 20)); Os.archive.write(~pack.get(BANK)[1 << 20]);
        Os.read = 0; check("a damaged archive after a good unpacked file", find() == null);
        check("not read twice", Os.read < 2 * (1 << 20));
        put(new File(game, AT + LBF), pack.get(LBF));
        for (String name : only(BANK, MOVIE, MANIFEST)) put(new File(game, AT + name), pack.get(name));
        check("a whole unpacked copy helps out", counts(find(), 0, 3));

        start(only(), only()); check("an English ZIP", find() == null);
        start(null, only()); check("an English folder", find() == null);
        String right = sum; sum = sha(new byte[1]);
        start(all(), only()); check("another pack", find() == null);
        sum = right;
        Os.archive.close();
        System.out.println("russian data: " + (failures == 0 ? "ok" : failures + " FAILED") + " (" + checks + " checks)");
        System.exit(failures == 0 ? 0 : 1);
    }
    /** The files lie in the archive in the order of their names. */
    static long offset(String name) {
        long at = 0;
        for (Map.Entry<String, byte[]> file : pack.entrySet()) { if (file.getKey().equals(name)) return at; at += file.getValue().length; }
        throw new IllegalArgumentException(name);
    }
}
