package android.util;
public final class Log {
    public static final StringBuilder text = new StringBuilder();
    public static int i(String tag, String message) { text.append(message).append('\n'); return 0; }
    public static int w(String tag, String message) { return i(tag, message); }
}
