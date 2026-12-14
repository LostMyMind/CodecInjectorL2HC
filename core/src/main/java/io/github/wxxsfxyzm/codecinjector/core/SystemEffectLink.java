package io.github.wxxsfxyzm.codecinjector.core;

import android.app.ActivityThread;
import android.app.BroadcastOptions;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioManager;
import android.media.audiofx.AudioEffectCenter;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemProperties;
import android.util.Log;
import java.lang.reflect.Method;

/**
 * Links the earbuds' spatial audio setting to HyperOS' sound effect for the Bluetooth route: on
 * selects Dolby, so the system Spatializer renders; off selects original sound. Galaxy Buds use
 * their manager's 360 audio switch, AirPods the mode on HyperOS' AirPods page. HyperOS keeps one
 * effect for all Bluetooth devices, so each device's setting is applied again when its stream is
 * configured.
 * <p>
 * Only when the system Spatializer can render to the device (the spatializer-zn module, see
 * SystemSpatializer). Without it the sound effect stays the user's: the module's own Dolby stage
 * renders, as before the module existed.
 * <p>
 * The Bluetooth process sends the setting; system server, where HyperOS' AudioEffectCenter runs
 * with the permissions it needs, applies it while Bluetooth A2DP is the media route.
 */
public final class SystemEffectLink {
    public static final String ACTION = "io.github.wxxsfxyzm.codecinjector.action.SYSTEM_EFFECT";
    public static final String EXTRA_SPATIAL = "spatial";
    private static final String TAG = "CodecInjector";
    private static final String SYSTEM_SERVER = "android";

    private SystemEffectLink() {
    }

    /** Bluetooth process: the spatial audio setting of the active device, whose address is given. */
    public static void send(Context context, boolean spatial, String address) {
        try {
            if (!SystemSpatializer.canRender(address)) {
                Log.w(TAG, "stage=effect_link event=skipped reason=no_system_spatializer");
                return;
            }
        } catch (Throwable error) {
            Log.e(TAG, "stage=effect_link event=skipped error=" + error);
            return;
        }
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        context.sendBroadcast(new Intent(ACTION).setPackage(SYSTEM_SERVER)
                .putExtra(EXTRA_SPATIAL, spatial), null, options.toBundle());
    }

    /** System server: waits for boot, then follows the switch. */
    public static void startInSystemServer() {
        HandlerThread thread = new HandlerThread("CodecInjectorEffectLink");
        thread.start();
        Handler handler = new Handler(thread.getLooper());
        handler.post(new Runnable() {
            int attempts;

            @Override public void run() {
                try {
                    Context context = systemContext();
                    if (context == null || !"1".equals(SystemProperties.get("sys.boot_completed"))) {
                        if (++attempts < 600) handler.postDelayed(this, 1000);
                        return;
                    }
                    register(context, handler);
                } catch (Throwable error) {  // never take system server down
                    Log.e(TAG, "stage=effect_link register_failed " + error);
                }
            }
        });
    }

    // getSystemContext() returns the package-private android.app.ContextImpl: call it reflectively
    // and keep the result as a Context, so no code here references ContextImpl (IllegalAccessError).
    private static Context systemContext() throws ReflectiveOperationException {
        ActivityThread thread = ActivityThread.currentActivityThread();
        if (thread == null) return null;
        return (Context) ActivityThread.class.getMethod("getSystemContext").invoke(thread);
    }

    private static Handler linkHandler;

    private static void register(Context context, Handler handler) {
        linkHandler = handler;
        context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                try {
                    if (!PortRuntime.BLUETOOTH.equals(getSentFromPackage())) {
                        Log.w(TAG, "stage=effect_link rejected_sender=" + getSentFromPackage());
                        return;
                    }
                    apply(context, intent.getBooleanExtra(EXTRA_SPATIAL, false));
                } catch (Throwable error) {  // never take system server down
                    Log.e(TAG, "stage=effect_link error=" + error);
                }
            }
        }, new IntentFilter(ACTION), null, handler, Context.RECEIVER_EXPORTED);
        Log.w(TAG, "stage=effect_link event=registered");
    }

    private static final long CONFIRM_DELAY_MS = 500;

    /**
     * HyperOS enables the Spatializer when Dolby is selected, but decides it from the presenter's
     * state while the switch is still in progress: it may see Dolby inactive and leave the
     * Spatializer off until a later device event (seen with AirPods: 7 s). Selecting Dolby once
     * more, after the switch has settled, lets it decide again.
     */
    private static void confirmSpatializer(Context context) {
        try {
            AudioManager audio = context.getSystemService(AudioManager.class);
            if (audio == null || !audio.isBluetoothA2dpOn()) return;
            if (audio.getSpatializer().isEnabled()) return;
            AudioEffectCenter center = AudioEffectCenter.getInstance(context);
            if (!"dolby".equals(center.getActiveEffect())) return;
            center.setEffectActive("dolby", true);
            Log.w(TAG, "stage=effect_link event=reapplied spatializer_enabled="
                    + audio.getSpatializer().isEnabled());
        } catch (Throwable error) {  // never take system server down
            Log.e(TAG, "stage=effect_link event=confirm_failed error=" + error);
        }
    }

    /** AudioEffectCenter.getActiveEffect() with no effect (original sound). */
    private static final String NONE = "none";

    private static void apply(Context context, boolean spatial) {
        AudioManager audio = context.getSystemService(AudioManager.class);
        // AudioEffectCenter saves the effect for the current route: only act on Bluetooth.
        if (audio == null || !audio.isBluetoothA2dpOn()) {
            Log.w(TAG, "stage=effect_link event=skipped reason=not_bluetooth spatial=" + spatial);
            return;
        }
        try {
            AudioEffectCenter center = AudioEffectCenter.getInstance(context);
            String before = String.valueOf(center.getActiveEffect());
            String target = spatial ? "dolby" : NONE;
            if (target.equals(before)) {
                Log.w(TAG, "stage=effect_link event=unchanged effect=" + before);
                return;
            }
            // On selects Dolby. Off selects "none" (original sound): AudioEffectCenter maps
            // ("none", any) to setEffectDeactivate(). Switching Dolby off instead would fall back
            // to MiSound, and ("misound", false) means Dolby: the two are each other's opposite.
            center.setEffectActive(target, true);
            Log.w(TAG, "stage=effect_link event=applied spatial=" + spatial + " before=" + before
                    + " after=" + center.getActiveEffect());
            if (spatial && linkHandler != null) {
                linkHandler.postDelayed(() -> confirmSpatializer(context), CONFIRM_DELAY_MS);
            }
        } catch (Throwable error) {
            Log.e(TAG, "stage=effect_link error=" + error);
        }
    }
}
