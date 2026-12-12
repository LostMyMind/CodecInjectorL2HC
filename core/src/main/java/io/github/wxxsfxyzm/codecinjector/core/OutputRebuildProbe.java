package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothDevice;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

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
 */
public final class OutputRebuildProbe {
    private static final String TAG = "CodecInjector";

    public static final boolean OUTPUT_REBUILD_PROBE = true;
    /** Phase 2 single AVAILABLE -- disabled, superseded by A2. Kept for one-key history. */
    public static final boolean FORCE_L2HC_AVAILABLE = false;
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

    private static Object sLastA2dpAda;
    private static int sLastA2dpCodec;
    private static Method sSetDeviceConnectionState;
    private static final ThreadLocal<Boolean> sInForce = new ThreadLocal<>();

    // A2 reflection cache (all resolved lazily in install()).
    private static Field sBrokerField;         // BtHelper.mDeviceBroker
    private static Field sInventoryField;      // AudioDeviceBroker.mDeviceInventory
    private static Method sMakeUnavailable;    // AudioDeviceInventory.makeA2dpDeviceUnavailableNow
    private static Method sMakeAvailable;      // AudioDeviceInventory.makeA2dpDeviceAvailable
    private static Constructor<?> sBtInfoCtor; // BtDeviceInfo(device, profile, state, musicDevice, audioSystemDevice)

    private OutputRebuildProbe() {}

    static void install(XposedInterface xposed, ClassLoader loader) {
        if (!OUTPUT_REBUILD_PROBE && !FORCE_FULL_CYCLE) return;
        resolveInventoryReflection(loader);
        probeCodecFallback(xposed, loader);
        probeSetDeviceConnectionState(xposed, loader);
        Log.w(TAG, "stage=outprobe event=probe_installed fullcycle=" + FORCE_FULL_CYCLE
                + " inv=" + (sMakeAvailable != null));
    }

    /** Resolve the private inventory state-machine members once, reflectively. */
    private static void resolveInventoryReflection(ClassLoader loader) {
        try {
            Class<?> btHelper = Class.forName(BT_HELPER, false, loader);
            sBrokerField = btHelper.getDeclaredField("mDeviceBroker");
            sBrokerField.setAccessible(true);

            Class<?> broker = Class.forName(BROKER, false, loader);
            sInventoryField = broker.getDeclaredField("mDeviceInventory");
            sInventoryField.setAccessible(true);

            Class<?> inventory = Class.forName(INVENTORY, false, loader);
            sMakeUnavailable = inventory.getDeclaredMethod(
                    "makeA2dpDeviceUnavailableNow", String.class, int.class, boolean.class);
            sMakeUnavailable.setAccessible(true);
            sMakeAvailable = inventory.getDeclaredMethod(
                    "makeA2dpDeviceAvailable",
                    Class.forName(BT_DEVICE_INFO, false, loader), int.class, String.class);
            sMakeAvailable.setAccessible(true);

            Class<?> btInfo = Class.forName(BT_DEVICE_INFO, false, loader);
            sBtInfoCtor = btInfo.getDeclaredConstructor(
                    BluetoothDevice.class, int.class, int.class, int.class, int.class);
            sBtInfoCtor.setAccessible(true);
            Log.w(TAG, "stage=outfix event=inventory_reflection_ok");
        } catch (Throwable error) {
            Log.e(TAG, "stage=outfix event=inventory_reflection_error error="
                    + error.getClass().getSimpleName() + " msg=" + error.getMessage());
        }
    }

    /** Log the codec BtHelper resolves for A2DP; on AAC->L2HC run the A2 full cycle. */
    private static void probeCodecFallback(XposedInterface xposed, ClassLoader loader) {
        try {
            Class<?> btHelper = Class.forName(BT_HELPER, false, loader);
            Method method = btHelper.getDeclaredMethod(
                    "getCodecWithFallback", BluetoothDevice.class, int.class,
                    boolean.class, String.class);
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
        try {
            Class<?> audioSystem = Class.forName(AUDIO_SYSTEM, false, loader);
            Class<?> ada = Class.forName("android.media.AudioDeviceAttributes", false, loader);
            Method method = audioSystem.getDeclaredMethod(
                    "setDeviceConnectionState", ada, int.class, int.class, boolean.class);
            sSetDeviceConnectionState = method;
            xposed.hook(method).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object result = chain.proceed();
                        try {
                            int state = (Integer) chain.getArg(1);
                            int codec = (Integer) chain.getArg(2);
                            Object device = chain.getArg(0);
                            String dev = device == null ? "null" : String.valueOf(device);
                            if (state == 1 && dev.contains("bt_a2dp")) {
                                sLastA2dpAda = device;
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
