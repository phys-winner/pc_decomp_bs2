package org.bioshock2.port;

import java.io.File;
import java.io.IOException;
import org.bioshock2.port.launcher.MovieVoicePack;

/** Match the two story movies in the distributed voice pack. Dialogue banks and
 * the original English BIK files do not establish that the movies are dubbed. */
final class MovieVoices {
    private static final String[] TRACKS = {"prelude_intro_rus.wav", "wb_lambspeech_rus.wav"};
    private static final String MOVIES = "SP/Content/BinkMovies/";

    private MovieVoices() { }

    static String language(String voice, String text) {
        if (voice == null || voice.isEmpty() || "same".equals(voice)) return text;
        return voice.matches("int|deu|fra|esp|ita|rus") ? voice : "int";
    }

    /** Called on a worker after an import or on upgrade. On a game start the
     * archive has already been read for the language overlay. */
    static boolean installed(File launcher, File game, File profile, GameArchive loaded) throws IOException {
        int tracks = 0;
        if (loaded != null || game.equals(new File(launcher, "mount-bioshock2-game"))) {
            String id = loaded == null ? GameArchive.identity(game) : loaded.identity();
            tracks = MovieVoicePack.indexedTracks(launcher, id, () -> {
                GameArchive archive = loaded == null ? GameArchive.of(game) : loaded;
                if (archive == null || !id.equals(archive.identity()))
                    throw new IllegalStateException("Game archive changed while checking movie audio");
                int mask = 0;
                for (int i = 0; i < TRACKS.length; i++) {
                    GameArchive.Item item = archive.stored(MOVIES + TRACKS[i]);
                    if (item != null && item.size > 44) mask |= 1 << i;
                }
                return mask;
            });
        }
        // Loose files may change without a new import. This also covers unpacked
        // games and compressed entries extracted beside a mounted ZIP.
        for (int i = 0; i < TRACKS.length; i++) {
            if ((tracks & (1 << i)) != 0) continue;
            if (!track(new File(game, MOVIES + TRACKS[i])) &&
                !track(new File(profile, "BinkMovies/" + TRACKS[i]))) return false;
        }
        return true;
    }

    private static boolean track(File file) {
        return file.isFile() && file.length() > 44;
    }
}
