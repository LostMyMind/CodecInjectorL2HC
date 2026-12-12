package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothDevice;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.matchers.MethodMatcher;

/**
 * Direction A2 (see docs/direction-a2-full-cycle-plan.md): rebuild the A2DP output for L2HC
 * with a state-consistent unavailable(AAC) -> available(L2HC) cycle.
 *
 * <p>Phase 1 logs proved the AAC->L2HC switch gets getCodecWithFallback(L2HC) but NO APM
 * AVAILABLE with L2HC, so AudioFlinger never opens the a2dp output / bluetooth patch and the
 * media player falls back to the speaker (deviceIds [3]). Phase 2 (a lone AVAILABLE) failed
 * because the device stays AVAILABLE from AAC, so the repeat is a no-op. A2 first removes the
 * device consistently from AudioDeviceInventory + APM, then re-adds it with the L2HC codec --
 * exactly the two private inventory methods a healthy cold L2HC connect uses.
 *
 * <p>Gate is runtime codec only (last A2DP AVAILABLE was AAC, this fallback is L2HC); no device
 * whitelist. Runs on the BrokerHandler thread (getCodecWithFallback's thread). Re-entrancy
 * guarded. Never touches the physical link. Compile-time switches:
 * {@link #OUTPUT_REBUILD_PROBE} (logs), {@link #FORCE_FULL_CYCLE} (the A2 fix).
 *
 * <p>All four target methods (the three services.jar members plus the framework.jar APM gate)
 * are resolved by DexKit feature match first (declaring class + parameter types, with return
 * type where available; no method-name dependency), with the original exact-signature
 * reflection as fallback. See {@link SystemServerDexKit}.
 */
public final class OutputRebuildProbe {
    private static final String TAG = "CodecInjector";

    public static final boolean OUTPUT_REBUILD_PROBE = true;
    /** A2 full cycle switch. Flip to false to fully disable the fix (probe still logs). */
    public static final boolean FORCE_FULL_CYCLE = true;

    private static final int CODEC_L2HC = 0x7f000000;
    private static final int CODEC_AAC = 0x4000000;
    private static final int A2DP_PROFILE = 2;
    private static final int DEVICE_OUT_BLUETOOTH_A2DP = 128;

    private static final String BT_HELPER = "com.android.server.audio.BtHelper";
    private static final String AUDIO_SYSTEM = "android.media.AudioSystem";
    private static final String BROKER = "com.android.server.audio.AudioDeviceBroker";
    private static final String INVENTORY = "com.android.server.audio.AudioDeviceInventory";
    private static final String BT_DEVICE_INFO = "com.android.server.audio.AudioDeviceBroker$BtDeviceInfo";

    private static int sLastA2dpCodec;
    private static final ThreadLocal<Boolean> sInForce = new ThreadLocal<>();

    // A2 reflection cache (all resolved lazily in install()).
    private static Field sBrokerField;         // BtHelper.mDeviceBroker
    private static Field sInventoryField;      // AudioDeviceBroker.mDeviceInventory
    private static Method sMakeUnavailable;    // AudioDeviceInventory.makeA2dpDeviceUnavailableNow
    private static Method sMakeAvailable;      // AudioDeviceInventory.makeA2dpDeviceAvailable
    private static Method sGetCodecWithFallback; // BtHelper.getCodecWithFallback (A2 trigger)
    private static Method sSetDeviceConnectionState; // AudioSystem.setDeviceConnectionState (A2 gate)
    private static Constructor<?> sBtInfoCtor; // BtDeviceInfo(device, profile, state, musicDevice, audioSystemDevice)

    private OutputRebuildProbe() {}

    static void install(XposedInterface xposed, ClassLoader loader) {
        if (!OUTPUT_REBUILD_PROBE && !FORCE_FULL_CYCLE) return;
        resolveInventoryReflection(loader);
        probeCodecFallback(xposed);
        probeSetDeviceConnectionState(xposed, loader);
        Log.w(TAG, "stage=outprobe event=probe_installed fullcycle=" + FORCE_FULL_CYCLE
                + " inv=" + (sMakeAvailable != null)
                + " trigger=" + (sGetCodecWithFallback != null)
                + " apm=" + (sSetDeviceConnectionState != null));
    }

    /**
     * Resolve the private inventory state-machine members once.
     *
     * <p>DexKit runs first, with no method-name dependency: a ROM that renames these private
     * methods while keeping their source behaviour still gets the A2 fix. Exact signatures are
     * kept as fallback for a DexKit load/scan failure or an ambiguous feature match.
     */
    private static void resolveInventoryReflection(ClassLoader loader) {
        Class<?> btHelper;
        Class<?> broker;
        Class<?> inventory;
        Class<?> btInfo;
        try {
            btHelper = Class.forName(BT_HELPER, false, loader);
            sBrokerField = btHelper.getDeclaredField("mDeviceBroker");
            sBrokerField.setAccessible(true);

            broker = Class.forName(BROKER, false, loader);
            sInventoryField = broker.getDeclaredField("mDeviceInventory");
            sInventoryField.setAccessible(true);

            inventory = Class.forName(INVENTORY, false, loader);
            btInfo = Class.forName(BT_DEVICE_INFO, false, loader);
            sBtInfoCtor = btInfo.getDeclaredConstructor(
                    BluetoothDevice.class, int.class, int.class, int.class, int.class);
            sBtInfoCtor.setAccessible(true);
        } catch (Throwable error) {
            Log.e(TAG, "stage=outfix event=inventory_bootstrap_error error="
                    + error.getClass().getSimpleName() + " msg=" + error.getMessage());
            return;
        }

        boolean dexHit = false;
        DexKitBridge bridge = SystemServerDexKit.openServices();
        if (bridge != null) {
            try {
                sMakeUnavailable = SystemServerDexKit.findSingle(bridge,
                        MethodMatcher.create()
                                .declaredClass(INVENTORY)
                                .returnType("void")
                                .paramTypes("java.lang.String", "int", "boolean"),
                        loader, "inventory_unavailable");
                sMakeAvailable = SystemServerDexKit.findSingle(bridge,
                        MethodMatcher.create()
                                .declaredClass(INVENTORY)
                                .returnType("void")
                                .paramTypes(BT_DEVICE_INFO, "int", "java.lang.String"),
                        loader, "inventory_available");
                sGetCodecWithFallback = SystemServerDexKit.findSingle(bridge,
                        MethodMatcher.create()
                                .declaredClass(BT_HELPER)
                                .returnType("android.util.Pair")
                                .paramTypes("android.bluetooth.BluetoothDevice",
                                        "int", "boolean", "java.lang.String"),
                        loader, "codec_fallback");
                dexHit = sMakeUnavailable != null || sMakeAvailable != null
                        || sGetCodecWithFallback != null;
            } catch (Throwable error) {
                Log.e(TAG, "stage=outfix event=dex_lookup_error error="
                        + error.getClass().getSimpleName() + " msg=" + error.getMessage());
            } finally {
                try {
                    bridge.close();
                } catch (Throwable ignored) {
                    // best effort; the bridge is process-local and short-lived
                }
            }
        }

        if (sMakeUnavailable == null) {
            try {
                sMakeUnavailable = inventory.getDeclaredMethod(
                        "makeA2dpDeviceUnavailableNow", String.class, int.class, boolean.class);
                sMakeUnavailable.setAccessible(true);
            } catch (Throwable error) {
                Log.e(TAG, "stage=outfix event=exact_unavailable_failed error="
                        + error.getClass().getSimpleName());
            }
        }
        if (sMakeAvailable == null) {
            try {
                sMakeAvailable = inventory.getDeclaredMethod(
                        "makeA2dpDeviceAvailable", btInfo, int.class, String.class);
                sMakeAvailable.setAccessible(true);
            } catch (Throwable error) {
                Log.e(TAG, "stage=outfix event=exact_available_failed error="
                        + error.getClass().getSimpleName());
            }
        }
        if (sGetCodecWithFallback == null) {
            try {
                sGetCodecWithFallback = btHelper.getDeclaredMethod(
                        "getCodecWithFallback", BluetoothDevice.class, int.class,
                        boolean.class, String.class);
                sGetCodecWithFallback.setAccessible(true);
            } catch (Throwable error) {
                Log.e(TAG, "stage=outfix event=exact_fallback_failed error="
                        + error.getClass().getSimpleName());
            }
        }

        if (sMakeUnavailable != null && sMakeAvailable != null
                && sGetCodecWithFallback != null && sBtInfoCtor != null) {
            Log.w(TAG, "stage=outfix event=inventory_reflection_ok dex=" + dexHit);
        } else {
            Log.e(TAG, "stage=outfix event=inventory_reflection_incomplete dex=" + dexHit
                    + " unavail=" + (sMakeUnavailable != null)
                    + " avail=" + (sMakeAvailable != null)
                    + " fallback=" + (sGetCodecWithFallback != null)
                    + " ctor=" + (sBtInfoCtor != null));
        }
    }

    /** Log the codec BtHelper resolves for A2DP; on AAC->L2HC run the A2 full cycle. */
    private static void probeCodecFallback(XposedInterface xposed) {
        Method method = sGetCodecWithFallback;
        if (method == null) {
            Log.e(TAG, "stage=outprobe event=codec_fallback_no_method");
            return;
        }
        try {
            xposed.hook(method).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object result = chain.proceed();
                        try {
                            int profile = (Integer) chain.getArg(1);
                            if (profile != A2DP_PROFILE) return result;
                            int codec = 0;
                            if (result != null) {
                                Object first = android.util.Pair.class.cast(result).first;
                                if (first instanceof Integer) codec = (Integer) first;
                            }
                            String src = String.valueOf(chain.getArg(3));
                            Log.w(TAG, "stage=outprobe event=codec_fallback"
                                    + " codec=0x" + Integer.toHexString(codec)
                                    + " src=" + src);
                            if (FORCE_FULL_CYCLE && codec == CODEC_L2HC
                                    && sLastA2dpCodec == CODEC_AAC
                                    && !Boolean.TRUE.equals(sInForce.get())) {
                                fullCycle((BluetoothDevice) chain.getArg(0), chain.getThisObject());
                            }
                        } catch (Throwable ignored) {
                            // must never affect the caller
                        }
                        return result;
                    });
            Log.w(TAG, "stage=outprobe event=codec_fallback_installed");
        } catch (Throwable error) {
            Log.e(TAG, "stage=outprobe event=codec_fallback_error error="
                    + error.getClass().getSimpleName());
        }
    }

    /** Log setDeviceConnectionState; cache the most recent A2DP AVAILABLE and its codec. */
    private static void probeSetDeviceConnectionState(XposedInterface xposed, ClassLoader loader) {
        DexKitBridge framework = SystemServerDexKit.openFramework();
        if (framework != null) {
            try {
                // No method name: survive a framework rename as long as the signature is stable.
                sSetDeviceConnectionState = SystemServerDexKit.findSingle(framework,
                        MethodMatcher.create()
                                .declaredClass(AUDIO_SYSTEM)
                                .paramTypes("android.media.AudioDeviceAttributes",
                                        "int", "int", "boolean"),
                        loader, "apm_set_state");
            } catch (Throwable error) {
                Log.e(TAG, "stage=outprobe event=apm_dex_lookup_error error="
                        + error.getClass().getSimpleName());
            } finally {
                try {
                    framework.close();
                } catch (Throwable ignored) {
                    // best effort
                }
            }
        }
        if (sSetDeviceConnectionState == null) {
            try {
                Class<?> audioSystem = Class.forName(AUDIO_SYSTEM, false, loader);
                Class<?> ada = Class.forName("android.media.AudioDeviceAttributes", false, loader);
                sSetDeviceConnectionState = audioSystem.getDeclaredMethod(
                        "setDeviceConnectionState", ada, int.class, int.class, boolean.class);
                sSetDeviceConnectionState.setAccessible(true);
            } catch (Throwable error) {
                Log.e(TAG, "stage=outprobe event=apm_exact_failed error="
                        + error.getClass().getSimpleName());
            }
        }
        Method method = sSetDeviceConnectionState;
        if (method == null) {
            Log.e(TAG, "stage=outprobe event=set_apm_state_no_method");
            return;
        }
        try {
            xposed.hook(method).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object result = chain.proceed();
                        try {
                            int state = (Integer) chain.getArg(1);
                            int codec = (Integer) chain.getArg(2);
                            Object device = chain.getArg(0);
                            String dev = device == null ? "null" : String.valueOf(device);
                            if (state == 1 && dev.contains("bt_a2dp")) {
                                sLastA2dpCodec = codec;
                            }
                            Log.w(TAG, "stage=outprobe event=set_apm_state"
                                    + " state=" + state
                                    + " codec=0x" + Integer.toHexString(codec)
                                    + " dev=" + dev);
                        } catch (Throwable ignored) {
                            // must never affect the caller
                        }
                        return result;
                    });
            Log.w(TAG, "stage=outprobe event=set_apm_state_installed");
        } catch (Throwable error) {
            Log.e(TAG, "stage=outprobe event=set_apm_state_error error="
                    + error.getClass().getSimpleName());
        }
    }

    /**
     * A2: remove A2DP consistently (APM DISCONNECT + inventory sets cleared) then re-add with
     * the L2HC codec (APM AVAILABLE + inventory sets re-added + a2dp output/patch built).
     */
    private static void fullCycle(BluetoothDevice device, Object btHelperThis) {
        if (sMakeUnavailable == null || sMakeAvailable == null || sBtInfoCtor == null) return;
        sInForce.set(Boolean.TRUE);
        try {
            Object broker = sBrokerField.get(btHelperThis);
            Object inventory = sInventoryField.get(broker);
            String address = device.getAddress();

            sMakeUnavailable.invoke(inventory, address, CODEC_AAC, false);
            Log.w(TAG, "stage=outfix event=unavailable codec=0x" + Integer.toHexString(CODEC_AAC));

            Object btInfo = sBtInfoCtor.newInstance(
                    device, A2DP_PROFILE, 2 /* STATE_CONNECTED */, 0, DEVICE_OUT_BLUETOOTH_A2DP);
            sMakeAvailable.invoke(inventory, btInfo, CODEC_L2HC, "codecinjector_a2");
            Log.w(TAG, "stage=outfix event=available_l2hc codec=0x" + Integer.toHexString(CODEC_L2HC));

            sLastA2dpCodec = CODEC_L2HC; // de-dup: repeated fallback(L2HC) won't replay
        } catch (Throwable error) {
            Log.e(TAG, "stage=outfix event=cycle_error error=" + error.getClass().getSimpleName()
                    + " msg=" + error.getMessage());
        } finally {
            sInForce.remove();
        }
    }
}
