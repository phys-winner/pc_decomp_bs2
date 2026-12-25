package android.util;
public final class Log { public static int lines; public static int i(String t,String m) { ++lines;return 0; } public static int w(String t,String m) { return 0; } public static int w(String t,String m,Throwable e) { return 0; } }
