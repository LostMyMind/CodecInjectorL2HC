package io.github.wxxsfxyzm.codecinjector.core;

import android.content.Context;
import android.media.AudioManager;
import android.media.Spatializer;
import android.os.Handler;
import android.util.Log;

/** The native core in the Bluetooth process (loaded by PortRuntime). */
public final class NativeBridge {
    private static final String TAG = "CodecInjector";

    private static boolean sRequested;
    private static boolean sSystemSpatializer;

    private NativeBridge() {
    }

    private static native void nativeSetSpatial(boolean on);

    private static native void nativeSetYaw(float radians);

    private static native void nativeSetPitch(float radians);

    /**
     * Turns Dolby spatial rendering on or off, as the earbuds' spatial audio switch asks. While the
     * system Spatializer renders the stream (it can on software A2DP with the bt-spatial-zn
     * module), the module's own stage stays bypassed so nothing is spatialized twice; it keeps
     * sending the head pose, which that module forwards to the system Spatializer.
     */
    public static synchronized void setSpatial(boolean on) {
        sRequested = on;
        apply();
    }

    /** Head yaw in radians, AOSP convention (positive = head turned left). */
    public static void setYaw(float radians) {
        nativeSetYaw(radians);
    }

    /** Head pitch in radians (positive = looking up). */
    public static void setPitch(float radians) {
        nativeSetPitch(radians);
    }

    /** Follows the system Spatializer: enabled and available on the current route. */
    static void watchSystemSpatializer(Context context, Handler handler) {
        AudioManager audio = context.getSystemService(AudioManager.class);
        Spatializer spatializer = audio != null ? audio.getSpatializer() : null;
        if (spatializer == null) return;
        Spatializer.OnSpatializerStateChangedListener listener =
                new Spatializer.OnSpatializerStateChangedListener() {
                    @Override public void onSpatializerEnabledChanged(Spatializer s, boolean on) {
                        update(s);
                    }

                    @Override public void onSpatializerAvailableChanged(Spatializer s, boolean on) {
                        update(s);
                    }
                };
        spatializer.addOnSpatializerStateChangedListener(handler::post, listener);
        update(spatializer);
    }

    private static synchronized void update(Spatializer spatializer) {
        boolean active = spatializer.isEnabled() && spatializer.isAvailable();
        if (active == sSystemSpatializer) return;
        sSystemSpatializer = active;
        Log.w(TAG, "stage=spatial event=system_spatializer active=" + active);
        apply();
    }

    private static void apply() {
        nativeSetSpatial(sRequested && !sSystemSpatializer);
    }
}
