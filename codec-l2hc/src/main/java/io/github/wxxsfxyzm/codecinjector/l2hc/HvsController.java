// 作者：极昼D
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
import io.github.libxposed.api.XposedModuleInterface;
import io.github.wxxsfxyzm.codecinjector.core.BluetoothHost;

/** 高清空间音频（HVS 1.5）状态、房间/佩戴映射与华为智慧音频联动（极昼D）。 */
final class HvsController {
    private static final String PREF_HVS_ENABLED = "hvs_enabled";
    private static final String PREF_HVS_MODE = "hvs_mode";
    private static final String PREF_HVS_ROOM = "hvs_room";
    private static final String PREF_HVS_USER_ROOM = "hvs_user_room";
    private static final String PREF_HVS_WEAR_MODE = "hvs_wear_mode";
    private static final String PREF_HVS_WEAR_MANUAL = "hvs_wear_manual";
    private static final String PREF_HVS_TARGET_ADDR = "hvs_target_addr";
    private static final String PREF_HVS_FAULT = "hvs_fault";

    // 0=关闭，1=跟随头动，2=固定；与 native / L2hcMbbSpatial 的 HVS 模式编码一致。
    static volatile boolean hvsEnabled;
    static volatile int hvsMode = 2;
    private static volatile int hvsRoom;
    private static volatile int hvsUserRoom = HvsRoomMapper.ROOM_FIDELITY;
    private static volatile int hvsWearMode = HvsRoomMapper.DEFAULT_WEAR;
    private static volatile boolean hvsWearManual;
    private static volatile String hvsTargetAddr;
    private static volatile boolean hvsTargetConnected;
    private static volatile int hvsFault;
    private static volatile boolean pendingHvsQualityToast;
    // 资产释放完成到主线程真正把持久化状态写入 native 之间存在短暂窗口；
    // 期间不要因为 native 尚未开启就反向把持久化的 HVS 状态清掉。
    private static volatile boolean hvsRestoreApplied;
    // 联动回退标记（极昼D）：外置 HVS 资产不可用且内置开关关闭（或内置资产未就绪）时为 true，
    // 广播给 SmartAudio 侧放行“普通空间音频（耳机侧独立空间音频）”卡片形态。
    static volatile boolean hvsFallbackIndependent;
    // 独立空间音频联动状态（极昼D）：0=关，1=跟随，2=固定；pending 为已请求但等 AAC 链路就绪后
    // 再下发 2B B4 的模式。FreeClip 2 固件只在 AAC 下实际渲染独立空间音频。
    private static volatile int independentSpatialMode;
    private static volatile int pendingIndependentMode;

    private HvsController() {
    }

    static void install(final BluetoothHost host, SharedPreferences prefs) {
        // 内置 HVS 资产开关（极昼D）：必须在任何启用/释放动作前下发给 native。
        L2hcNative.nativeSetHvsBuiltinEnabled(BuildConfig.HVS_BUILTIN_ASSETS);
        final L2hcMbbSpatial mbb = L2hcMbbSpatial.get();
        mbb.configure(host.context, host.handler, () -> {
            try {
                BluetoothDevice d = HvsTargets.activeDevice(host);
                String activeAddr = d != null ? HvsTargets.normalizeAddr(d.getAddress()) : null;
                String target = hvsTargetAddr;
                if (target != null) {
                    // 目标在线时优先返回目标；目标未连接时不回落到 activeDevice，
                    // 防止 HVS 误把 SSC / AAC-ELD 设备当成 MBB 跟踪对象（极昼D）。
                    if (activeAddr != null && activeAddr.equalsIgnoreCase(target)) return activeAddr;
                    return hvsTargetConnected ? target : null;
                }
                if (d != null && (HvsTargets.isHuaweiHvsCandidate(d)
                        || HvsTargets.isActiveL2hc(host, d))) {
                    return activeAddr;
                }
                return null;
            } catch (Throwable ignored) {
                return null;
            }
        });
        restore(host, prefs);
        registerConnectionListener(host);
        registerSmartAudioReceiver(host);
        if (BuildConfig.DEBUG) HvsDebugReceiver.install(host);
        HvsLinkGuard.install(host);
        // 资产释放放到后台线程；完成前 HVS 不回写 native / 不打开，保持 fail-closed（极昼D）。
        hvsRestoreApplied = false;
        HvsAssetInstaller.installAsync(host.context, ok -> {
            Runnable apply = () -> {
                boolean external = HvsAssetInstaller.hasExternalAssets();
                boolean builtinReady = BuildConfig.HVS_BUILTIN_ASSETS && ok;
                hvsFallbackIndependent = !external && !builtinReady;
                L2hcFeature.log("stage=hvs_asset event=availability external=" + external
                        + " builtin_ready=" + builtinReady
                        + " fallback_independent=" + hvsFallbackIndependent);
                if (ok) {
                    applyRestoredHvsState(host);
                } else {
                    L2hcFeature.log("stage=hvs_asset event=install_failed_fail_closed");
                    hvsEnabled = false;
                    hvsRestoreApplied = true;
                    L2hcNative.nativeSetHvsEnabled(false);
                    persistHvsEnabledMode();
                    L2hcMbbSpatial.get().dropHvsForIndependent("asset_install_failed");
                    sendSmartAudioState(host.context);
                }
            };
            if (host.handler != null) host.handler.post(apply);
            else apply.run();
        });
    }

    private static void restore(BluetoothHost host, SharedPreferences restored) {
        if (restored != null) {
            hvsEnabled = restored.getBoolean(PREF_HVS_ENABLED, false);
            hvsMode = restored.getInt(PREF_HVS_MODE, 2);
            if (hvsMode < 0 || hvsMode > 2) hvsMode = 2;
            hvsTargetAddr = HvsTargets.normalizeAddr(restored.getString(PREF_HVS_TARGET_ADDR, null));
            hvsTargetConnected = false;
            hvsFault = restored.getInt(PREF_HVS_FAULT, 0);
            hvsWearManual = restored.getBoolean(PREF_HVS_WEAR_MANUAL, false);
            hvsWearMode = hvsWearManual
                    ? HvsRoomMapper.clampWearingMode(
                            restored.getInt(PREF_HVS_WEAR_MODE, HvsRoomMapper.DEFAULT_WEAR))
                    : HvsRoomMapper.DEFAULT_WEAR;
            if (restored.contains(PREF_HVS_USER_ROOM)) {
                hvsUserRoom = HvsRoomMapper.normalizeUserRoom(
                        restored.getInt(PREF_HVS_USER_ROOM, HvsRoomMapper.ROOM_FIDELITY));
            } else {
                // 兼容旧版本只存了最终 room_index 的情况：0..3 可直接当作声场模式。
                hvsUserRoom = HvsRoomMapper.normalizeUserRoom(restored.getInt(PREF_HVS_ROOM, 0));
            }
            hvsRoom = HvsRoomMapper.mapRoomIndex(hvsUserRoom, hvsWearMode);
            L2hcFeature.restoreSmartQualityPreference(restored);
            L2hcFeature.log("stage=smart_audio event=restored quality_pref="
                    + L2hcFeature.smartQualityPreferred
                    + " hvs_enabled=" + hvsEnabled + " hvs_mode=" + hvsMode
                    + " hvs_user_room=" + hvsUserRoom + " hvs_room=" + hvsRoom
                    + " hvs_wear=" + hvsWearMode + " wear_manual=" + hvsWearManual
                    + " hvs_target=" + hvsTargetAddr);
        }
        BluetoothDevice activeOnRestore = HvsTargets.activeDevice(host);
        if (activeOnRestore != null && HvsTargets.isHuaweiHvsCandidate(activeOnRestore)
                && hvsTargetAddr == null) {
            rememberTarget(activeOnRestore, "restore_active");
        }
        if (activeOnRestore != null && isTargetAddr(activeOnRestore.getAddress())) {
            hvsTargetConnected = true;
            L2hcMbbSpatial.get().onDeviceConnected(hvsTargetAddr);
        }
    }

    /** 资产就绪后再把持久化的 HVS 状态写入 native/MBB，确保缺资产时 fail-closed（极昼D）。 */
    private static void applyRestoredHvsState(BluetoothHost host) {
        if (hvsFallbackIndependent) {
            // 无可用 HVS 资产时即使旧持久化状态为开启也只走独立空间音频，禁止写入 native/MBB（极昼D）。
            hvsEnabled = false;
            hvsRestoreApplied = true;
            L2hcNative.nativeSetHvsEnabled(false);
            L2hcMbbSpatial.get().dropHvsForIndependent("restore_fallback_independent");
            persistHvsEnabledMode();
            L2hcFeature.log("stage=hvs_asset event=restore_skipped_fallback_independent");
            sendSmartAudioState(host.context);
            return;
        }
        // 先写入模式和房间再启用：set_enabled 会按当前 room 预加载房间资产，
        // 否则先以默认 mode/room 初始化一次再切房间，既浪费一次 SetPara 也存在瞬态错房间。
        L2hcNative.nativeSetHvsMode(hvsMode);
        L2hcNative.nativeSetHvsRoom(hvsRoom);
        L2hcNative.nativeSetHvsEnabled(hvsEnabled);
        refreshHvsFault("restore");
        syncTargetAddrToNative();
        hvsRestoreApplied = true;
        if (hvsEnabled) reconcileNativeActive("restore");
        if (hvsEnabled) {
            // 兼容旧版本保存状态：已开启 HVS 但偏好仍为连接质量优先时静默纠正为声音质量优先，
            // 不改用户已选的 L2HC 码率档位/自适应档（极昼D）。
            L2hcFeature.enableSmartQualityPreferenceFromHvs(host.context);
        }
        L2hcMbbSpatial.get().updateHvsState(hvsEnabled, hvsMode);
        HvsRateGuard.syncRestoredRate(host, hvsEnabled);
        L2hcFeature.log("stage=hvs_asset event=applied_after_ready enabled=" + hvsEnabled
                + " mode=" + hvsMode + " target=" + hvsTargetAddr);
        sendSmartAudioState(host.context);
        if (hvsEnabled) HvsLinkGuard.syncPreferredCodec(host, "hvs_restore");
    }

    private static void registerConnectionListener(final BluetoothHost host) {
        final L2hcMbbSpatial mbb = L2hcMbbSpatial.get();
        host.addConnectionListener((device, state) -> {
            if (device == null) return;
            String addr = HvsTargets.normalizeAddr(device.getAddress());
            if (state == BluetoothProfile.STATE_CONNECTED) {
                boolean candidate = HvsTargets.isHuaweiHvsCandidate(device);
                // 已有目标地址时绝不因目标离线而被其他华为耳机抢占；仅在首次未登记目标时采纳候选（极昼D）。
                boolean target = addr != null && (addr.equalsIgnoreCase(hvsTargetAddr)
                        || (candidate && hvsTargetAddr == null));
                if (!target) {
                    L2hcFeature.log("stage=hvs_control event=skip_non_target_connected addr=" + addr
                            + " name=" + HvsTargets.safeDeviceName(device));
                    return;
                }
                if (hvsTargetAddr == null || !addr.equalsIgnoreCase(hvsTargetAddr)) {
                    rememberTarget(device, "connected");
                }
                hvsTargetConnected = true;
                if (independentSpatialMode != 0) {
                    // 独立空间音频状态跨外部断连保留；回连后安排补发 B4，覆盖
                    // codecConfigUpdated 在连接建立阶段未回调/迟到的情况（极昼D）。
                    pendingIndependentMode = independentSpatialMode;
                    final int rearmMode = independentSpatialMode;
                    L2hcFeature.log("stage=indhvs_link event=reconnect_rearm addr=" + addr
                            + " mode=" + rearmMode);
                    for (final long delay : new long[]{600L, 1500L, 3000L, 6000L}) {
                        host.handler.postDelayed(() -> trySendIndependentModeAfterConnect(
                                host, device, addr, rearmMode, "reconnect+" + delay), delay);
                    }
                }
                mbb.onDeviceConnected(addr);
                L2hcFeature.log("stage=smart_audio event=target_connected connected=true addr=" + addr);
                sendSmartAudioState(host.context);
                if (hvsEnabled && HvsAssetInstaller.isReady()) {
                    HvsRateGuard.onTargetConnected(host, device);
                    // Bluetooth 重启后持久化的 HVS 仍开启时，等 A2DP/echo 握手完成再补发一次 scene。
                    host.handler.postDelayed(() -> {
                        if (hvsEnabled && HvsAssetInstaller.isReady() && hvsTargetConnected
                                && addr.equalsIgnoreCase(hvsTargetAddr)) {
                            sendHiechoScene(host, 17, "connected_retry");
                        }
                    }, 2500L);
                }

                if (!hvsWearManual) {
                    int resolved = HvsRoomMapper.wearingModeForProductName(
                            HvsTargets.safeDeviceName(device));
                    if (resolved >= 0 && resolved != hvsWearMode) {
                        setHvsWearMode(host.context, resolved, false);
                        L2hcFeature.log("stage=hvs_room event=wear_auto wear=" + resolved
                                + " wear_name=" + HvsRoomMapper.wearingName(resolved)
                                + " room_index=" + hvsRoom);
                    }
                }
            } else if (state == BluetoothProfile.STATE_DISCONNECTED) {
                if (addr != null && isTargetAddr(addr)) {
                    hvsTargetConnected = false;
                    if (hvsEnabled) HvsRateGuard.onTargetDisconnected();
                    if (independentSpatialMode != 0 || pendingIndependentMode != 0) {
                        // 独立空间音频是耳机侧持久模式，外部断连也保留状态与 L2HC 禁选，
                        // 回连后继续落在 AAC 并补发 B4；仅在显式关闭/HVS 接管/清除目标时清理（极昼D）。
                        int keepMode = independentSpatialMode != 0
                                ? independentSpatialMode : pendingIndependentMode;
                        pendingIndependentMode = keepMode;
                        L2hcFeature.log("stage=indhvs_link event=disconnect_keeps_pending addr="
                                + addr + " mode=" + keepMode + " pending_rearmed=1");
                    }
                    L2hcFeature.log("stage=smart_audio event=target_connected connected=false addr=" + addr);
                    sendSmartAudioState(host.context);
                }
                mbb.onDeviceDisconnected(device.getAddress());
            }
        });
    }

    private static void registerSmartAudioReceiver(final BluetoothHost host) {
        IntentFilter filter = new IntentFilter();
        filter.addAction(HuaweiSmartAudioBridge.ACTION_QUERY);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_QUALITY_SET);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_SPATIAL_SET);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_ROOM_SET);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_SPP_HEARTBEAT);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_SPP_RX);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_SPP_TX_RESULT);
        filter.addAction(HuaweiSmartAudioBridge.ACTION_HIECHO_SCENE);
        host.context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                if (intent == null) return;
                String sender = getSentFromPackage();
                if (!HuaweiSmartAudioBridge.PACKAGE.equals(sender)
                        && !(BuildConfig.DEBUG && "com.android.shell".equals(sender))) {
                    L2hcFeature.log("stage=smart_audio event=rejected_sender=" + sender);
                    return;
                }
                String action = intent.getAction();
                if (HuaweiSmartAudioBridge.ACTION_SPP_HEARTBEAT.equals(action)) {
                    // SmartAudio 进程存活且持有独占 SPP 时，MBB 让出 RFCOMM 通道，避免
                    // 数据通道反复被抢导致音效/手势/语音/佩戴等设备功能整行灰显（极昼D）。
                    String mac = HuaweiSmartAudioBridge.normalizeMac(
                            intent.getStringExtra(HuaweiSmartAudioBridge.EXTRA_SPP_MAC));
                    if (!isProxyTargetMac(mac)) {
                        L2hcFeature.log("stage=smart_audio_spp event=heartbeat_drop mac=" + mac
                                + " target=" + hvsTargetAddr);
                        return;
                    }
                    boolean ready = intent.getBooleanExtra(HuaweiSmartAudioBridge.EXTRA_SPP_READY, false);
                    long epoch = intent.getLongExtra(HuaweiSmartAudioBridge.EXTRA_SPP_EPOCH, -1L);
                    L2hcMbbSpatial.get().onSmartAudioHeartbeat(ready, epoch, mac);
                    return;
                }
                if (HuaweiSmartAudioBridge.ACTION_SPP_RX.equals(action)) {
                    String mac = HuaweiSmartAudioBridge.normalizeMac(
                            intent.getStringExtra(HuaweiSmartAudioBridge.EXTRA_SPP_MAC));
                    if (!isProxyTargetMac(mac)) {
                        L2hcFeature.log("stage=smart_audio_spp event=rx_drop mac=" + mac
                                + " target=" + hvsTargetAddr);
                        return;
                    }
                    byte[] frame = intent.getByteArrayExtra(HuaweiSmartAudioBridge.EXTRA_SPP_FRAME);
                    long epoch = intent.getLongExtra(HuaweiSmartAudioBridge.EXTRA_SPP_EPOCH, -1L);
                    L2hcMbbSpatial.get().onProxyFrame(epoch, mac, frame);
                    return;
                }
                if (HuaweiSmartAudioBridge.ACTION_SPP_TX_RESULT.equals(action)) {
                    long epoch = intent.getLongExtra(HuaweiSmartAudioBridge.EXTRA_SPP_EPOCH, -1L);
                    long txId = intent.getLongExtra(HuaweiSmartAudioBridge.EXTRA_SPP_TX_ID, -1L);
                    boolean ok = intent.getBooleanExtra(HuaweiSmartAudioBridge.EXTRA_SPP_TX_OK, false);
                    L2hcMbbSpatial.get().onProxyTxResult(epoch, txId, ok);
                    return;
                }

                if (HuaweiSmartAudioBridge.ACTION_HIECHO_SCENE.equals(action)) {
                    int scene = intent.getIntExtra(
                            HuaweiSmartAudioBridge.EXTRA_HIECHO_SCENE, 0);
                    sendHiechoScene(host, scene, "smart_audio");
                    return;
                }
                if (HuaweiSmartAudioBridge.ACTION_QUERY.equals(action)) {
                    sendSmartAudioState(ctx);
                    L2hcFeature.log("stage=smart_audio event=query sender=" + sender);
                    return;
                }
                if (HuaweiSmartAudioBridge.ACTION_QUALITY_SET.equals(action)) {
                    boolean preferred = intent.getBooleanExtra(
                            HuaweiSmartAudioBridge.EXTRA_QUALITY_PREFERRED, true);
                    if (!preferred && hvsEnabled) {
                        // HVS 开启期间锁定声音质量优先；拒绝旧版或竞态发来的连接质量优先（极昼D）。
                        L2hcFeature.log("stage=smart_audio_quality event=quality_set_lock"
                                + " from=false to=true addr=" + hvsTargetAddr);
                        preferred = true;
                    }
                    L2hcFeature.applySmartQuality(ctx, preferred);

                } else if (HuaweiSmartAudioBridge.ACTION_SPATIAL_SET.equals(action)) {
                    int mode = intent.getIntExtra(HuaweiSmartAudioBridge.EXTRA_SPATIAL_MODE, 0);
                    applySmartSpatial(ctx, mode, host);
                } else if (HuaweiSmartAudioBridge.ACTION_ROOM_SET.equals(action)) {
                    int room = intent.getIntExtra(HuaweiSmartAudioBridge.EXTRA_SPATIAL_ROOM, 0);
                    applySmartAudioRoom(ctx, room);
                }
                sendSmartAudioState(ctx);
                L2hcFeature.log("stage=smart_audio event=action=" + action + " sender=" + sender);
            }
        }, filter, null, host.handler, Context.RECEIVER_EXPORTED);
    }


    static boolean isEnabled() {
        return hvsEnabled;
    }

    static boolean isIndependentSpatialActive() {
        return independentSpatialMode != 0;
    }

    /** 清理独立空间音频联动状态并恢复 L2HC 参与选择（极昼D）。 */
    private static void clearIndependentSpatialState(String reason) {
        boolean wasActive = independentSpatialMode != 0 || pendingIndependentMode != 0;
        independentSpatialMode = 0;
        pendingIndependentMode = 0;
        HvsLinkGuard.setL2hcSelectable(true);
        if (wasActive) {
            L2hcFeature.log("stage=indhvs_link event=state_cleared reason=" + reason);
        }
    }

    /** 回退独立空间音频开启前，确保当前华为耳机已登记为目标（极昼D）。 */
    private static void ensureIndependentTarget(BluetoothHost host) {
        if (host == null) return;
        try {
            BluetoothDevice active = HvsTargets.activeDevice(host);
            if (active == null) return;
            String addr = HvsTargets.normalizeAddr(active.getAddress());
            if (addr == null) return;
            if (hvsTargetAddr != null && !isTargetAddr(addr)) return;
            if (hvsTargetAddr == null && !HvsTargets.isHuaweiHvsCandidate(active)) return;
            if (hvsTargetAddr == null) rememberTarget(active, "indhvs");
            if (!addr.equalsIgnoreCase(hvsTargetAddr)) return;
            boolean wasConnected = hvsTargetConnected;
            hvsTargetConnected = true;
            if (!wasConnected) {
                L2hcMbbSpatial.get().onDeviceConnected(addr);
                L2hcFeature.log("stage=smart_audio event=target_connected connected=true addr="
                        + addr + " reason=indhvs");
            }
        } catch (Throwable error) {
            L2hcFeature.log("stage=indhvs_link event=ensure_target_error err=" + error);
        }
    }

    /**
     * 独立空间音频开关联动 AAC/L2HC（极昼D）：开启先切 AAC 再发 2B B4；
     * 关闭先发 0，随后按用户的声音质量/连接质量优先偏好决定是否切回 L2HC：
     * 声音质量优先 → 切回 L2HC；连接质量优先 → 保持当前 AAC，不主动切回。
     */
    static void requestIndependentSpatialMode(BluetoothHost host, int mode, String reason) {
        if (mode < 0 || mode > 2) return;
        if (host == null) return;
        if (mode == 0) {
            final boolean wasActive = independentSpatialMode != 0 || pendingIndependentMode != 0;
            final boolean aacNow = activeCodecIsAac(host);
            final boolean qualityPreferred = L2hcFeature.effectiveSmartQualityPreferred();
            independentSpatialMode = 0;
            pendingIndependentMode = 0;
            L2hcFeature.log("stage=indhvs_link event=disable reason=" + reason
                    + " active=" + (wasActive ? 1 : 0) + " current_aac=" + (aacNow ? 1 : 0)
                    + " quality_pref=" + (qualityPreferred ? 1 : 0));
            if (!wasActive) {
                // 初始状态同步/重复关闭：只解除 L2HC 选择限制，不主动把当前 AAC 切回 L2HC（极昼D）。
                HvsLinkGuard.setL2hcSelectable(true);
                return;
            }
            L2hcMbbSpatial.get().requestIndependentMode(0, "indhvs_off:" + reason);
            if (qualityPreferred) {
                HvsLinkGuard.requestCodecToL2hc(host, "indhvs_off:" + reason);
            } else {
                // 连接质量优先：独立空间音频开启期间切到了 AAC，关闭后保持 AAC；
                // 只恢复 L2HC 可选，不主动切码，避免与用户偏好冲突并触发重连（极昼D）。
                HvsLinkGuard.setL2hcSelectable(true);
                L2hcFeature.log("stage=indhvs_link event=disable_keep_aac reason=" + reason
                        + " quality_pref=0 current_aac=" + (aacNow ? 1 : 0));
            }
            return;
        }
        ensureIndependentTarget(host);
        independentSpatialMode = mode;
        // 先置 pending：切 AAC 的 codec 回调可能早于 requestCodecToAac 返回，避免漏发 B4（极昼D）。
        pendingIndependentMode = mode;
        boolean requested = HvsLinkGuard.requestCodecToAac(host, "indhvs_on:" + reason);
        if (activeCodecIsAac(host)) {
            boolean stillPending = pendingIndependentMode == mode;
            if (stillPending) {
                pendingIndependentMode = 0;
                L2hcMbbSpatial.get().requestIndependentMode(
                        mode, "indhvs_on_already_aac:" + reason);
            }
            L2hcFeature.log("stage=indhvs_link event=enable_already_aac mode=" + mode
                    + " reason=" + reason + " sent=" + (stillPending ? 1 : 0));
            return;
        }
        L2hcFeature.log("stage=indhvs_link event=enable_request mode=" + mode
                + " reason=" + reason + " aac_switch_requested=" + (requested ? 1 : 0));
    }

    private static boolean activeCodecIsAac(BluetoothHost host) {
        try {
            BluetoothDevice device = HvsTargets.activeDevice(host);
            if (device == null) return false;
            BluetoothCodecStatus live = host.codecStatus(device);
            BluetoothCodecConfig current = live != null ? live.getCodecConfig() : null;
            return current != null
                    && current.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                    && !L2hcFeature.CODEC.matches(current);
        } catch (Throwable ignored) {
            return false;
        }
    }

    /** codec 回调：等目标耳机 AAC 真正生效后再补发独立空间音频模式（极昼D）。 */
    static void onCodecStatusChanged(BluetoothHost host, BluetoothDevice device,
                                     BluetoothCodecStatus status) {
        final int pending = pendingIndependentMode;
        if (pending <= 0 || status == null) return;
        // 多设备连接时只认已登记目标，避免别的耳机切 AAC 时把 B4 发到错误设备（极昼D）。
        if (device == null || !isTargetDevice(device)) {
            L2hcFeature.log("stage=indhvs_link event=aac_ready_skip_non_target addr="
                    + (device != null ? device.getAddress() : "?") + " target=" + hvsTargetAddr);
            return;
        }
        BluetoothCodecConfig current = status.getCodecConfig();
        if (current == null) return;
        boolean aac = current.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                && !L2hcFeature.CODEC.matches(current);
        if (!aac) return;
        sendIndependentModeNow(device, pending, "indhvs_after_aac");
    }

    /** 回连检查：目标链路已协商为 AAC 时补发一次独立空间音频模式（极昼D）。 */
    private static void trySendIndependentModeAfterConnect(BluetoothHost host,
            BluetoothDevice device, String addr, int rearmMode, String reason) {
        if (host == null || device == null) return;
        if (!hvsTargetConnected || independentSpatialMode != rearmMode) return;
        if (pendingIndependentMode != rearmMode || !isTargetDevice(device)) return;
        try {
            BluetoothCodecStatus status = host.codecStatus(device);
            if (status == null) return;
            BluetoothCodecConfig current = status.getCodecConfig();
            boolean aac = current != null
                    && current.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                    && !L2hcFeature.CODEC.matches(current);
            if (!aac) return;
            sendIndependentModeNow(device, rearmMode, reason);
        } catch (Throwable error) {
            L2hcFeature.log("stage=indhvs_link event=reconnect_send_error err=" + error);
        }
    }

    private static void sendIndependentModeNow(BluetoothDevice device, int mode, String reason) {
        if (device == null || mode <= 0) return;
        if (pendingIndependentMode != mode) return;
        pendingIndependentMode = 0;
        L2hcMbbSpatial.get().requestIndependentMode(mode, reason);
        L2hcFeature.log("stage=indhvs_link event=aac_ready_send_mode mode=" + mode
                + " addr=" + device.getAddress() + " reason=" + reason);
    }

    static int mode() {
        return hvsMode;
    }

    static String targetAddr() {
        return hvsTargetAddr;
    }

    static boolean isTargetDevice(BluetoothDevice device) {
        return HvsTargets.isTargetDevice(device, hvsTargetAddr);
    }

    static boolean isTargetAddr(String addr) {
        return HvsTargets.isTargetAddr(addr, hvsTargetAddr);
    }

    private static boolean isProxyTargetMac(String mac) {
        String target = hvsTargetAddr;
        return target != null && mac != null && target.equalsIgnoreCase(mac);
    }

    /**
     * HVS-Q4：受控清除已登记目标。仅在 HVS 关闭时允许，避免运行中把空间音频状态留给旧设备；
     * 清除后下一次候选/当前 L2HC 耳机连接才可重新登记，不主动向 SSC/ALED 发任何帧（极昼D）。
     */
    static synchronized boolean clearTarget(String reason) {
        if (hvsEnabled) {
            L2hcFeature.log("stage=hvs_target event=clear_skip reason=hvs_enabled");
            return false;
        }
        String old = hvsTargetAddr;
        if (old == null) {
            L2hcFeature.log("stage=hvs_target event=clear_noop reason=" + reason);
            return false;
        }
        if (independentSpatialMode != 0 || pendingIndependentMode != 0) {
            clearIndependentSpatialState("clear_target:" + reason);
        }
        hvsTargetAddr = null;
        hvsTargetConnected = false;
        SharedPreferences current = L2hcFeature.prefs;
        if (current != null) current.edit().remove(PREF_HVS_TARGET_ADDR).apply();
        syncTargetAddrToNative();
        L2hcMbbSpatial.get().onDeviceDisconnected(old);
        L2hcFeature.log("stage=hvs_target event=clear old=" + old + " reason=" + reason);
        return true;
    }

    /**
     * HVS-Q4：受控重新登记目标。只在当前无目标、HVS 关闭且设备确实是华为 HVS 候选时生效；
     * 已登记其他目标时保持锁定，不抢占（极昼D）。
     */
    static synchronized boolean reclaimTarget(BluetoothDevice device, String reason) {
        if (device == null) return false;
        if (hvsEnabled) {
            L2hcFeature.log("stage=hvs_target event=reclaim_skip reason=hvs_enabled");
            return false;
        }
        String addr = HvsTargets.normalizeAddr(device.getAddress());
        if (addr == null) return false;
        if (hvsTargetAddr != null && !addr.equalsIgnoreCase(hvsTargetAddr)) {
            L2hcFeature.log("stage=hvs_target event=reclaim_skip_locked addr=" + addr
                    + " target=" + hvsTargetAddr + " reason=" + reason);
            return false;
        }
        if (!HvsTargets.isHuaweiHvsCandidate(device)) {
            L2hcFeature.log("stage=hvs_target event=reclaim_skip_not_candidate addr=" + addr
                    + " reason=" + reason);
            return false;
        }
        rememberTarget(device, reason);
        return addr.equalsIgnoreCase(hvsTargetAddr);
    }

    static void rememberTarget(BluetoothDevice device, String reason) {
        if (device == null) return;
        String addr = HvsTargets.normalizeAddr(device.getAddress());
        if (addr == null) return;
        if (hvsTargetAddr != null && !addr.equalsIgnoreCase(hvsTargetAddr)) {
            // 目标已登记后锁定，目标离线时也不允许其他耳机覆盖（极昼D）。
            L2hcFeature.log("stage=hvs_target event=skip_locked addr=" + addr
                    + " target=" + hvsTargetAddr + " reason=" + reason);
            return;
        }
        if (hvsTargetAddr == null) {
            hvsTargetAddr = addr;
            hvsTargetConnected = false;
            SharedPreferences current = L2hcFeature.prefs;
            if (current != null) {
                current.edit().putString(PREF_HVS_TARGET_ADDR, addr).apply();
            }
            syncTargetAddrToNative();
            L2hcFeature.log("stage=hvs_target event=set addr=" + addr + " reason=" + reason);
        }
    }

    /** 把目标耳机地址同步给 native HID 链路修复，仅在目标地址变化时调用（极昼D）。 */
    private static void syncTargetAddrToNative() {
        String addr = hvsTargetAddr;
        if (addr == null) {
            L2hcNative.nativeSetHvsTargetAddr(null);
            return;
        }
        String[] parts = addr.split(":");
        if (parts.length != 6) {
            L2hcNative.nativeSetHvsTargetAddr(null);
            return;
        }
        byte[] raw = new byte[6];
        try {
            for (int i = 0; i < 6; i++) {
                raw[i] = (byte) Integer.parseInt(parts[i], 16);
            }
        } catch (Throwable ignored) {
            raw = null;
        }
        L2hcNative.nativeSetHvsTargetAddr(raw);
    }

    static void onL2hcCurrent(BluetoothHost host, BluetoothDevice device) {
        if (device == null) return;
        // 连接回调时设备名偶尔尚未就绪导致连接监听跳过；L2HC 已协商成功时补登记目标，
        // 并补做 MBB 会话/场景重试，避免升级后首连 HVS 不生效（极昼D）。
        if (!HvsTargets.isHuaweiHvsCandidate(device)) return;
        String addrNow = HvsTargets.normalizeAddr(device.getAddress());
        if (hvsTargetAddr != null && !isTargetAddr(addrNow)) {
            L2hcFeature.log("stage=hvs_control event=skip_non_target_l2hc addr=" + addrNow);
            return; // 不抢占已登记目标
        }
        if (hvsTargetAddr != null && hvsTargetConnected) return;
        rememberTarget(device, "l2hc_current");
        String targetNow = hvsTargetAddr;
        if (targetNow == null
                || !targetNow.equalsIgnoreCase(HvsTargets.normalizeAddr(device.getAddress()))) {
            return;
        }
        hvsTargetConnected = true;
        L2hcMbbSpatial.get().onDeviceConnected(targetNow);
        L2hcFeature.log("stage=smart_audio event=target_connected connected=true addr=" + targetNow
                + " reason=l2hc_current");
        sendSmartAudioState(host.context);
        if (hvsEnabled) {
            L2hcMbbSpatial.get().updateHvsState(true, hvsMode);
            host.handler.postDelayed(() -> {
                if (hvsEnabled && hvsTargetConnected) {
                    sendHiechoScene(host, 17, "l2hc_ready");
                }
            }, 1500L);
        }
    }

    static boolean isActuallyActive() {
        try {
            return hvsEnabled && L2hcNative.nativeHvsActive();
        } catch (Throwable ignored) {
            return false;
        }
    }

    static void sendHiechoScene(BluetoothHost host, int scene, String reason) {
        try {
            if (scene == 17 && !isActuallyActive()) {
                reason = reason + "_hvs_fallback";
                scene = 0;
            }
            // Hiecho AudioMgmt 场景只发给已记录的 HVS 目标设备；不能退回 activeDevice，
            // 否则双连接或 HVS 状态残留时会把 scene 发到 SSC / AAC-ELD 设备的通道（极昼D）。
            String addr = hvsTargetAddr;
            BluetoothDevice active = HvsTargets.activeDevice(host);
            if (addr == null && active != null && HvsTargets.isHuaweiHvsCandidate(active)) {
                rememberTarget(active, "scene_" + reason);
                addr = HvsTargets.normalizeAddr(active.getAddress());
            }
            if (addr == null) {
                L2hcFeature.log("stage=hvs_control event=hiecho_scene scene=" + scene
                        + " ok=false reason=" + reason + " skip=no_hvs_target");
                return;
            }
            byte[] raw = HvsTargets.macToRawAddress(addr);
            boolean ok = raw != null && L2hcNative.nativeSendHiechoAudioScene(raw, scene);
            L2hcFeature.log("stage=hvs_control event=hiecho_scene scene=" + scene + " ok=" + ok
                    + " reason=" + reason + " addr=" + addr);
        } catch (Throwable error) {
            L2hcFeature.log("stage=hvs_control event=hiecho_scene_error scene=" + scene
                    + " reason=" + reason + " error=" + error);
        }
    }

    private static void persistHvsEnabledMode() {
        SharedPreferences current = L2hcFeature.prefs;
        if (current != null) {
            current.edit()
                    .putBoolean(PREF_HVS_ENABLED, hvsEnabled)
                    .putInt(PREF_HVS_MODE, hvsMode)
                    .apply();
        }
    }

    /**
     * native 可能因资产/room 加载或运行时故障 fail-closed 把自身 enabled 清掉；
     * Java 侧必须同步回关闭，避免 UI、码率锁和 MBB 会话停留在开启态。
     * @return true 表示 native 仍处于激活状态（或尚未到可判断阶段）
     */
    private static boolean reconcileNativeActive(String reason) {
        return reconcileNativeActive(reason, false);
    }

    private static boolean reconcileNativeActive(String reason, boolean forceBeforeRestore) {
        if (!hvsEnabled || !HvsAssetInstaller.isReady()) return hvsEnabled;
        // 恢复落地前的普通状态上报不能把持久化的开启态误清掉；但显式开关/切房间已直接调用 native，
        // 必须立即核对 native 结果，不能被 hvsRestoreApplied 窗口掩盖失败（fail-closed）。
        if (!forceBeforeRestore && !hvsRestoreApplied) return hvsEnabled;
        refreshHvsFault(reason);
        if (isActuallyActive()) return true;
        L2hcFeature.log("stage=hvs_control event=native_inactive_disabled reason=" + reason
                + " fault=" + hvsFault);
        hvsEnabled = false;
        try {
            L2hcNative.nativeSetHvsEnabled(false);
        } catch (Throwable ignored) {
        }
        L2hcMbbSpatial.get().updateHvsState(false, hvsMode);
        persistHvsEnabledMode();
        try {
            if (hvsTargetAddr != null) {
                byte[] raw = HvsTargets.macToRawAddress(hvsTargetAddr);
                if (raw != null) L2hcNative.nativeSendHiechoAudioScene(raw, 0);
            }
        } catch (Throwable ignored) {
        }
        return false;
    }

    static void applySmartSpatial(Context ctx, int requestedMode, BluetoothHost host) {
        if (requestedMode < 0 || requestedMode > 2) {
            L2hcFeature.log("stage=smart_audio_spatial event=invalid_mode mode=" + requestedMode);
            return;
        }
        boolean enable = requestedMode != 0;
        if (hvsFallbackIndependent) {
            // 外置资产为空且内置资产关闭/不可用：HVS 不启用，交由 SmartAudio 普通空间音频卡片；
            // 开启先切 AAC 再发独立空间音频 B4，关闭先发 B4=0 再切回 L2HC（极昼D）。
            L2hcFeature.log("stage=smart_audio_spatial event=fallback_independent_block_hvs mode="
                    + requestedMode);
            if (enable || hvsEnabled) {
                hvsEnabled = false;
                L2hcNative.nativeSetHvsEnabled(false);
                persistHvsEnabledMode();
            }
            // 回退独立空间音频只用 B4 控制；清残留 HVS 跟踪时绝不能向耳机补发 2B58/A7，
            // 否则会与独立空间音频模式切换冲突并可能打断经典链路（极昼D）。
            L2hcMbbSpatial.get().dropHvsForIndependent("fallback_independent");
            requestIndependentSpatialMode(host, requestedMode, "smart_spatial");
            sendSmartAudioState(ctx);
            return;
        }
        if (enable && !HvsAssetInstaller.isReady()) {
            L2hcFeature.log("stage=smart_audio_spatial event=enable_blocked_asset_not_ready");
            if (!hvsRestoreApplied && hvsEnabled) {
                // 启动期资产仍在异步释放，保留已持久化的开启态等待 restore 重放；
                // 此时 SmartAudio 的状态同步不能把用户的 HVS 开关清掉。
                return;
            }
            hvsEnabled = false;
            L2hcNative.nativeSetHvsEnabled(false);
            L2hcMbbSpatial.get().updateHvsState(false, hvsMode);
            persistHvsEnabledMode();
            sendSmartAudioState(ctx);
            return;
        }
        boolean wasEnabled = hvsEnabled;
        int oldMode = hvsMode;
        if (enable) {
            // 高清空间音频（手机渲染）启用时退出独立空间音频联动状态，避免互斥残留（极昼D）。
            clearIndependentSpatialState("hvs_enable");
        }
        if (enable) hvsMode = requestedMode;
        if (hvsMode < 0 || hvsMode > 2) hvsMode = 2;
        hvsEnabled = enable;
        if (enable) {
            // 仅当当前设备是 HVS 候选设备（华为产品名命中或当前是 L2HC）时才更新目标，
            // 防止在 SSC / AAC-ELD 连接上误把非目标设备记为 HVS 目标（极昼D）。
            BluetoothDevice active = HvsTargets.activeDevice(host);
            if (active != null && (HvsTargets.isHuaweiHvsCandidate(active)
                    || HvsTargets.isActiveL2hc(host, active))) {
                rememberTarget(active, "spatial_enable");
                String activeAddr = HvsTargets.normalizeAddr(active.getAddress());
                if (activeAddr != null && activeAddr.equalsIgnoreCase(hvsTargetAddr)) {
                    hvsTargetConnected = true;
                }
            }
        }
        // 先写模式/房间再启用：enable 时 set_enabled 会按当前 g_room 一次性预加载；
        // disable 时无需再写 room，避免在已启用态触发无谓的 room_preloaded 日志。
        L2hcNative.nativeSetHvsMode(hvsMode);
        if (enable) L2hcNative.nativeSetHvsRoom(hvsRoom);
        L2hcNative.nativeSetHvsEnabled(hvsEnabled);
        refreshHvsFault(enable ? "spatial_enable" : "spatial_disable");
        if (hvsEnabled && !reconcileNativeActive("spatial_enable", true)) {
            // native fail-closed：不要把 Java 状态、码率锁、偏好或 SmartAudio UI 留在开启态。
            if (wasEnabled) HvsRateGuard.restore(host, "spatial_enable_failed");
            persistHvsEnabledMode();
            L2hcFeature.log("stage=smart_audio_spatial event=native_enable_failed"
                    + " enabled=false mode=" + hvsMode + " fault=" + hvsFault);
            sendSmartAudioState(ctx);
            return;
        }
        if (enable) {
            if (L2hcFeature.enableSmartQualityPreferenceFromHvs(ctx)) {
                // 不再对齐原厂的“仅激活期锁定”：开启 HVS 时直接把保存偏好改为声音质量优先，
                // 不改用户已选的 L2HC 码率档位（固定档/自适应档均保持）（极昼D）。
                pendingHvsQualityToast = true;
            }
            // 开启（或已开启时再点模式）统一把有效采样率切到 48 kHz，等价开发者选项选 48k。
            HvsRateGuard.enforce(host, wasEnabled ? "spatial_mode" : "spatial_enable");
        } else if (wasEnabled) {
            HvsRateGuard.restore(host, "spatial_disable");
        }
        // 官方 setLowLatencyMode 对 HVS 固定/跟随两种模式都开启，关闭 HVS 才恢复默认。
        sendHiechoScene(host, hvsEnabled ? 17 : 0, hvsEnabled ? "spatial_on" : "spatial_off");
        if (enable && (!wasEnabled || hvsMode != oldMode)) {
            // 开启或调整高清空间音频状态时，顺手关闭耳机侧独立空间音频，避免占用 L2HC/回落 AAC。
            L2hcMbbSpatial.get().requestIndependentOff(wasEnabled ? "mode_change" : "enable");
        }
        L2hcMbbSpatial.get().updateHvsState(hvsEnabled, hvsMode);
        persistHvsEnabledMode();
        HvsLinkGuard.syncPreferredCodec(host, hvsEnabled
                ? (wasEnabled && hvsMode != oldMode ? "spatial_mode" : "spatial_enable")
                : "spatial_disable");
        L2hcFeature.log("stage=smart_audio_spatial event=applied enabled=" + hvsEnabled
                + " mode=" + hvsMode + " user_room=" + hvsUserRoom
                + " room_index=" + hvsRoom + " wear=" + hvsWearMode);
    }

    static void applyHvsRoom(Context ctx, int room) {
        if (room < 0 || room > 24) {
            L2hcFeature.log("stage=hvs_room event=invalid_room room=" + room);
            return;
        }
        int previousRoom = hvsRoom;
        hvsRoom = room;
        L2hcNative.nativeSetHvsRoom(hvsRoom);
        refreshHvsFault("room");
        if (hvsEnabled && !reconcileNativeActive("room")) {
            HvsRateGuard.restore(null, "room_native_inactive");
        }
        SharedPreferences current = L2hcFeature.prefs;
        if (current != null) current.edit().putInt(PREF_HVS_ROOM, hvsRoom).apply();
        L2hcFeature.log("stage=hvs_room event=applied room_index=" + hvsRoom);
        if (hvsRoom != previousRoom && hvsEnabled && hvsMode == 1) {
            // 同属头部追踪的 4 个预设只换 room、不换 hvsMode；换预设也要重发 Follow 重置原点。
            L2hcMbbSpatial.get().requestRecenter("room_change");
        }
    }

    /**
     * SmartAudio 的声场模式（0..3）走模块已有的 25 组 HVS 房间逻辑：
     * 按 AAM ExtendedRoomModeUtil 规则把「用户声场 + 佩戴分组」换算为 0..24 的最终索引，
     * 再复用 nativeSetHvsRoom 重新加载对应 room_XX.bin（极昼D）。
     */
    static void applySmartAudioRoom(Context ctx, int userRoom) {
        int normalized = HvsRoomMapper.normalizeUserRoom(userRoom);
        int mapped = HvsRoomMapper.mapRoomIndex(normalized, hvsWearMode);
        int previousUserRoom = hvsUserRoom;
        hvsUserRoom = normalized;
        SharedPreferences current = L2hcFeature.prefs;
        if (current != null) {
            current.edit()
                    .putInt(PREF_HVS_USER_ROOM, hvsUserRoom)
                    .putInt(PREF_HVS_WEAR_MODE, hvsWearMode)
                    .apply();
        }
        if (hvsEnabled && normalized != previousUserRoom) {
            L2hcMbbSpatial.get().requestIndependentOff("room_change");
        }
        applyHvsRoom(ctx, mapped);
        L2hcFeature.log("stage=hvs_room event=smart_mapped user_room=" + normalized
                + " room_name=" + HvsRoomMapper.roomName(normalized)
                + " wear=" + hvsWearMode
                + " wear_name=" + HvsRoomMapper.wearingName(hvsWearMode)
                + " room_index=" + mapped);
    }

    static void setHvsWearMode(Context ctx, int wear, boolean manual) {
        hvsWearMode = HvsRoomMapper.clampWearingMode(wear);
        hvsWearManual = manual;
        SharedPreferences current = L2hcFeature.prefs;
        if (current != null) {
            current.edit()
                    .putInt(PREF_HVS_WEAR_MODE, hvsWearMode)
                    .putBoolean(PREF_HVS_WEAR_MANUAL, hvsWearManual)
                    .apply();
        }
        applySmartAudioRoom(ctx, hvsUserRoom);
        L2hcFeature.log("stage=hvs_room event=wear_changed wear=" + hvsWearMode
                + " wear_name=" + HvsRoomMapper.wearingName(hvsWearMode)
                + " manual=" + hvsWearManual);
    }

    static void sendSmartAudioState(Context ctx) {
        if (ctx == null) return;
        try {
            refreshHvsFault("state");
            if (hvsEnabled && HvsAssetInstaller.isReady() && !reconcileNativeActive("state")) {
                HvsRateGuard.restore(null, "state_native_inactive");
            }
            boolean hvsReady = hvsEnabled && HvsAssetInstaller.isReady() && isActuallyActive();
            boolean qualityEffective = L2hcFeature.smartQualityPreferred;

            boolean qualityAutoHvs = pendingHvsQualityToast;
            pendingHvsQualityToast = false;
            BroadcastOptions options = BroadcastOptions.makeBasic();
            options.setShareIdentityEnabled(true);
            Intent state = new Intent(HuaweiSmartAudioBridge.ACTION_STATE)
                    .setPackage(HuaweiSmartAudioBridge.PACKAGE)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_QUALITY_PREFERRED,
                            qualityEffective)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_QUALITY_MODE,
                            L2hcFeature.qualityMode)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_ENABLED,
                            hvsReady)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_SPATIAL_MODE,
                            hvsReady ? hvsMode
                                    : (hvsFallbackIndependent ? independentSpatialMode : 0))
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_MODE, hvsMode)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_SPATIAL_ROOM, hvsUserRoom)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_TARGET_ADDR, hvsTargetAddr)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_TARGET_CONNECTED,
                            hvsTargetConnected)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_FAULT, hvsFault)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_QUALITY_AUTO_HVS, qualityAutoHvs)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_HVS_FALLBACK, hvsFallbackIndependent);
            ctx.sendBroadcast(state, null, options.toBundle());
        } catch (Throwable error) {
            L2hcFeature.log("stage=smart_audio event=state_send_error error=" + error);
        }
    }

    /** 读取 native fail-closed 故障码并持久化；变化时记日志，随后由 state 广播同步 SmartAudio（极昼D）。 */
    static int refreshHvsFault(String reason) {
        final int fault;
        try {
            fault = L2hcNative.nativeHvsFault();
        } catch (Throwable error) {
            return hvsFault;
        }
        if (fault != hvsFault) {
            hvsFault = fault;
            SharedPreferences current = L2hcFeature.prefs;
            if (current != null) {
                current.edit().putInt(PREF_HVS_FAULT, fault).apply();
            }
            String name;
            int source;
            try {
                name = L2hcNative.nativeHvsFaultName();
                source = L2hcNative.nativeHvsSource();
            } catch (Throwable error) {
                name = "?";
                source = -1;
            }
            L2hcFeature.log("stage=hvs_fault event=changed code=" + fault
                    + " name=" + name + " source=" + source + " reason=" + reason);
        }
        return hvsFault;
    }

    static void debugSetMode(Context ctx, int mode) {
        if (mode < 0 || mode > 2) {
            L2hcFeature.log("stage=hvs_control event=invalid_mode mode=" + mode);
            return;
        }
        hvsMode = mode;
        L2hcNative.nativeSetHvsMode(hvsMode);
        L2hcMbbSpatial.get().updateHvsState(hvsEnabled, hvsMode);
        persistHvsEnabledMode();
        sendSmartAudioState(ctx);
    }

    static void debugSetWear(Context ctx, BluetoothHost host, int wear) {
        if (wear == -1) {
            // -1=清除手动覆盖，回到按连接设备名自动匹配（未命中则 default halfInEar）。
            String activeName = HvsTargets.safeDeviceName(HvsTargets.activeDevice(host));
            int resolved = HvsRoomMapper.wearingModeForProductName(activeName);
            if (resolved < 0) resolved = HvsRoomMapper.DEFAULT_WEAR;
            setHvsWearMode(ctx, resolved, false);
            sendSmartAudioState(ctx);
        } else if (wear < HvsRoomMapper.WEAR_IN_EAR || wear > HvsRoomMapper.WEAR_OTHERS) {
            L2hcFeature.log("stage=hvs_control event=invalid_wear wear=" + wear);
        } else {
            setHvsWearMode(ctx, wear, true);
            sendSmartAudioState(ctx);
        }
    }

    static String debugConfigLine() {
        return "hvs_enabled=" + hvsEnabled + " hvs_mode=" + hvsMode
                + " user_room=" + hvsUserRoom + " room_index=" + hvsRoom
                + " wear=" + hvsWearMode + " wear_name="
                + HvsRoomMapper.wearingName(hvsWearMode)
                + " fault=" + hvsFault
                + " fallback_independent=" + hvsFallbackIndependent;
    }
}