package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.ActivityThread;
import android.bluetooth.BluetoothAdapter;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;

/**
 * The sound effect buttons of HyperOS' Security app (the video toolbox floating window: Dolby,
 * surround, immersive sound). While SSC is active the Galaxy Buds manager's 360 audio switch owns
 * the sound effect (see SoundEffectEntry), so in the Security app's processes:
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
    private static final String CENTER = "android.media.audiofx.AudioEffectCenter";
    private static volatile boolean active;
    private static Handler handler;

    private SecurityEffectGuard() {
    }

    static void install(XposedInterface xposed, ClassLoader loader) throws ReflectiveOperationException {
        Class<?> center = Class.forName(CENTER, false, loader);
        Method available = center.getMethod("isEffectAvailable", String.class);
        Method set = center.getMethod("setEffectActive", String.class, boolean.class);
        xposed.hook(available).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> active ? Boolean.FALSE : chain.proceed());
        xposed.hook(set).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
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
    }

    private static void register(Context context) {
        IntentFilter filter = new IntentFilter();
        // BluetoothA2dp.ACTION_CODEC_CONFIG_CHANGED and ACTION_ACTIVE_DEVICE_CHANGED (hidden).
        filter.addAction("android.bluetooth.a2dp.profile.action.CODEC_CONFIG_CHANGED");
        filter.addAction("android.bluetooth.a2dp.profile.action.ACTIVE_DEVICE_CHANGED");
        filter.addAction("android.bluetooth.a2dp.profile.action.CONNECTION_STATE_CHANGED");
        filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
        context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                refresh(context);
            }
        }, filter, null, handler, Context.RECEIVER_NOT_EXPORTED);
        refresh(context);
    }

    private static void refresh(Context context) {
        handler.post(() -> {
            try {
                boolean now = SscActive.query(context, () -> refresh(context));
                if (now != active) Log.w(TAG, "stage=effect_guard event=state buds_effects=" + now);
                active = now;
            } catch (Throwable error) {
                Log.e(TAG, "stage=effect_guard event=refresh_failed error=" + error);
            }
        });
    }
}
