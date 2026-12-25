package android.view;
import java.util.*;
/** Host model of android.view.InputDevice: the list the process sees, a count of the calls that go to the system server. */
public final class InputDevice {
    public static final int SOURCE_KEYBOARD=0x101,SOURCE_DPAD=0x201,SOURCE_GAMEPAD=0x401,SOURCE_JOYSTICK=0x1000010,SOURCE_TOUCHSCREEN=0x1002;
    public static final int KEYBOARD_TYPE_NONE=0,KEYBOARD_TYPE_NON_ALPHABETIC=1,KEYBOARD_TYPE_ALPHABETIC=2;
    public static final class MotionRange { public int getAxis() { return 0; } public int getSource() { return 0; } public float getMin() { return -1; } public float getMax() { return 1; } public float getFlat() { return 0; } }
    public static final TreeMap<Integer,InputDevice> seen=new TreeMap<>();
    public static long remote;
    public final int id,sources,keyboard; public final String name; public final boolean virtual; public final Set<Integer> keys;
    public InputDevice(int id,String name,int sources,int keyboard,boolean virtual,Integer... keys) {
        this.id=id;this.name=name;this.sources=sources;this.keyboard=keyboard;this.virtual=virtual;this.keys=new HashSet<>(Arrays.asList(keys)); }
    public static int[] getDeviceIds() { int[] r=new int[seen.size()];int i=0;for(int k:seen.keySet())r[i++]=k;return r; }
    public static InputDevice getDevice(int id) { return seen.get(id); }
    public int getId() { return id; }
    public String getName() { return name; }
    public String getDescriptor() { return name; }
    public int getSources() { return sources; }
    public int getControllerNumber() { return 0; }
    public boolean isExternal() { return true; }
    public java.util.List<MotionRange> getMotionRanges() { return new ArrayList<>(); }
    public int getVendorId() { return 0; }
    public int getProductId() { return 0; }
    public boolean isVirtual() { return virtual; }
    public int getKeyboardType() { return keyboard; }
    public boolean supportsSource(int s) { return (sources&s)==s; }
    public MotionRange getMotionRange(int axis,int source) { return supportsSource(source)?new MotionRange():null; }
    public boolean[] hasKeys(int... wanted) { ++remote;boolean[] r=new boolean[wanted.length];for(int i=0;i<r.length;++i)r[i]=keys.contains(wanted[i]);return r; }
    public android.os.VibratorManager getVibratorManager() { return null; }
    public android.os.Vibrator getVibrator() { return null; }
}
