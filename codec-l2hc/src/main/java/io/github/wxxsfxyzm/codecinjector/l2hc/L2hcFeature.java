package io.github.wxxsfxyzm.codecinjector.l2hc;

import android.app.BroadcastOptions;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.util.Log;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import io.github.libxposed.api.XposedInterface;
import io.github.libxposed.api.XposedModuleInterface;
import io.github.wxxsfxyzm.codecinjector.core.BluetoothHost;
import io.github.wxxsfxyzm.codecinjector.core.CodecFeature;
import io.github.wxxsfxyzm.codecinjector.core.CodecInfo;
import io.github.wxxsfxyzm.codecinjector.core.PortRuntime;

/**
 * Huawei L2HC: the codec itself is native (codec type, Settings codec list and label come from the
 * core). This feature adds the L2HC playback-quality setting in developer options and carries the
 * choice to the native encoder. No companion app, head tracking or per-device switches are needed.
 */
public final class L2hcFeature implements CodecFeature {
    // 16 is a free UNKNOWN source slot; 5 is LC3, 19=LHDC V5, 20=MIHC, 21..29=sink.
    static final CodecInfo CODEC = new CodecInfo(16, 0x0000004c37027dffL, "L2HC");
    private static final String TAG = "CodecInjector";
    private static volatile int qualityMode;
    // The author's SSC/AELD features persist their per-codec controls in device-protected
    // storage via Prefs, so a Bluetooth-process restart does not lose the user's choice. L2HC's
    // bitrate mode used to be memory-only and reverted to 0 on every registerQuality() call,
    // which made the developer-options switch look dead after a process kill. Use the same
    // mechanism here; still no Settings.Global dependency and no codec renegotiation.
    private static final String PREFS_NAME = "codecinjector_l2hc";
    private static final String PREFS_FORMER = "l2hc_port";
    private static final String PREF_QUALITY = "quality_mode";
    // Fallback sample rate when the framework requests no explicit rate. The
    // developer-options "Bluetooth audio sample rate" dropdown is the primary
    // control: the stack writes its choice into the codec object and native reads
    // it (mirroring the author's SSC UHQ hook). This only decides the default.
    private static final String PREF_RATE_96K = "rate_96k";

    @Override public CodecInfo codec() {
        return CODEC;
    }

    @Override public void onSettings(XposedInterface xposed, ClassLoader loader) {
        try {
            L2hcSettingsQualityBridge.install(xposed, loader);
        } catch (Throwable error) {
            Log.e("CodecInjectorSettings", "stage=l2hc_settings_quality error=" + error);
        }
    }

    private static void log(String message) {
        Log.w(TAG, message);
    }

    @Override public void onBluetooth(BluetoothHost host) {
        registerQuality(host);
        // Minimal change: deterministically pick L2HC on each connection. The ROM usually
        // selects it anyway (highest priority), but Echo1 timing can jitter and leave the
        // peer offering AAC only (selectable= AAC). auto_select is a safe backstop: it acts
        // only when L2HC is in the selectable list and uses the standard preference API.
        // IMPORTANT: do NOT re-enable L2hcOutputFix -- its reconnect tears down the healthy
        // AVDTP link and was proven to be the CID 0x0001 / fall-back-to-AAC culprit.
        registerAutoSelect(host);
    }

    /**
     * Deterministically select L2HC after each connection as a backstop for Echo1 timing jitter.
     * Uses the standard setCodecConfigPreference API and only acts when L2HC is ALREADY selectable,
     * so it is a no-op when the peer never offers L2HC. Does NOT reconnect: reconnect was proven
     * to break the AVDTP link.
     *
     * Two triggers, because a cold start is a race: the ROM picks AAC in the Connecting instant
     * when selectable contains only AAC, and L2HC appears in selectable only after the Echo1
     * exchange finishes a few hundred ms later. (1) The codec-status callback reacts immediately
     * to each negotiation update. (2) A connection-time backstop actively re-queries codecStatus a
     * few times after CONNECTED, so a late-arriving L2HC capability is never missed even if no
     * further callback fires. Every check re-reads the LIVE status instead of trusting a possibly
     * stale callback snapshot. A short per-device cooldown stops callback storms from looping.
     */
    private static void registerAutoSelect(BluetoothHost host) {
        Map<String, Long> lastSelect = new ConcurrentHashMap<>();
        int[] checks = {0};

        // trySelect re-reads the live status so it can be called from both triggers safely.
        class Selector {
            void trySelect(BluetoothDevice device, String reason) {
                if (device == null) return;
                try {
                    BluetoothCodecStatus status = host.codecStatus(device);
                    if (status == null) return;
                    final boolean sel = isSelectable(status, CODEC);
                    final boolean cur = isCurrentCodec(status, CODEC);
                    if (checks[0]++ < 80)
                        log("stage=l2hc_autosel_check reason=" + reason + " sel=" + sel
                                + " cur=" + cur + " addr=" + device.getAddress());
                    if (!sel || !hasMandatory(status) || cur) return;
                    final String addr = device.getAddress();
                    final long now = System.currentTimeMillis();
                    final Long prev = lastSelect.get(addr);
                    if (prev != null && now - prev < 1500L) return;
                    lastSelect.put(addr, now);
                    host.handler.post(() -> {
                        try {
                            host.selectCodec(device, CODEC.index);
                            log("stage=l2hc_auto_select addr=" + addr
                                    + " index=" + CODEC.index + " reason=" + reason);
                        } catch (Throwable error) {
                            log("stage=l2hc_auto_select error=" + error);
                        }
                    });
                } catch (Throwable error) {
                    log("stage=l2hc_autosel_error reason=" + reason + " error=" + error);
                }
            }
        }
        final Selector selector = new Selector();

        // (1) Immediate reaction to any codec-configuration change.
        host.addCodecListener((device, status) -> {
            if (status == null) return;
            selector.trySelect(device, "codec_cb");
        });

        // (2) Cold-start backstop: after CONNECTED, Echo1 needs a few hundred ms to make the
        // earbud report L2HC. Poll a few times so the late capability is always acted upon.
        host.addConnectionListener((device, state) -> {
            if (device == null || state != BluetoothProfile.STATE_CONNECTED) return;
            for (final int delay : new int[]{500, 1500, 3500}) {
                host.handler.postDelayed(
                        () -> selector.trySelect(device, "conn+" + delay), delay);
            }
        });
        log("stage=l2hc_auto_select installed=1");
    }

    private static boolean isCurrentCodec(BluetoothCodecStatus status, CodecInfo codec) {
        try {
            BluetoothCodecConfig current = status.getCodecConfig();
            return current != null && codec.matches(current);
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static boolean isSelectable(BluetoothCodecStatus status, CodecInfo codec) {
        for (BluetoothCodecConfig candidate : status.getCodecsSelectableCapabilities()) {
            if (codec.matches(candidate)) return true;
        }
        return false;
    }

    /** The stack refuses a preference until the mandatory SBC codec is selectable. */
    private static boolean hasMandatory(BluetoothCodecStatus status) {
        for (BluetoothCodecConfig candidate : status.getCodecsSelectableCapabilities()) {
            if (candidate.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC) return true;
        }
        return false;
    }

    /** Bitrate mode chosen in developer options; persisted so it survives process restarts. */
    private static void setQualityMode(Context context, int mode, SharedPreferences prefs) {
        qualityMode = mode >= 0 && mode <= 3 ? mode : 0;
        L2hcNative.nativeSetQualityMode(qualityMode);
        if (prefs != null) prefs.edit().putInt(PREF_QUALITY, qualityMode).apply();
        log("stage=l2hc_quality applied=" + qualityMode + " persisted=" + (prefs != null));
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        context.sendBroadcast(new Intent(L2hcSettingsQualityBridge.ACTION_STATE)
                .setPackage(PortRuntime.SETTINGS)
                .putExtra(L2hcSettingsQualityBridge.EXTRA_MODE, qualityMode), null,
                options.toBundle());
    }

    private static void registerQuality(BluetoothHost host) {
        // The Echo1 audio-SDP handshake is on by default: without it the earbud
        // never offers L2HC and negotiation falls back to AAC.
        L2hcNative.nativeSetEchoEnabled(true);
        // Author-style persistence (same Prefs/device-protected storage as SSC UHQ and AELD):
        // restore the last chosen bitrate mode instead of forcing 0 on every Bluetooth restart.
        SharedPreferences prefs = io.github.wxxsfxyzm.codecinjector.core.Prefs.open(
                host.context.createDeviceProtectedStorageContext(), PREFS_NAME, PREFS_FORMER);
        int saved = prefs.getInt(PREF_QUALITY, 0);
        qualityMode = saved >= 0 && saved <= 3 ? saved : 0;
        L2hcNative.nativeSetQualityMode(qualityMode);
        log("stage=l2hc_quality restored=" + qualityMode);
        // Fallback sample-rate preference (48 kHz default). The system dropdown's
        // per-connection request wins in native, so this only applies when the
        // framework asks for no explicit rate.
        boolean rate96 = prefs.getBoolean(PREF_RATE_96K, false);
        L2hcNative.nativeSetRate96k(rate96);
        log("stage=l2hc_rate restored_96k=" + rate96);
        IntentFilter filter = new IntentFilter();
        filter.addAction(L2hcSettingsQualityBridge.ACTION_SET);
        filter.addAction(L2hcSettingsQualityBridge.ACTION_QUERY);
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (!PortRuntime.SETTINGS.equals(getSentFromPackage())) {
                    log("stage=l2hc_quality rejected_sender=" + getSentFromPackage());
                    return;
                }
                int mode = L2hcSettingsQualityBridge.ACTION_SET.equals(intent.getAction())
                        ? intent.getIntExtra(L2hcSettingsQualityBridge.EXTRA_MODE, 0) : qualityMode;
                setQualityMode(ctx, mode, prefs);
            }
        }, filter, null, host.handler, Context.RECEIVER_EXPORTED);
    }
}
