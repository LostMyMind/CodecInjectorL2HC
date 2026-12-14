package io.github.wxxsfxyzm.codecinjector.ssc;

import android.app.BroadcastOptions;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothCodecType;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.util.Log;
import io.github.libxposed.api.XposedInterface;
import io.github.libxposed.api.XposedModuleInterface;
import io.github.wxxsfxyzm.codecinjector.core.BluetoothHost;
import io.github.wxxsfxyzm.codecinjector.core.CodecFeature;
import io.github.wxxsfxyzm.codecinjector.core.CodecInfo;
import io.github.wxxsfxyzm.codecinjector.core.NativeBridge;
import io.github.wxxsfxyzm.codecinjector.core.SystemEffectLink;
import io.github.wxxsfxyzm.codecinjector.core.PortRuntime;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Samsung Seamless Codec with Galaxy Buds: the Buds manager's 360 audio, head tracking and UHQ
 * switches, per-device UHQ, and the SSC playback quality setting.
 */
public final class SscFeature implements CodecFeature {
    /**
     * Galaxy Buds manager apps: the unified manager (Galaxy Buds4 / Buds4 Pro) and the per-model
     * "hearable" managers (Galaxy Buds3 Pro). They share the SPP protocol; their settings code
     * differs (see BudsSettingsBridge).
     */
    static final java.util.List<String> BUDS_MANAGERS = java.util.List.of(
            "com.samsung.accessory.budsunitemgr",
            "com.samsung.accessory.paranmgr");

    static boolean isBudsManager(String packageName) {
        return packageName != null && BUDS_MANAGERS.contains(packageName);
    }
    static final CodecInfo CODEC = new CodecInfo(18, 0x00000001030075ffL, "SSC");
    private static final String TAG = "CodecInjector";
    private static volatile int qualityMode;
    // The Buds manager's last 360 audio switch, reapplied when an SSC stream is configured: the
    // spatial stage is shared with other codecs (AirPods choose their own).
    private static volatile Boolean budsSpatial;

    @Override public CodecInfo codec() {
        return CODEC;
    }

    @Override public java.util.List<String> poseSources() {
        return BUDS_MANAGERS;
    }

    @Override public void onProcess(XposedInterface xposed, String processName) {
        for (String manager : BUDS_MANAGERS) {
            if (processName.equals(manager) || processName.startsWith(manager + ":")) {
                BudsPoseTap.install(xposed);
                return;
            }
        }
    }

    @Override public void onPackage(XposedInterface xposed, XposedModuleInterface.PackageReadyParam param) {
        if (SecurityEffectGuard.PACKAGE.equals(param.getPackageName())) {
            try {
                SecurityEffectGuard.install(xposed, param.getApplicationInfo().sourceDir,
                        param.getClassLoader());
            } catch (Throwable error) {
                Log.e("CodecInjectorSecurity", "stage=effect_guard error=" + error);
            }
            return;
        }
        if (!isBudsManager(param.getPackageName())) return;
        try {
            BudsSettingsBridge.install(xposed, param.getApplicationInfo().sourceDir,
                    param.getClassLoader());
        } catch (Throwable error) {
            BudsLog.e("stage=buds_settings error=" + error);
        }
        try {
            SoundEffectEntry.installManager();
            BudsController.install();
        } catch (Throwable error) {
            BudsLog.e("stage=effect_entry error=" + error);
        }
    }

    @Override public void onSystemServer(XposedInterface xposed, ClassLoader loader) {
        try {
            SoundEffectEntry.installSystemServer(xposed, loader);
        } catch (Throwable error) {
            Log.e(TAG, "stage=effect_entry system_server_error=" + error);
        }
    }

    @Override public void onSettings(XposedInterface xposed, ClassLoader loader) {
        try {
            SettingsQualityBridge.install(xposed, loader);
        } catch (Throwable error) {
            Log.e("CodecInjectorSettings", "stage=settings_quality error=" + error);
        }
        try {
            SoundEffectEntry.installSettings(xposed, loader);
        } catch (Throwable error) {
            Log.e("CodecInjectorSettings", "stage=effect_entry error=" + error);
        }
    }

    private static volatile XposedInterface xposed;

    /** Bluetooth-side events: logcat and the LSPosed log. */
    private static void log(String message) {
        Log.w(TAG, message);
        XposedInterface module = xposed;
        if (module != null) module.log(Log.WARN, TAG, message);
    }

    @Override public void onBluetooth(BluetoothHost host) {
        xposed = host.xposed;
        // 360 audio switch from the Buds manager's settings page; accepted only from it.
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (!isBudsManager(getSentFromPackage())) {
                    log("stage=buds_spatial rejected_sender=" + getSentFromPackage());
                    return;
                }
                budsSpatial = intent.getBooleanExtra(BudsSettingsBridge.EXTRA_ENABLED, true);
                NativeBridge.setSpatial(budsSpatial);
                // HyperOS' sound effect only follows the switch while the Buds are the SSC device.
                try {
                    BluetoothDevice active = host.activeDevice();
                    if (active != null && CODEC.matches(host.codecStatus(active).getCodecConfig())) {
                        SystemEffectLink.send(ctx, budsSpatial, active.getAddress());
                    }
                } catch (Exception error) {
                    log("stage=buds_spatial active=" + error.getClass().getSimpleName());
                }
            }
        }, new IntentFilter(BudsSettingsBridge.ACTION_SPATIAL), null, host.handler,
                Context.RECEIVER_EXPORTED);
        host.addCodecListener((device, status) -> {
            Boolean spatial = budsSpatial;
            if (spatial != null && CODEC.matches(status.getCodecConfig())) {
                host.handler.post(() -> {
                    NativeBridge.setSpatial(spatial);
                    // HyperOS keeps one effect for all Bluetooth devices: apply the Buds' own.
                    SystemEffectLink.send(host.context, spatial, device.getAddress());
                });
            }
        });
        registerUhq(host);
        registerQuality(host);
    }

    /** Bitrate mode chosen in developer options; adaptive again on every new connection. */
    private static void setQualityMode(Context context, int mode) {
        qualityMode = mode >= 0 && mode <= 3 ? mode : 0;
        SscNative.nativeSetQualityMode(qualityMode);
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        context.sendBroadcast(new Intent(SettingsQualityBridge.ACTION_STATE)
                .setPackage(PortRuntime.SETTINGS)
                .putExtra(SettingsQualityBridge.EXTRA_MODE, qualityMode), null, options.toBundle());
    }

    private static void registerQuality(BluetoothHost host) {
        SscNative.nativeSetQualityMode(0);
        IntentFilter filter = new IntentFilter();
        filter.addAction(SettingsQualityBridge.ACTION_SET);
        filter.addAction(SettingsQualityBridge.ACTION_QUERY);
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (!PortRuntime.SETTINGS.equals(getSentFromPackage())) {
                    log("stage=ssc_quality rejected_sender=" + getSentFromPackage());
                    return;
                }
                int mode = SettingsQualityBridge.ACTION_SET.equals(intent.getAction())
                        ? intent.getIntExtra(SettingsQualityBridge.EXTRA_MODE, 0) : qualityMode;
                setQualityMode(ctx, mode);
            }
        }, filter, null, host.handler, Context.RECEIVER_EXPORTED);
    }

    private static boolean hasMandatory(BluetoothCodecStatus status) {
        for (BluetoothCodecConfig config : status.getCodecsSelectableCapabilities()) {
            if (config.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC) return true;
        }
        return false;
    }

    /**
     * Renegotiates the device's SSC stream at 96 kHz (UHQ) or 48 kHz when its current rate differs.
     * Does nothing while the device is not streaming SSC.
     */
    private static void selectSscRate(BluetoothHost host, BluetoothDevice device, boolean uhq)
            throws ReflectiveOperationException {
        BluetoothCodecStatus status = host.codecStatus(device);
        BluetoothCodecConfig current = status == null ? null : status.getCodecConfig();
        if (!CODEC.matches(current)) {
            log("stage=uhq_select skipped=not_ssc");
            return;
        }
        BluetoothCodecType type = current.getExtendedCodecType();
        int rate = uhq ? BluetoothCodecConfig.SAMPLE_RATE_96000 : BluetoothCodecConfig.SAMPLE_RATE_48000;
        if (current.getSampleRate() == rate) {
            log("stage=uhq_select unchanged rate=" + (uhq ? 96000 : 48000));
            return;
        }
        host.setCodecConfigPreference(device, new BluetoothCodecConfig.Builder()
                .setExtendedCodecType(type)
                .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST)
                .setSampleRate(rate)
                .setBitsPerSample(current.getBitsPerSample())
                .setChannelMode(current.getChannelMode())
                .build());
        log("stage=uhq_select rate=" + (uhq ? 96000 : 48000));
    }

    /**
     * Per-device UHQ, kept in the Bluetooth process so it applies before the manager runs. Codec
     * selection in the native stack does not know the peer, so the preference of the device that is
     * connecting is handed to it at CONNECTING (before AVDTP configuration); the first SSC codec
     * configuration of each connection is then checked once and renegotiated if it does not match
     * (e.g. two devices connecting at the same time). Later codec changes are the user's.
     */
    private static void registerUhq(BluetoothHost host) {
        SharedPreferences prefs = io.github.wxxsfxyzm.codecinjector.core.Prefs.open(
                host.context.createDeviceProtectedStorageContext(), "codecinjector_ssc", "ssc_port");
        // Addresses with an A2DP connection in progress or up, and those whose first SSC codec
        // configuration was already checked; both cleared on disconnect.
        Set<String> pendingCheck = ConcurrentHashMap.newKeySet();
        Set<String> checked = ConcurrentHashMap.newKeySet();
        SscNative.nativeSetUhq(false);
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (!isBudsManager(getSentFromPackage())) {
                    log("stage=buds_uhq rejected_sender=" + getSentFromPackage());
                    return;
                }
                String address = intent.getStringExtra(BudsSettingsBridge.EXTRA_ADDRESS);
                if (address == null || !BluetoothAdapter.checkBluetoothAddress(address)) return;
                boolean on = intent.getBooleanExtra(BudsSettingsBridge.EXTRA_ENABLED, false);
                boolean changed = prefs.getBoolean(BudsSettingsBridge.uhqKey(address), false) != on;
                prefs.edit().putBoolean(BudsSettingsBridge.uhqKey(address), on).apply();
                log("stage=buds_uhq enabled=" + on + " changed=" + changed);
                if (!changed) return;
                SscNative.nativeSetUhq(on);
                try {
                    selectSscRate(host, BluetoothAdapter.getDefaultAdapter().getRemoteDevice(address), on);
                } catch (Exception error) {
                    log("stage=uhq_select error=" + error.getClass().getSimpleName());
                }
            }
        }, new IntentFilter(BudsSettingsBridge.ACTION_UHQ), null, host.handler,
                Context.RECEIVER_EXPORTED);

        host.addConnectionListener((device, state) -> {
            String address = device.getAddress();
            if (state == BluetoothProfile.STATE_CONNECTING || state == BluetoothProfile.STATE_CONNECTED) {
                // New connection: before AVDTP configuration.
                if (pendingCheck.add(address)) {
                    SscNative.nativeSetUhq(prefs.getBoolean(BudsSettingsBridge.uhqKey(address), false));
                    host.handler.post(() -> setQualityMode(host.context, 0));
                }
            } else if (state == BluetoothProfile.STATE_DISCONNECTED) {
                pendingCheck.remove(address);
                checked.remove(address);
            }
        });
        host.addCodecListener((device, status) -> {
            // First SSC configuration of this connection: correct the rate once. When the buds open
            // the stream, their SET_CONFIGURATION is reported before the peer's capabilities are
            // known; A2dpCodecConfig refuses a preference until SBC is selectable ("must have
            // mandatory codec before changing"), so wait for the report that has it.
            if (!CODEC.matches(status.getCodecConfig()) || !hasMandatory(status)
                    || !checked.add(device.getAddress())) {
                return;
            }
            boolean uhq = prefs.getBoolean(BudsSettingsBridge.uhqKey(device.getAddress()), false);
            log("stage=uhq_check uhq=" + uhq + " current=" + status.getCodecConfig().getSampleRate());
            host.handler.post(() -> {
                SscNative.nativeSetUhq(uhq);
                try {
                    selectSscRate(host, device, uhq);
                } catch (Exception error) {
                    log("stage=uhq_select error=" + error.getClass().getSimpleName());
                }
            });
        });
        log("stage=uhq_connection installed=1");
    }
}
