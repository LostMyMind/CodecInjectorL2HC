package io.github.wxxsfxyzm.codecinjector.ssc;

import android.bluetooth.BluetoothA2dp;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.content.Context;
import io.github.wxxsfxyzm.codecinjector.core.SystemSpatializer;
import java.util.List;

/**
 * Whether the Galaxy Buds own the sound effect: SSC is the codec of the active A2DP device and the
 * system Spatializer can render to it (the spatializer-zn module is in effect; without it the
 * sound effect controls stay HyperOS' own), as seen from a privileged app process (Settings,
 * Security). The A2DP proxy connects asynchronously: until it is connected the answer
 * is false, and {@code onReady} runs once it is.
 */
final class SscActive {
    private static volatile BluetoothA2dp a2dp;
    private static boolean connecting;

    private SscActive() {
    }

    /** Connects the A2DP proxy ahead of the first query. */
    static synchronized void warm(Context context, Runnable onReady) {
        if (a2dp != null || connecting) return;
        BluetoothManager manager = context.getSystemService(BluetoothManager.class);
        BluetoothAdapter adapter = manager == null ? null : manager.getAdapter();
        if (adapter == null) return;
        connecting = adapter.getProfileProxy(context, new BluetoothProfile.ServiceListener() {
            @Override public void onServiceConnected(int profile, BluetoothProfile proxy) {
                a2dp = (BluetoothA2dp) proxy;
                if (onReady != null) onReady.run();
            }

            @Override public void onServiceDisconnected(int profile) {
                a2dp = null;
                synchronized (SscActive.class) {
                    connecting = false;
                }
            }
        }, BluetoothProfile.A2DP);
    }

    static boolean query(Context context, Runnable onReady) throws ReflectiveOperationException {
        BluetoothManager manager = context.getSystemService(BluetoothManager.class);
        BluetoothAdapter adapter = manager == null ? null : manager.getAdapter();
        if (adapter == null || !adapter.isEnabled()) return false;
        BluetoothA2dp proxy = a2dp;
        if (proxy == null) {
            warm(context, onReady);
            return false;
        }
        // BluetoothAdapter.getActiveDevices and BluetoothA2dp.getCodecStatus are system APIs.
        @SuppressWarnings("unchecked")
        List<BluetoothDevice> devices = (List<BluetoothDevice>) BluetoothAdapter.class
                .getMethod("getActiveDevices", int.class).invoke(adapter, BluetoothProfile.A2DP);
        if (devices == null) return false;
        for (BluetoothDevice device : devices) {
            if (device == null) continue;
            BluetoothCodecStatus status = (BluetoothCodecStatus) BluetoothA2dp.class
                    .getMethod("getCodecStatus", BluetoothDevice.class).invoke(proxy, device);
            BluetoothCodecConfig config = status == null ? null : status.getCodecConfig();
            if (SscFeature.CODEC.matches(config)) {
                return SystemSpatializer.canRender(device.getAddress());
            }
        }
        return false;
    }
}
