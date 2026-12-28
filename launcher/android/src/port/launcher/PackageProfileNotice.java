package port.launcher;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;

/** Optional informational advice. No APK access, network client or package mutation. */
final class PackageProfileNotice {
    static final String NEVER = "package.profile.notice.never";
    static final String URL = "https://phys-winner.github.io/kekeke/";
    private static boolean shown;
    static final int OFF = 0, PENDING = 1, SHOWING = 2, ANSWERED = 3, BROWSER = 4, ERROR = 5;
    static final int LATER = 0, HIDE = 1, OPEN = 2;

    static boolean eligible(String original, String runtime, String manufacturer, String version) {
        return original != null && !original.isEmpty() && original.equals(runtime)
            && HyperOs.detected(manufacturer, version);
    }

    static boolean due(Context context, Spec spec) {
        return !shown && !never(context) && eligible(spec.originalApplicationId, context.getPackageName(),
            android.os.Build.MANUFACTURER, android.os.Build.VERSION.INCREMENTAL);
    }

    static boolean never(Context context) { return "1".equals(State.get(context, State.CHOICES, NEVER, "0")); }
    static void suppress(Context context) { State.put(context, State.CHOICES, NEVER, "1"); }

    static boolean open(Activity activity) {
        try {
            activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(URL)).addCategory(Intent.CATEGORY_BROWSABLE));
            return true;
        } catch (ActivityNotFoundException | SecurityException e) {
            return false;
        }
    }

    /** Activity-local queue; SHOWING restores as answered, never as an implicit button press.
     * This intentionally consumes an interrupted dialog and leaves pending Booster intact. */
    static final class Cycle {
        int phase, answer = LATER;
        boolean paused;
        Cycle(int saved) {
            phase = (saved == SHOWING || saved == ERROR) ? ANSWERED : saved;
            paused = phase == BROWSER;
            if (phase != OFF && phase != PENDING) shown = true;
        }
        boolean active() { return phase == SHOWING || phase == BROWSER || phase == ERROR; }
        boolean begin(boolean due, boolean ready) {
            if (phase != PENDING) return false;
            if (!due) { phase = ANSWERED; return false; }
            if (!ready) return false;
            shown = true;
            phase = SHOWING;
            return true;
        }
        void answer(int value) { if (phase == SHOWING) answer = value; }
        int dismissed() {
            if (phase != SHOWING) return -1;
            phase = answer == OPEN ? BROWSER : ANSWERED;
            paused = false;
            return answer;
        }
        void pause() { if (phase == BROWSER) paused = true; }
        void returned(boolean resumed, boolean focused) {
            if (phase == BROWSER && paused && resumed && focused) phase = ANSWERED;
        }
        void failed() { if (phase == BROWSER) phase = ERROR; }
        void errorDismissed() { if (phase == ERROR) phase = ANSWERED; }
    }
    private PackageProfileNotice() { }
}
