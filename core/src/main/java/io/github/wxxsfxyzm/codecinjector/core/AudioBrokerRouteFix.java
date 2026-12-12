package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Grab 2 (system_server side): force an AAC→L2HC same-device update onto the connect path.
 *
 * <p>When {@code AudioDeviceBroker.queueOnBluetoothActiveDeviceChanged(data)} sees
 * {@code previousDevice == newDevice} and the device is connected, it posts a config-change
 * (msg 11), whose {@code APM.handleDeviceConfigChange} fails for our vendor format and drops
 * the media stream back to the speaker. A cold connect instead posts
 * {@code postBluetoothDeviceConnectionChange} (msg 46), which succeeds. We redirect the former
 * to the latter while the stack-side mark ({@link A2dpRouteFix#L2HC_SWITCH_PROP}) is set.
 *
 * <p>Everything is reflective and wrapped in PROTECTIVE exception mode: a failure only disables
 * this hook, it can never crash system_server.
 */
public final class AudioBrokerRouteFix {
    private static final String TAG = "CodecInjector";

    /**
     * Single-variable switch for grab 2 (compile-time).
     *
     * Disabled 2026-12-12 together with grab 1: this rewrite never hit in a real
     * successful loop (broker_rewrite=0 across all captures). A2 full-cycle in
     * OutputRebuildProbe is the effective system_server-side fix. Kept as false
     * for rollback; install() short-circuits immediately.
     */
    public static final boolean ROUTE_FIX_SYSTEM_SERVER = false;

    private static final String BROKER = "com.android.server.audio.AudioDeviceBroker";
    private static final String DATA = "com.android.server.audio.AudioDeviceBroker$BtDeviceChangedData";

    private AudioBrokerRouteFix() {}

    static void install(XposedInterface xposed, ClassLoader loader) {
        if (!ROUTE_FIX_SYSTEM_SERVER) return;
        try {
            Class<?> broker = Class.forName(BROKER, false, loader);
            Class<?> dataClass = Class.forName(DATA, false, loader);

            Field prevField = dataClass.getDeclaredField("mPreviousDevice");
            Field newField = dataClass.getDeclaredField("mNewDevice");
            Field infoField = dataClass.getDeclaredField("mInfo");
            prevField.setAccessible(true);
            newField.setAccessible(true);
            infoField.setAccessible(true);

            Method queue = broker.getDeclaredMethod("queueOnBluetoothActiveDeviceChanged", dataClass);
            Method postConn = broker.getDeclaredMethod("postBluetoothDeviceConnectionChange", dataClass);
            postConn.setAccessible(true);

            // Real package is android.media.BluetoothProfileConnectionInfo (confirmed from
            // this device's framework.jar). BtDeviceChangedData(new, prev, info, eventSource).
            Class<?> connInfo = Class.forName(
                    "android.media.BluetoothProfileConnectionInfo", false, loader);
            Constructor<?> dataCtor = dataClass.getDeclaredConstructor(
                    BluetoothDevice.class, BluetoothDevice.class, connInfo, String.class);
            dataCtor.setAccessible(true);

            final Method isA2dp = connInfo.getMethod("getProfile");

            xposed.hook(queue).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object data = chain.getArg(0);
                        Object prev = prevField.get(data);
                        Object next = newField.get(data);
                        // Only same-device updates; grab 1's rewrite already nulls prev, so when
                        // both are enabled this branch is naturally skipped (idempotent).
                        if (!(prev instanceof BluetoothDevice) || !(next instanceof BluetoothDevice)) {
                            return chain.proceed();
                        }
                        if (!prev.equals(next)) return chain.proceed();
                        if (!l2hcMarked()) return chain.proceed();
                        Object info = infoField.get(data);
                        if (!isA2dpProfile(info, isA2dp)) return chain.proceed();

                        // Build (newDevice, null, ...) — the exact shape AOSP uses for the
                        // connect path in this same method (line 912 of AudioDeviceBroker).
                        Object connectData = dataCtor.newInstance(next, null, info, "codecinjector_connect");
                        postConn.invoke(chain.getThisObject(), connectData);
                        Log.w(TAG, "stage=routefix event=broker_rewrite");
                        return null;  // void method; do not call the config-change original
                    });
            Log.w(TAG, "stage=routefix event=broker_installed");
        } catch (Throwable error) {
            Log.e(TAG, "stage=routefix event=broker_error error=" + error.getClass().getSimpleName());
        }
    }

    private static boolean l2hcMarked() {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            Method get = sp.getMethod("get", String.class, String.class);
            String value = (String) get.invoke(null, A2dpRouteFix.L2HC_SWITCH_PROP, "0");
            return "1".equals(value);
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static boolean isA2dpProfile(Object info, Method getProfile) {
        if (info == null) return false;
        try {
            return ((Integer) getProfile.invoke(info)) == BluetoothProfile.A2DP;
        } catch (Throwable ignored) {
            return false;
        }
    }
}
