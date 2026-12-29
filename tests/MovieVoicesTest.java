package org.bioshock2.port;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import org.bioshock2.port.launcher.MovieVoicePack;

/** Run by test_bs2_movie_voice_index.py in two JVMs against the same launcher state. */
public final class MovieVoicesTest {
    private static final File LAUNCHER = new File("state");
    private static final File GAME = new File(LAUNCHER, "mount-bioshock2-game");
    private static final Path INDEX = Paths.get(GAME.getPath() + ".zmi");
    private static final File PROFILE = new File("profile");
    private static final String INTRO = "BinkMovies/prelude_intro_rus.wav";
    private static final String LAMB = "BinkMovies/wb_lambspeech_rus.wav";

    private static void mount(String label) throws IOException {
        Files.copy(Paths.get(label + ".zmi"), INDEX, StandardCopyOption.REPLACE_EXISTING);
    }

    private static boolean installed(File game) throws IOException {
        return MovieVoices.installed(LAUNCHER, game, PROFILE, null);
    }

    private static void cached(int expected) throws IOException {
        int mask = MovieVoicePack.indexedTracks(LAUNCHER, GameArchive.identity(GAME), () -> {
            throw new AssertionError("Rechecked the same archive");
        });
        assert mask == expected : mask;
    }

    private static Path add(File folder, String relative) throws IOException {
        Path path = folder.toPath().resolve(relative);
        Files.createDirectories(path.getParent());
        return Files.copy(Paths.get("track.wav"), path, StandardCopyOption.REPLACE_EXISTING);
    }

    public static void main(String[] args) throws Exception {
        if ("seed".equals(args[0])) {
            Files.createDirectories(GAME.toPath());
            mount("old");
            assert !installed(GAME);
            return;
        }
        for (String text : new String[] {"rus", "int"}) {
            for (String voice : new String[] {"same", null, ""})
                assert text.equals(MovieVoices.language(voice, text));
            for (String voice : new String[] {"rus", "int"})
                assert voice.equals(MovieVoices.language(voice, text));
        }
        assert "int".equals(MovieVoices.language("invalid", "rus"));

        cached(0); // The first JVM already persisted a negative lookup.
        String old = GameArchive.identity(GAME);
        assert !installed(GAME);
        mount("new");
        assert !old.equals(GameArchive.identity(GAME));
        assert installed(GAME);
        cached(3);
        GameArchive loaded = GameArchive.of(GAME);
        assert loaded != null && loaded.identity().equals(GameArchive.identity(GAME));
        assert MovieVoices.installed(LAUNCHER, GAME, PROFILE, loaded);
        mount("old");
        assert !installed(GAME);
        cached(0);

        // A compressed track counts only while its unpacked sidecar or profile copy exists.
        mount("mixed");
        assert !installed(GAME);
        cached(1);
        Path sidecar = add(GAME, "SP/Content/" + LAMB);
        assert installed(GAME);
        Files.delete(sidecar);
        assert !installed(GAME);
        Path speech = add(PROFILE, LAMB);
        assert installed(GAME);
        cached(1);

        File folder = new File("unpacked");
        assert !installed(folder);
        Path intro = add(folder, "SP/Content/" + INTRO);
        assert installed(folder);
        Files.delete(speech);
        assert !installed(folder);
        Path local = add(folder, "SP/Content/" + LAMB);
        assert installed(folder);
        Files.write(local, new byte[44]);
        assert !installed(folder) : "header-only WAV";
        Files.delete(intro);
        Path profileIntro = add(PROFILE, INTRO);
        speech = add(PROFILE, LAMB);
        assert installed(folder);
        Files.delete(profileIntro);
        Files.delete(speech);
        assert !installed(folder);
        cached(1); // Folder checks must not overwrite the mounted archive's cache.

        if (Files.exists(Paths.get("full.zmi"))) {
            mount("full");
            assert installed(GAME);
            cached(3);
            System.out.println("Full game ZIP: both story tracks present");
        }
        System.out.println("Movie voices: languages, cross-process cache, replacement, sidecar, folder and profile passed");
    }
}
