package org.bioshock2.port;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/** The launcher's index of a stored ZIP that the game plays in place ("ZMI1": StoredArchive.java writes it, zipmount.c reads
 *  it), and a changed copy of it for one start of the game. An alias is a record with another name for bytes the archive has
 *  already: a voice bank of another language or a file of the archive's Russian pack takes the place of a game file without
 *  a copy, as the links of OverlayPreparer.languageView do for a game folder. */
final class GameArchive {
    private static final int HEAD = 48, RECORD = 34, SIDECAR = 1;

    static final class Item {
        final String path;
        final long size, crc;
        private final byte[] record;    // offset, size, CRC-32, flags, time (little endian), without the name

        Item(String path, byte[] record) {
            this.path = path;
            this.record = record;
            size = number(record, 8, 8);
            crc = number(record, 16, 4);
        }

        /** False: a compressed file of the archive, the launcher unpacked it into the sidecar folder. */
        boolean stored() { return (number(record, 20, 4) & SIDECAR) == 0; }
    }

    private final byte[] head;
    private final Map<String, Item> items = new LinkedHashMap<>(), aliases = new LinkedHashMap<>();

    private GameArchive(byte[] head) { this.head = head; }

    private static byte[] readHeader(DataInputStream in) throws IOException {
        byte[] head = new byte[HEAD];
        in.readFully(head);
        if (head[0] != 'Z' || head[1] != 'M' || head[2] != 'I' || head[3] != '1') throw new IOException("not an index");
        return head;
    }

    /** Includes the central-directory fingerprint. Different ZIPs can share the same mount path. */
    String identity() { return java.util.Base64.getEncoder().encodeToString(head); }

    static String identity(File game) throws IOException {
        try (DataInputStream in = new DataInputStream(new FileInputStream(game.getPath() + ".zmi"))) {
            return java.util.Base64.getEncoder().encodeToString(readHeader(in));
        }
    }

    /** The index beside the folder that the launcher names as the game folder of a ZIP; null for a plain folder. */
    static GameArchive of(File game) {
        File index = game == null ? null : new File(game.getPath() + ".zmi");
        if (index == null || !index.isFile()) return null;
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(index), 1 << 16))) {
            byte[] head = readHeader(in);
            GameArchive archive = new GameArchive(head);
            for (long left = number(head, 4, 4); left > 0; --left) {
                byte[] record = new byte[RECORD];
                in.readFully(record);
                byte[] name = new byte[(int) number(record, 32, 2)];
                in.readFully(name);
                String path = new String(name, StandardCharsets.UTF_8);
                archive.items.put(key(path), new Item(path, record));
            }
            return archive;
        } catch (IOException | RuntimeException error) {
            android.util.Log.w("BioShock2", "[game-archive] " + index + ": " + error);
            return null;
        }
    }

    private static String key(String path) { return path.replace('\\', '/').toLowerCase(Locale.ROOT); }

    private static long number(byte[] data, int at, int bytes) {
        long value = 0;
        for (int i = bytes - 1; i >= 0; --i) value = value << 8 | (data[at + i] & 0xFF);
        return value;
    }

    /** A file the game reads from the archive itself; null when there is none (or it is in the sidecar folder). */
    Item stored(String path) {
        Item item = items.get(key(path));
        return item != null && item.stored() ? item : null;
    }

    /** The names of the archive's own files directly in a folder ("SP/Content/Sounds_Windows"). */
    List<String> names(String folder) {
        String prefix = key(folder) + "/";
        List<String> result = new ArrayList<>();
        for (Map.Entry<String, Item> entry : items.entrySet())
            if (entry.getKey().startsWith(prefix) && entry.getKey().indexOf('/', prefix.length()) < 0)
                result.add(entry.getValue().path.substring(prefix.length()));
        return result;
    }

    /** The game finds item under path from now on (in the copy that write makes). */
    void alias(String path, Item item) { aliases.put(key(path), new Item(path, item.record)); }

    boolean aliased(String path) { return aliases.containsKey(key(path)); }

    int aliases() { return aliases.size(); }

    /** The archive's bytes of one file, through the descriptor the launcher opened for the game (PORT_MOUNT_FD_GAME). */
    static byte[] read(Item item) throws IOException {
        String descriptor = android.system.Os.getenv("PORT_MOUNT_FD_GAME");
        if (descriptor == null || descriptor.isEmpty() || item.size > 64L << 20) throw new IOException("Cannot read " + item.path);
        byte[] data = new byte[(int) item.size];
        try (android.os.ParcelFileDescriptor file = android.os.ParcelFileDescriptor.fromFd(Integer.parseInt(descriptor))) {
            long offset = number(item.record, 0, 8);
            for (int done = 0; done < data.length; ) {
                int count = android.system.Os.pread(file.getFileDescriptor(), data, done, data.length - done, offset + done);
                if (count <= 0) throw new IOException("Cannot read " + item.path);
                done += count;
            }
        } catch (android.system.ErrnoException | NumberFormatException error) {
            throw new IOException("Cannot read " + item.path, error);
        }
        return data;
    }

    /** Hash a stored archive entry in place without copying its bytes to storage. */
    static String sha256(Item item) throws IOException {
        String descriptor = android.system.Os.getenv("PORT_MOUNT_FD_GAME");
        if (descriptor == null || descriptor.isEmpty() || !item.stored()) throw new IOException("Cannot hash " + item.path);
        try {
            java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-256");
            try (android.os.ParcelFileDescriptor file = android.os.ParcelFileDescriptor.fromFd(Integer.parseInt(descriptor))) {
                byte[] buffer = new byte[65536];
                long offset = number(item.record, 0, 8), left = item.size;
                while (left > 0) {
                    int count = android.system.Os.pread(file.getFileDescriptor(), buffer, 0,
                        (int) Math.min(buffer.length, left), offset);
                    if (count <= 0) throw new IOException("Cannot hash " + item.path);
                    digest.update(buffer, 0, count);
                    offset += count;
                    left -= count;
                }
            }
            StringBuilder result = new StringBuilder(64);
            for (byte value : digest.digest()) result.append(String.format("%02x", value & 0xff));
            return result.toString();
        } catch (android.system.ErrnoException | NumberFormatException | java.security.NoSuchAlgorithmException error) {
            throw new IOException("Cannot hash " + item.path, error);
        }
    }

    /** The index with the aliases in it. */
    void write(File target) throws IOException {
        Map<String, Item> all = new LinkedHashMap<>(items);
        all.putAll(aliases);
        try (OutputStream out = new BufferedOutputStream(new FileOutputStream(target), 1 << 16)) {
            byte[] start = head.clone();
            for (int i = 0; i < 4; ++i) start[4 + i] = (byte) (all.size() >>> 8 * i);
            out.write(start);
            for (Item item : all.values()) {
                byte[] name = item.path.getBytes(StandardCharsets.UTF_8), record = item.record.clone();
                record[32] = (byte) name.length;
                record[33] = (byte) (name.length >>> 8);
                out.write(record);
                out.write(name);
            }
        }
    }
}
