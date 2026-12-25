package org.bioshock2.port;

import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.Display;

/** Per-profile Vulkan diagnostics, set before nativeStart creates the renderer. */
final class RenderStartupSettings {
    private RenderStartupSettings() {}
    /** Peak brightness in nits of a display that takes HDR10, else 0 (then the HDR output is neither offered nor started). */
    static int hdrPeak(Display display) {
        Display.HdrCapabilities caps = display == null ? null : display.getHdrCapabilities();
        if (caps == null) return 0;
        for (int type : caps.getSupportedHdrTypes())
            if (type == Display.HdrCapabilities.HDR_TYPE_HDR10) {
                int peak = Math.round(caps.getDesiredMaxLuminance());
                return peak >= 300 && peak <= 10000 ? peak : 540;
            }
        return 0;
    }
    static int apply(PortPreferences prefs, Display display) {
        boolean warmup = true;
        try {
            Os.setenv("BIOSHOCK_R10_PIPE_WARMUP", warmup ? "1" : "0", true);
            Os.setenv("BIOSHOCK_R10_SHADOW_DETAIL", prefs.getBoolean("shadowDetail", false) ? "1" : "0", true);
            int peak = hdrPeak(display);
            boolean output = peak > 0 && prefs.getBoolean("hdrOutput", false) && prefs.getBoolean("hdr", true);
            Os.setenv("BIOSHOCK_HDR_OUTPUT", output ? "1" : "0", true);
            if (peak > 0) Os.setenv("BIOSHOCK_HDR_PEAK", Integer.toString(peak), true);
            Log.i("BioShock2", "[settings-pipeline] warmup=" + warmup + " hdrOutput=" + output + " displayPeak=" + peak);
            return 0;
        } catch (ErrnoException error) {
            Log.i("BioShock2", "[settings-pipeline] " + error.getMessage());
            return error.errno;
        }
    }
}
