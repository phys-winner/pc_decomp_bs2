package android.system;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Paths;
public final class Os {
    public static final java.util.Map<String, String> env = new java.util.HashMap<>();
    public static java.io.RandomAccessFile archive;
    public static long read; // bytes, tells whether the pack was hashed
    public static String getenv(String name) { return env.get(name); }
    public static void setenv(String name, String value, boolean overwrite) { env.put(name, value); }
    public static int pread(FileDescriptor file, byte[] data, int at, int count, long offset) {
        try { archive.seek(offset); int n = archive.read(data, at, count); read += Math.max(0, n); return n; }
        catch (IOException error) { throw new IllegalStateException(error); }
    }
    /** Windows gives no links without a right: a copy shows the same bytes. */
    public static void symlink(String from, String to) {
        try { Files.copy(Paths.get(from), Paths.get(to)); } catch (IOException error) { throw new IllegalStateException(error); }
    }
}
