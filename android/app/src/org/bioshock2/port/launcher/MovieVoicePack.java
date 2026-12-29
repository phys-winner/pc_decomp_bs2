package org.bioshock2.port.launcher;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.util.Log;
import android.widget.LinearLayout;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.Properties;
import java.util.function.IntSupplier;

/** Optional BioShock 2 movie audio. Lives beside the generated launcher classes so
 * the same ZIP parser, file picker and cross-process settings serve both archives. */
public final class MovieVoicePack {
    private static final int PICK = 3041, ACCESS = 3042;
    private static final String SOURCE = "bs2.movieZip", NAME = SOURCE + ".name";
    private static final String INDEX = "PORT_MOUNT_VOICES", FD = "PORT_MOUNT_FD_VOICES";
    private LinearLayout card;
    private Ui ui;

    private static String text(Context c, String en, String ru) {
        return "ru".equals(Launch.language(c)) ? ru : en;
    }

    /** Cache both hits and misses across launcher and game processes. Only a committed
     * main archive has an index. A cancelled import cannot overwrite its result. */
    public static int indexedTracks(File launcher, String identity, IntSupplier inspect) {
        String name = "bs2-movie-data";
        Properties cached = State.read(launcher, name);
        if (identity.equals(cached.getProperty("index"))) {
            long mask = State.getLong(cached, "tracks", -1);
            if (mask >= 0 && mask <= 3) return (int) mask;
        }
        int mask = inspect.getAsInt();
        State.update(launcher, name, values -> {
            values.setProperty("index", identity);
            values.setProperty("tracks", Integer.toString(mask));
        });
        return mask;
    }

    public void add(Activity activity, LinearLayout parent) {
        ui = new Ui(activity);
        card = ui.card(parent);
        render();
    }

    private void render() {
        Activity a = ui.activity;
        Properties prefs = State.read(a, State.CHOICES);
        boolean connected = !prefs.getProperty(SOURCE, "").isEmpty();
        card.removeAllViews();
        card.addView(ui.heading(text(a, "Russian movie voices", "Русская озвучка роликов")));
        if (connected) {
            card.addView(ui.label(prefs.getProperty(NAME, "bioshock2-movie-voices-ru.zip"), 14, ui.good));
            card.addView(ui.label(text(a, "Plays directly from the ZIP when Russian voices are selected.",
                "При русской озвучке дорожки читаются прямо из ZIP."), 13, ui.muted));
            card.addView(ui.buttons(
                ui.button(text(a, "Change ZIP", "Сменить ZIP"), Ui.SECONDARY, () -> pick(false)),
                ui.button(text(a, "Disconnect", "Отключить"), Ui.QUIET, () -> save(null, null))));
        } else {
            card.addView(ui.label(text(a, "These movies have no Russian audio in your game data. Choose bioshock2-movie-voices-ru.zip to add it.",
                "В данных игры нет русской озвучки роликов. Подключите bioshock2-movie-voices-ru.zip."), 13, ui.muted));
            card.addView(ui.buttons(ui.button(text(a, "Choose voice ZIP", "Выбрать ZIP озвучки"),
                Ui.SECONDARY, () -> pick(false))));
        }
    }

    private void save(String source, String name) {
        Activity a = ui.activity;
        String old = State.get(a, State.CHOICES, SOURCE, "");
        if (!State.update(a, State.CHOICES, values -> {
            if (source == null) { values.remove(SOURCE); values.remove(NAME); }
            else { values.setProperty(SOURCE, source); values.setProperty(NAME, name); }
        })) {
            Toast.makeText(a, text(a, "Could not save the selection", "Не удалось сохранить выбор"), Toast.LENGTH_LONG).show();
            return;
        }
        if (old.startsWith("content:") && !old.equals(source)) {
            try {
                a.getContentResolver().releasePersistableUriPermission(Uri.parse(old), Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException ignored) { /* Already revoked. */ }
        }
        render();
    }

    private void pick(boolean builtIn) {
        Activity a = ui.activity;
        boolean local = builtIn || Pickers.preferBuiltIn(a) || Pickers.state(a) != Pickers.OK;
        if (local && !Storage.allFiles(a)) {
            Storage.requestAllFiles(a, ACCESS);
            return;
        }
        Pickers.pick(a, Pickers.ZIP, PICK,
            Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), local);
    }

    public boolean result(Activity a, int request, int result, Intent data) {
        if (request == ACCESS) {
            if (Storage.allFiles(a)) pick(true);
            return true;
        }
        if (request != PICK) return false;
        Uri uri = result == Activity.RESULT_OK && data != null ? data.getData() : null;
        String path = result == Activity.RESULT_OK && data != null ? data.getStringExtra(FileBrowserActivity.RESULT) : null;
        if (uri == null && path == null) {
            if (Pickers.instantCancel()) pick(true);
            return true;
        }
        Pickers.resetInstantCancels();
        AlertDialog busy = ui.show(ui.dialog().setMessage(text(a, "Checking voice ZIP…", "Проверка ZIP озвучки…"))
            .setCancelable(false));
        new Thread(() -> {
            String source = uri != null ? uri.toString() : path;
            try (ParcelFileDescriptor fd = Install.openArchive(a, source);
                 ParcelFileDescriptor.AutoCloseInputStream input = new ParcelFileDescriptor.AutoCloseInputStream(fd);
                 Zip zip = new Zip(input.getChannel())) {
                MovieVoiceIndex.plan(zip);
                File file = uri == null ? new File(path) : Storage.fileOf(uri, fd);
                String label = uri == null ? file.getName() : Storage.displayName(a, uri, file);
                if (uri != null) {
                    try {
                        a.getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    } catch (SecurityException denied) {
                        if (file == null || !file.canRead()) throw denied;
                        source = file.getAbsolutePath();
                    }
                }
                String accepted = source;
                a.runOnUiThread(() -> {
                    if (a.isFinishing() || a.isDestroyed()) return;
                    busy.dismiss();
                    save(accepted, label == null ? "bioshock2-movie-voices-ru.zip" : label);
                });
            } catch (IOException | RuntimeException e) {
                Log.w("BioShock2", "Cannot select movie voice archive", e);
                a.runOnUiThread(() -> {
                    if (a.isFinishing() || a.isDestroyed()) return;
                    busy.dismiss();
                    ui.show(ui.dialog().setMessage(text(a,
                        "Could not open the voice pack. Choose the local bioshock2-movie-voices-ru.zip with uncompressed WAV files in SP/Content/BinkMovies/.",
                        "Не удалось открыть дополнение. Выберите локальный bioshock2-movie-voices-ru.zip с несжатыми WAV в SP/Content/BinkMovies/."))
                        .setPositiveButton(android.R.string.ok, null));
                });
            }
        }, "movie-voice-check").start();
        return true;
    }

    /** Called on the game's overlay worker. Rebuild the small index from the same
     * descriptor the native code will read, even if the ZIP was replaced in place. */
    public static boolean mount(Activity a, boolean enabled) {
        // A new launch may reuse the process after the user disconnected the pack.
        try {
            Os.unsetenv(INDEX);
            Os.unsetenv(FD);
        } catch (android.system.ErrnoException e) {
            Log.w("BioShock2", "Cannot reset movie voice mount", e);
            return false;
        }
        if (!enabled) return false;
        String source = State.get(a, State.CHOICES, SOURCE, "");
        if (source.isEmpty()) return false;
        File index = new File(State.folder(a), "bs2-movie-voices.zmi");
        try (ParcelFileDescriptor fd = Install.openArchive(a, source)) {
            try (ParcelFileDescriptor.AutoCloseInputStream input = new ParcelFileDescriptor.AutoCloseInputStream(
                    ParcelFileDescriptor.dup(fd.getFileDescriptor()));
                 Zip zip = new Zip(input.getChannel())) {
                StoredArchive.Plan tracks = MovieVoiceIndex.plan(zip);
                StoredArchive.writeIndex(tracks, zip.length(), StoredArchive.fingerprint(zip), index);
            }
            Os.setenv(INDEX, index.getAbsolutePath(), true);
            Os.setenv(FD, Integer.toString(fd.getFd()), true);
            fd.detachFd(); // Process lifetime, as for the main archive in Launch.environment().
            return true;
        } catch (IOException | android.system.ErrnoException | RuntimeException e) {
            Log.w("BioShock2", "Voice ZIP unavailable, using installed movie audio", e);
            a.runOnUiThread(() -> Toast.makeText(a, text(a,
                "Voice ZIP unavailable. Using installed movie audio. Select the ZIP again in the launcher.",
                "ZIP озвучки недоступен. Используется звук из игры. Выберите ZIP заново в лаунчере."),
                Toast.LENGTH_LONG).show());
            return false;
        }
    }
}
