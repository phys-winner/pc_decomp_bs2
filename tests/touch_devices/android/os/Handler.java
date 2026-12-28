package android.os;

import java.util.ArrayList;
import java.util.List;

/** Drive delayed key releases deterministically from the host. */
public class Handler {
    private static long now;
    private static final List<Handler> queued = new ArrayList<>();
    private Runnable callback;
    private long due;
    public Handler(Looper looper) {}
    public boolean post(Runnable action) { return postDelayed(action, 0); }
    public boolean postDelayed(Runnable action, long delay) {
        Handler task = new Handler(null);
        task.callback = action;
        task.due = now + delay;
        queued.add(task);
        return true;
    }
    public void removeCallbacks(Runnable action) { queued.removeIf(task -> task.callback == action); }
    public static void advance(long ms) {
        now += ms;
        for (Handler task : new ArrayList<>(queued))
            if (task.due <= now && queued.remove(task)) task.callback.run();
    }
}
