package io.github.wxxsfxyzm.codecinjector.core;

import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothDevice;
import android.content.Context;
import android.os.Handler;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import java.lang.reflect.Method;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * What a codec feature gets in the Bluetooth process: the application context, a main-thread
 * handler, the A2DP service, and A2DP connection / codec callbacks.
 * <p>
 * The A2DP connection and codec broadcasts are not delivered to receivers registered in the
 * Bluetooth process itself, so A2dpService's own callbacks are hooked once here.
 */
public final class BluetoothHost {
    /** A2DP connection state from the native stack (BluetoothProfile.STATE_*), before it is handled. */
    public interface ConnectionListener {
        void onConnectionState(BluetoothDevice device, int state);
    }

    /** Codec configuration of a device, after the service handled it. */
    public interface CodecListener {
        void onCodecConfig(BluetoothDevice device, BluetoothCodecStatus status);
    }

    private static final String TAG = "CodecInjector";
    public final XposedInterface xposed;
    public final Context context;
    public final Handler handler;
    public final ClassLoader classLoader;
    private final List<CodecInfo> codecs;
    private final List<ConnectionListener> connectionListeners = new CopyOnWriteArrayList<>();
    private final List<CodecListener> codecListeners = new CopyOnWriteArrayList<>();

    BluetoothHost(XposedInterface xposed, Context context, Handler handler, ClassLoader classLoader,
            List<CodecInfo> codecs) {
        this.xposed = xposed;
        this.context = context;
        this.handler = handler;
        this.classLoader = classLoader;
        this.codecs = codecs;
        installCallbacks();
    }

    public void addConnectionListener(ConnectionListener listener) {
        connectionListeners.add(listener);
    }

    public void addCodecListener(CodecListener listener) {
        codecListeners.add(listener);
    }

    /** Is the current config one of the module's vendor codecs (runtime identity, no whitelist). */
    private boolean isOurs(BluetoothCodecStatus status) {
        if (status == null) return false;
        BluetoothCodecConfig current = status.getCodecConfig();
        for (CodecInfo codec : codecs) {
            if (codec.matches(current)) return true;
        }
        return false;
    }

    public Object a2dpService() throws ReflectiveOperationException {
        Class<?> adapterClass = Class.forName("com.android.bluetooth.btservice.AdapterService", false,
                classLoader);
        Object adapter = adapterClass.getMethod("deprecatedGetAdapterService").invoke(null);
        Optional<?> a2dp = (Optional<?>) adapterClass.getMethod("getA2dpService").invoke(adapter);
        return a2dp.orElseThrow();
    }

    public BluetoothDevice activeDevice() throws ReflectiveOperationException {
        Object service = a2dpService();
        Method method = service.getClass().getDeclaredMethod("getActiveDevice");
        method.setAccessible(true);
        return (BluetoothDevice) method.invoke(service);
    }

    public BluetoothCodecStatus codecStatus(BluetoothDevice device) throws ReflectiveOperationException {
        Object service = a2dpService();
        Method method = service.getClass().getDeclaredMethod("getCodecStatus", BluetoothDevice.class);
        method.setAccessible(true);
        return (BluetoothCodecStatus) method.invoke(service, device);
    }

    public void setCodecConfigPreference(BluetoothDevice device, BluetoothCodecConfig config)
            throws ReflectiveOperationException {
        Object service = a2dpService();
        Method method = service.getClass().getDeclaredMethod("setCodecConfigPreference",
                BluetoothDevice.class, BluetoothCodecConfig.class);
        method.setAccessible(true);
        method.invoke(service, device, config);
    }

    /**
     * 断开指定设备的 A2DP 连接。只在用户显式切采样率、且该设备是 L2HC 当前
     * active device 时由调用方触发。方法名按 AOSP A2dpService 约定用反射查找；
     * 找不到时抛异常，调用方会记日志，不会误伤其它设备。
     */
    public void disconnectA2dp(BluetoothDevice device) throws ReflectiveOperationException {
        Object service = a2dpService();
        Method method = service.getClass().getDeclaredMethod("disconnect", BluetoothDevice.class);
        method.setAccessible(true);
        method.invoke(service, device);
    }

    /** 回连指定设备的 A2DP 连接。 */
    public void connectA2dp(BluetoothDevice device) throws ReflectiveOperationException {
        Object service = a2dpService();
        Method method = service.getClass().getDeclaredMethod("connect", BluetoothDevice.class);
        method.setAccessible(true);
        method.invoke(service, device);
    }

    /** 一次性诊断：列出 A2dpService 上 connect/disconnect 相关方法，便于确认 API。 */
    public String describeA2dpMethods() {
        try {
            Object service = a2dpService();
            StringBuilder sb = new StringBuilder(service.getClass().getName()).append(':');
            for (Method m : service.getClass().getMethods()) {
                String n = m.getName();
                if (n.equalsIgnoreCase("connect") || n.equalsIgnoreCase("disconnect")) {
                    sb.append(' ').append(n).append('(');
                    Class<?>[] p = m.getParameterTypes();
                    for (int i = 0; i < p.length; i++) {
                        if (i > 0) sb.append(',');
                        sb.append(p[i].getSimpleName());
                    }
                    sb.append(')');
                }
            }
            return sb.toString();
        } catch (Throwable error) {
            return "describe_error=" + error;
        }
    }

    /**
     * 以 selectable 里的配置为底稿，重建一份带指定采样率的 codec 偏好。
     *
     * 两处关键点：
     *
     * 1. 必须显式补上 codecType。BluetoothCodecConfig.Builder 的
     *    setExtendedCodecType() 只填 extended 字段，codecType 字段仍是
     *    CODEC_TYPE_DISABLED；而 A2dpService.setCodecConfigPreference() 落盘时
     *    只取 getCodecType()。于是 MIUI 收到的是「codec 未启用」，这条链路的
     *    A2DP 输出设备不会上报给 policy —— 连了耳机却从扬声器出声，栈也不
     *    会建立 AVDTP 源流，vendor 编码器拿不到 PCM。
     *
     * 2. priority 取 max(CODEC_PRIORITY_HIGHEST, 槽位自身优先级)。标准 codec
     *    用 HIGHEST 就够；vendor codec 必须用槽位自己的值（L2HC 是 1200000）——
     *    写成 HIGHEST(1000000) 会让栈改走 offload 选择路径，我们的 vendor 编码器
     *    收不到 PCM，音频退化成普通 AAC。
     */
    public static BluetoothCodecConfig codecConfig(BluetoothCodecConfig source, int sampleRate)
            throws ReflectiveOperationException {
        int priority = Math.max(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                source.getCodecPriority());
        BluetoothCodecConfig.Builder builder = new BluetoothCodecConfig.Builder()
                .setExtendedCodecType(source.getExtendedCodecType())
                .setCodecPriority(priority)
                .setSampleRate(sampleRate)
                .setBitsPerSample(source.getBitsPerSample())
                .setChannelMode(source.getChannelMode());
        Method setCodecType = BluetoothCodecConfig.Builder.class.getMethod("setCodecType", int.class);
        setCodecType.invoke(builder, source.getCodecType());
        return builder.build();
    }

    /** Selects the selectable codec with this stack index for the active device. */
    public void selectCodec(int index) throws ReflectiveOperationException {
        selectCodec(activeDevice(), index);
    }

    /** 为指定设备选中具有该栈索引的 selectable codec。 */
    public void selectCodec(BluetoothDevice device, int index) throws ReflectiveOperationException {
        BluetoothCodecStatus status = codecStatus(device);
        BluetoothCodecConfig selected = null;
        for (BluetoothCodecConfig candidate : status.getCodecsSelectableCapabilities()) {
            if (candidate.getCodecType() == index) {
                selected = candidate;
                break;
            }
        }
        if (selected == null) throw new IllegalStateException("codec_not_selectable");
        setCodecConfigPreference(device, codecConfig(selected, selected.getSampleRate()));
        Log.w(TAG, "stage=codec_select requested=" + index);
    }

    private void installCallbacks() {
        try {
            Class<?> service = Class.forName("com.android.bluetooth.a2dp.A2dpService", false,
                    classLoader);
            Method connection = service.getDeclaredMethod("onConnectionStateChangedFromNative",
                    BluetoothDevice.class, int.class, int.class);
            Method codec = service.getDeclaredMethod("codecConfigUpdated",
                    BluetoothDevice.class, BluetoothCodecStatus.class, boolean.class);
            xposed.hook(connection).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        BluetoothDevice device = (BluetoothDevice) chain.getArg(0);
                        int state = (Integer) chain.getArg(1);
                        if (device != null) {
                            for (ConnectionListener listener : connectionListeners) {
                                listener.onConnectionState(device, state);
                            }
                        }
                        return chain.proceed();
                    });
            xposed.hook(codec).setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        BluetoothDevice device = (BluetoothDevice) chain.getArg(0);
                        BluetoothCodecStatus status = (BluetoothCodecStatus) chain.getArg(1);
                        boolean sameFeeding = chain.getArg(2) instanceof Boolean
                                && (Boolean) chain.getArg(2);
                        // Grab 1 hook A: mark an actual switch to one of our codecs before proceed(),
                        // so the same-device active-device report inside codecConfigUpdated is
                        // rewritten to the connect path. Cleared in finally on the same thread.
                        boolean mark = A2dpRouteFix.ROUTE_FIX_STACK_SIDE && isOurs(status) && !sameFeeding;
                        if (mark) A2dpRouteFix.markL2hcSwitch();
                        Object result;
                        try {
                            result = chain.proceed();
                        } finally {
                            if (mark) A2dpRouteFix.clearL2hcSwitch();
                        }
                        if (device != null && status != null) {
                            for (CodecListener listener : codecListeners) {
                                listener.onCodecConfig(device, status);
                            }
                        }
                        return result;
                    });
            // Grab 1 hook B: rewrite the previousDevice argument on the marked thread.
            A2dpRouteFix.install(xposed, classLoader);
            Log.w(TAG, "stage=a2dp_callbacks installed=1");
        } catch (ReflectiveOperationException error) {
            Log.e(TAG, "stage=a2dp_callbacks error=" + error.getClass().getSimpleName());
        }
    }
}
