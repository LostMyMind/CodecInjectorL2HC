package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.ActivityThread;
import android.bluetooth.BluetoothAdapter;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.audiofx.AudioEffectCenter;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;

/**
 * The sound effect buttons of HyperOS' Security app (the video toolbox floating window: Dolby,
 * surround, immersive sound). While the Galaxy Buds own the sound effect (SSC with the system
 * Spatializer, see SscActive), their manager's 360 audio switch is the control, so in the
 * Security app's processes:
 * <ul>
 *   <li>AudioEffectCenter.isEffectAvailable reports every effect unavailable, which greys the
 *       buttons out (the toolbox enables each button from it);</li>
 *   <li>AudioEffectCenter.setEffectActive is ignored, in case a path skips that check.</li>
 * </ul>
 * Both are HyperOS framework methods (not obfuscated), hooked only in this app. The SSC state is
 * cached and refreshed on Bluetooth events, so the hooks never block on a binder call.
 */
final class SecurityEffectGuard {
    static final String PACKAGE = "com.miui.securitycenter";
    private static final String TAG = "CodecInjectorSecurity";
    private static volatile boolean active;
    private static Handler handler;

    private SecurityEffectGuard() {
    }

    static boolean active() {
        return active;
    }

    static void install(XposedInterface xposed, String apkPath, ClassLoader loader)
            throws ReflectiveOperationException {
        Method available = AudioEffectCenter.class.getMethod("isEffectAvailable", String.class);
        Method set = AudioEffectCenter.class.getMethod("setEffectActive", String.class, boolean.class);
        xposed.hook(available).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> active ? Boolean.FALSE : chain.proceed());
        xposed.hook(set).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    // A switch is rare: answer it from the current state, not only the cache.
                    Context context = ActivityThread.currentApplication();
                    if (context != null) {
                        try {
                            active = SscActive.query(context, null);
                        } catch (Throwable error) {
                            Log.e(TAG, "stage=effect_guard event=query_failed error=" + error);
                        }
                    }
                    if (!active) return chain.proceed();
                    Log.w(TAG, "stage=effect_guard event=blocked effect=" + chain.getArg(0)
                            + " active=" + chain.getArg(1));
                    return null;
                });
        HandlerThread thread = new HandlerThread("CodecInjectorSecurity");
        thread.start();
        handler = new Handler(thread.getLooper());
        handler.post(new Runnable() {
            int attempts;

            @Override public void run() {
                Context context = ActivityThread.currentApplication();
                if (context == null) {
                    if (++attempts < 120) handler.postDelayed(this, 250);
                    return;
                }
                register(context);
            }
        });
        Log.w(TAG, "stage=effect_guard event=installed");
        try {
            SecurityBudsPanel.install(xposed, apkPath, loader);
        } catch (Throwable error) {
            Log.e(TAG, "stage=buds_panel error=" + error);
        }
    }

    private static void register(Context context) {
        IntentFilter filter = new IntentFilter();
        // BluetoothA2dp.ACTION_CODEC_CONFIG_CHANGED and ACTION_ACTIVE_DEVICE_CHANGED (hidden).
        // Exported: these are protected broadcasts sent by the Bluetooth uid, which a
        // not-exported receiver of another uid never gets; only the system can send them.
        filter.addAction("android.bluetooth.a2dp.profile.action.CODEC_CONFIG_CHANGED");
        filter.addAction("android.bluetooth.a2dp.profile.action.ACTIVE_DEVICE_CHANGED");
        filter.addAction("android.bluetooth.a2dp.profile.action.CONNECTION_STATE_CHANGED");
        filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
        context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                refresh(context);
            }
        }, filter, null, handler, Context.RECEIVER_EXPORTED);
        refresh(context);
    }

    private static void refresh(Context context) {
        handler.post(() -> {
            try {
                boolean now = SscActive.query(context, () -> refresh(context));
                if (now != active) Log.w(TAG, "stage=effect_guard event=state buds_effects=" + now);
                active = now;
                if (now) SecurityBudsPanel.onOwned(context, handler);
            } catch (Throwable error) {
                Log.e(TAG, "stage=effect_guard event=refresh_failed error=" + error);
            }
        });
    }
}
