package org.bioshock2.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Build;
import android.system.Os;
import android.system.OsConstants;
import java.io.File;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.bioshock2.port.launcher.Launch;

/** Device default policy; legacy Auto IDs are accepted only for migration. */
final class RendererSelection {
    private RendererSelection() { }

    static String mode(String value) {
        if (value == null) return null;
        switch (value) {
        case "gles": case "vulkan": case "vulkan-turnip": case "vulkan-panvk": case "auto": return value;
        case "default": return "auto";
        case "dxvk": return "vulkan";
        case "dxvk-turnip": return "vulkan-turnip";
        default: return null;
        }
    }

    static String requested(String intent, String profile) {
        String selected = mode(intent);
        return selected != null ? selected : mode(profile);
    }

    static String automatic(String gpu, String driver, boolean maliNode, boolean panvkAvailable, boolean systemVulkan) {
        boolean mali = gpu != null && gpu.toLowerCase(Locale.ROOT).contains("mali");
        if (!mali && !maliNode) return "gles";
        if (panvkAvailable) return "vulkan-panvk";
        // Bundled PanVK cannot load (16 KiB pages, no kbase access): Mali GLES renders a near-black world
        // (Pixel 10a, Mali-G715 r56p1, 2026-12-15) while the system Vulkan driver is correct in every location.
        return systemVulkan && !vulkanLost(gpu, driver) ? "vulkan" : "gles";
    }

    /** The system Vulkan driver of this GPU loses the device at the first texture uploads, before the menu (2026-12-23),
     *  while the GLES world is lit there. */
    static boolean vulkanLost(String gpu, String driver) { return maliG51R18(gpu, driver); }

    /** Mali-G51 with an ARM driver of release r18 or older, measured on r18p0 only (Huawei POT-LX1, Kirin 710, Android 10). */
    static boolean maliG51R18(String gpu, String driver) {
        if (gpu == null || driver == null || !gpu.contains("Mali-G51")) return false;
        Matcher release = MALI_DRIVER.matcher(driver);
        return release.find() && Integer.parseInt(release.group(1)) <= 18;
    }

    /** The release in GL_VERSION of a Mali driver: "OpenGL ES 3.2 v1.r18p0-01rel0.caae...". */
    private static final Pattern MALI_DRIVER = Pattern.compile("\\br(\\d{1,4})p\\d");

    static String resolve(Context context, String intent, String profile) {
        String selected = requested(intent, profile);
        if (selected != null && !"auto".equals(selected)) return selected;
        String[] probe = gpu(context);
        String gpu = probe[0];
        File mali = new File("/dev/mali0");
        selected = automatic(gpu, probe[1], mali.exists(), bundledPanvk(context, mali), systemVulkan(context));
        if (gpu.isEmpty()) gpu = mali.exists() ? "/dev/mali0" : "unknown";
        android.util.Log.i("BioShock2", "[renderer] auto: gpu=" + gpu + ", driver=" + probe[1] + " -> " + selected);
        return selected;
    }

    private static boolean systemVulkan(Context context) {
        // Vulkan 1.0.3 hardware support, as declared by the OS (the renderer needs only 1.0).
        return context.getPackageManager().hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x400003);
    }

    private static boolean bundledPanvk(Context context, File mali) {
        // Match the native loader's API, page-size and kbase access requirements.
        if (Build.VERSION.SDK_INT < 30 || Os.sysconf(OsConstants._SC_PAGESIZE) != 4096
                || !mali.canRead() || !mali.canWrite()) return false;
        File directory = new File(context.getApplicationInfo().nativeLibraryDir);
        String driver = "libvulkan_panfrost.so";
        for (String name : new String[]{driver, "libadrenotools.so", "libhook_impl.so", "libmain_hook.so"}) {
            File library = new File(directory, name);
            if (!library.isFile() || !library.canRead()) return false;
        }
        return true;
    }

    /** GL_RENDERER and GL_VERSION; empty strings when the probe failed. */
    static String[] gpu(Context context) {
        SharedPreferences cache = context.getSharedPreferences("bioshock2_gpu", Context.MODE_PRIVATE);
        String name = cache.getString("renderer", ""), driver = cache.getString("driver", "");
        // An entry of an older build has no driver: probe again.
        if (!name.isEmpty() && !driver.isEmpty() && Build.FINGERPRINT.equals(cache.getString("fingerprint", "")))
            return new String[]{name, driver};
        String[] probe = probeGles();
        // Retry failed probes next start; invalidate successful probes after an OS/driver update.
        if (!probe[0].isEmpty()) cache.edit().putString("renderer", probe[0]).putString("driver", probe[1])
            .putString("fingerprint", Build.FINGERPRINT).apply();
        return probe;
    }

    private static String[] probeGles() {
        String[] none = {"", ""};
        EGLDisplay display = EGL14.EGL_NO_DISPLAY;
        EGLContext context = EGL14.EGL_NO_CONTEXT;
        EGLSurface surface = EGL14.EGL_NO_SURFACE;
        boolean initialized = false;
        try {
            display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            int[] version = new int[2];
            if (display == EGL14.EGL_NO_DISPLAY || !EGL14.eglInitialize(display, version, 0, version, 1)) return none;
            initialized = true;
            int[] attributes = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE};
            EGLConfig[] configs = new EGLConfig[1];
            int[] count = new int[1];
            if (!EGL14.eglChooseConfig(display, attributes, 0, configs, 0, 1, count, 0) || count[0] == 0) return none;
            context = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
            surface = EGL14.eglCreatePbufferSurface(display, configs[0],
                new int[]{EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE}, 0);
            if (context == EGL14.EGL_NO_CONTEXT || surface == EGL14.EGL_NO_SURFACE
                    || !EGL14.eglMakeCurrent(display, surface, surface, context)) return none;
            String name = GLES20.glGetString(GLES20.GL_RENDERER), driver = GLES20.glGetString(GLES20.GL_VERSION);
            return new String[]{name != null ? name : "", driver != null ? driver : ""};
        } catch (RuntimeException error) {
            android.util.Log.w("BioShock2", "GPU probe: " + error);
            return none;
        } finally {
            if (initialized) {
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                if (surface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, surface);
                if (context != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, context);
                EGL14.eglTerminate(display);
                EGL14.eglReleaseThread();
            }
        }
    }
}
