package org.bioshock2.port.launcher;

import java.io.DataInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.regex.Pattern;

/** Rebuild the optional movie voice mount on each open, without extracting any tracks. */
final class MovieVoiceIndex {
    private static final String ROOT = "sp/content/binkmovies/";
    private static final Pattern TRACK = Pattern.compile(ROOT + "[a-z0-9_-]{1,100}_rus\\.wav");

    private MovieVoiceIndex() { }

    static StoredArchive.Plan plan(Zip zip) throws IOException {
        boolean recognized = false;
        long limit = zip.length() - 22; // Reserve at least the end record and the central headers.
        for (Zip.Entry e : zip.entries) {
            String name = StoredArchive.key(e.name);
            if (e.encrypted()) throw new Failure(Failure.ENCRYPTED, e.name);
            if (e.method != Zip.STORED) throw new Failure(Failure.METHOD, Zip.methodName(e.method));
            if (e.packedSize != e.size || e.header < 0 || e.header > zip.length() - 30)
                throw new Failure(Failure.CORRUPT, e.name);
            limit -= 46 + name.length();
            if (e.directory() && e.size == 0 &&
                (name.equals("sp/") || name.equals("sp/content/") || name.equals(ROOT))) continue;
            if (!TRACK.matcher(name).matches()) throw new Failure(Failure.UNSAFE, e.name);
            if (e.size < 44 || e.size > 256L * 1024 * 1024) throw new Failure(Failure.CORRUPT, e.name);
            if (name.equals(ROOT + "prelude_intro_rus.wav") || name.equals(ROOT + "wb_lambspeech_rus.wav"))
                recognized = true;
        }
        if (!recognized) throw new Failure(Failure.NOT_FOUND, ROOT);

        // The shared planner checks the local signatures, sorts paths and rejects duplicate names.
        StoredArchive.Plan plan = StoredArchive.plan(zip, "", Collections.emptyList());
        List<StoredArchive.Item> byOffset = new ArrayList<>(plan.items);
        Collections.sort(byOffset, (a, b) -> Long.compare(a.entry.header, b.entry.header));
        long end = 0;
        for (StoredArchive.Item item : byOffset) {
            Zip.Entry e = item.entry;
            if (e.header < end || item.offset < e.header + 30 || item.offset > limit - e.size ||
                !wave(zip, e)) throw new Failure(Failure.CORRUPT, e.name);
            end = item.offset + e.size;
        }
        return plan;
    }

    /** Match movie_voice_init in bioshock_movie_voice.h. Only the player has the Bink duration. */
    private static boolean wave(Zip zip, Zip.Entry entry) throws IOException {
        ByteBuffer h = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN);
        try (DataInputStream in = new DataInputStream(zip.open(entry))) {
            in.readFully(h.array(), 0, 12);
            if (h.getInt(0) != 0x46464952 || h.getInt(4) != entry.size - 8 ||
                h.getInt(8) != 0x45564157) return false; // RIFF, WAVE
            int channels = 0;
            for (int at = 12; at < 65536 && at <= entry.size - 8; ) {
                in.readFully(h.array(), 0, 8);
                int id = h.getInt(0), bytes = h.getInt(4);
                at += 8;
                if (bytes < 0 || bytes > entry.size - at) return false;
                if (id == 0x61746164) // data
                    return channels != 0 && bytes > 0 && bytes % (channels * 2) == 0;
                int skip = bytes + (bytes & 1);
                if (at + skip >= 65536) return false;
                at += skip;
                if (id == 0x20746d66) { // fmt
                    if (channels != 0 || bytes < 16) return false;
                    in.readFully(h.array());
                    channels = h.getShort(2);
                    if (h.getShort(0) != 1 || (channels != 1 && channels != 2) ||
                        h.getInt(4) != 44100 || h.getInt(8) != 88200 * channels ||
                        h.getShort(12) != 2 * channels || h.getShort(14) != 16) return false;
                    skip -= 16;
                }
                if (in.skipBytes(skip) != skip) return false;
            }
            return false;
        }
    }
}
