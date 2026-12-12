package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;
import java.util.List;

/**
 * Grab 1 (stack side): make AAC→L2HC reconfiguration travel the framework's *connect* path
 * instead of the failing *config-change* path.
 *
 * <p>Mechanism (see docs/route-fix-teardown-and-build.md §2.2):
 * <ol>
 *   <li>{@link #markL2hcSwitch()} is called from the {@code codecConfigUpdated} hook right before
 *       {@code chain.proceed()}, when the new codec is ours (L2HC) and it actually changed.
 *       A ThreadLocal is used because the downstream call happens synchronously on the same
 *       binder thread, and other threads must not see the mark.</li>
 *   <li>{@link #HOOK_B} rewrites {@code AudioManager.handleBluetoothActiveDeviceChanged(prev, new,
 *       info)} to pass {@code prev == null} while the mark is set, so AudioDeviceBroker takes
 *       {@code postBluetoothDeviceConnectionChange} (the same path a cold L2HC connect takes and
 *       that is proven to work) rather than {@code postBluetoothDeviceConfigChange} (which fails
 *       with {@code APM handleDeviceConfigChange} for our vendor format).</li>
 * </ol>
 *
 * <p>Only Java arguments are changed. The native datapath / physical link is untouched, so this
 * never restarts Bluetooth. No device whitelist: the gate is the runtime codec identity.
 */
public final class A2dpRouteFix {
    private static final String TAG = "CodecInjector";

    /**
     * Single-variable switch for grab 1 (compile-time).
     *
     * Disabled 2026-12-12: this pre-A2 route rewrite never participated in a successful
     * closed loop (hookA_hit/hookB_rewrite only during the earlier debugging window,
     * broker_rewrite never hit). The A2 full-cycle fix in OutputRebuildProbe solves the
     * same problem independently in system_server. Kept as false for easy rollback;
     * mark/clear/install all short-circuit when false (no property writes, no hooks).
     */
    public static final boolean ROUTE_FIX_STACK_SIDE = false;

    private static final ThreadLocal<Boolean> s_l2hcSwitch = new ThreadLocal<>();

    private A2dpRouteFix() {}

    /** Property read by grab 2 (system_server) to know this config-change is an L2HC switch.
     *  No "persist." prefix: it is cleared on reboot and only valid within the proceed() window. */
    public static final String L2HC_SWITCH_PROP = "codecinjector.l2hc_switch";

    /** Called by the codecConfigUpdated hook before proceed() when codec became L2HC. */
    public static void markL2hcSwitch() {
        if (!ROUTE_FIX_STACK_SIDE) return;
        s_l2hcSwitch.set(Boolean.TRUE);
        setProp("1");
        Log.w(TAG, "stage=routefix event=hookA_hit");
    }

    /** Called by the same hook in a finally block, on the same thread. */
    public static void clearL2hcSwitch() {
        s_l2hcSwitch.remove();
        setProp("0");
    }

    private static void setProp(String value) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            sp.getMethod("set", String.class, String.class).invoke(null, L2HC_SWITCH_PROP, value);
        } catch (Throwable ignored) {
            // Property write is best-effort; grab 1's ThreadLocal rewrite still works alone.
        }
    }

    /** Install the AudioManager hook. Called once in the com.android.bluetooth process. */
    static void install(XposedInterface xposed, ClassLoader loader) {
        if (!ROUTE_FIX_STACK_SIDE) return;
        try {
            Class<?> audioManager = Class.forName("android.media.AudioManager", false, loader);
            // Real package is android.media.BluetoothProfileConnectionInfo (confirmed by
            // decompiling this device's framework.jar: AudioManager.java:4106).
            Class<?> connInfo = Class.forName(
                    "android.media.BluetoothProfileConnectionInfo", false, loader);
            Method method = audioManager.getDeclaredMethod(
                    "handleBluetoothActiveDeviceChanged",
                    BluetoothDevice.class, BluetoothDevice.class, connInfo);
            if (method == null) {
                Log.e(TAG, "stage=routefix event=hookB_method_missing");
                return;
            }
            xposed.hook(method).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        if (!Boolean.TRUE.equals(s_l2hcSwitch.get())) return chain.proceed();
                        // Real signature is (newDevice, previousDevice, info) — new FIRST
                        // (AudioService.java:8005). Do not swap: setting arg0 null means disconnect.
                        BluetoothDevice newDevice = (BluetoothDevice) chain.getArg(0);
                        BluetoothDevice previousDevice = (BluetoothDevice) chain.getArg(1);
                        if (newDevice == null || previousDevice == null
                                || !newDevice.equals(previousDevice)) return chain.proceed();
                        // Only rewrite A2DP profile changes; leave SCO / LE Audio alone.
                        Object info = chain.getArg(2);
                        if (!isA2dp(info)) return chain.proceed();
                        List<Object> mutable = new java.util.ArrayList<>(chain.getArgs());
                        mutable.set(1, null);  // previousDevice = null -> (new, null) -> connect state=2
                        Log.w(TAG, "stage=routefix event=hookB_rewrite");
                        return chain.proceed(mutable.toArray());
                    });
            Log.w(TAG, "stage=routefix event=hookB_installed");
        } catch (Throwable error) {
            Log.e(TAG, "stage=routefix event=hookB_error error=" + error.getClass().getSimpleName());
        }
    }

    private static boolean isA2dp(Object connectionInfo) {
        if (connectionInfo == null) return false;
        try {
            Method getProfile = connectionInfo.getClass().getMethod("getProfile");
            int profile = (Integer) getProfile.invoke(connectionInfo);
            return profile == BluetoothProfile.A2DP;
        } catch (Throwable ignored) {
            // If the profile cannot be read, do not rewrite (fail safe).
            return false;
        }
    }
}
