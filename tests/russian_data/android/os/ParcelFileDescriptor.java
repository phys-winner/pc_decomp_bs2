package android.os;
public class ParcelFileDescriptor implements java.io.Closeable {
    public static ParcelFileDescriptor fromFd(int fd) { return new ParcelFileDescriptor(); }
    public java.io.FileDescriptor getFileDescriptor() { return null; }
    public void close() { }
}
