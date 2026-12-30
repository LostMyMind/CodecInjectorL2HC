// 作者：极昼D
package io.github.wxxsfxyzm.codecinjector.l2hc;

import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothDevice;
import android.media.AudioManager;
import android.os.Message;
import android.os.SystemClock;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import io.github.wxxsfxyzm.codecinjector.core.BluetoothHost;

/** HVS 与 L2HC 链路保护：HID 重连守卫 + AAC→L2HC 干净重连修复（极昼D）。 */
final class HvsLinkGuard {
    private static final long HVS_REPAIR_COOLDOWN_MS = 15000L;
    /** 主动断开后若迟迟收不到 DISCONNECTED 回调，允许下一次偏好切换重新发起而不是被 pending 卡死。 */
    private static final long PENDING_SWITCH_TIMEOUT_MS = 10000L;
    private static final Map<String, Long> switchAt = new ConcurrentHashMap<>();
    private static final Map<String, String> switchKind = new ConcurrentHashMap<>();
    private static final Map<String, BluetoothCodecConfig> pendingConfig = new ConcurrentHashMap<>();
    private static final Map<String, String> pendingKind = new ConcurrentHashMap<>();

    // 连接内原地 reconfig（路线移植自 PR magickual-5，AVDT 写存活验活与联动为极昼D）。
    private static final long INPLACE_CODEC_TIMEOUT_MS = 6000L;
    // 验活延迟必须明显大于停滞阈值，否则切码后写路径恰好冻结时
    // sinceWrite 还停在阈值以内，会把失败误判为成功（极昼D）。
    private static final long INPLACE_AAC_VERIFY_DELAY_MS = 2600L;
    private static final long INPLACE_AAC_STALL_MS = 2000L;
    private static final long INPLACE_L2HC_VERIFY_DELAY_MS = 2800L;
    private static final long INPLACE_L2HC_STALL_MS = 2200L;
    private static final long INPLACE_LOWER_FOLLOW_MS = 350L;
    private static final Map<String, BluetoothCodecConfig> inPlaceConfig = new ConcurrentHashMap<>();
    private static final Map<String, String> inPlaceKind = new ConcurrentHashMap<>();
    private static final Map<String, String> inPlaceReason = new ConcurrentHashMap<>();
    private static final Map<String, Runnable> inPlaceTimeout = new ConcurrentHashMap<>();
    private static final Map<String, Runnable> inPlaceFollow = new ConcurrentHashMap<>();
    private static final Map<String, Runnable> inPlaceVerify = new ConcurrentHashMap<>();
    private static final Map<String, Integer> inPlaceSeen = new ConcurrentHashMap<>();
    private static final Map<String, Integer> inPlacePreWriteAge = new ConcurrentHashMap<>();
    private static volatile int loggedAidlBypassState = -99;
    private static volatile Field hidInputDevicesField;

    private static boolean isAac(BluetoothCodecConfig cfg) {
        return cfg != null
                && cfg.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                && !L2hcFeature.CODEC.matches(cfg);
    }

    /** 控制 L2HC 是否参与 codec 选择（false=独立空间音频切 AAC 期间跳过 L2HC；极昼D）。 */
    static void setL2hcSelectable(boolean allowed) {
        try {
            L2hcNative.nativeSetL2hcSelectable(allowed);
            L2hcFeature.log("stage=l2hc_auto_select l2hc_selectable=" + (allowed ? 1 : 0));
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select l2hc_selectable_error=" + error);
        }
    }


    private static boolean inPlaceAllowed() {
        try {
            int state = L2hcNative.nativeAidlBypassState();
            if (state != loggedAidlBypassState) {
                loggedAidlBypassState = state;
                L2hcFeature.log("stage=l2hc_auto_select pref_inplace_gate_state=" + state);
            }
            return state > 0;
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_gate_error=" + error);
            return false;
        }
    }

    private HvsLinkGuard() {
    }

    /**
     * 蓝牙重启后 HyperOS 的 PhonePolicy / HID Host 会抢先用手机侧发起 HID 连接，
     * FreeClip 2 在这种时序下接受 interrupt 通道后 5ms 又自己用 L2CAP Disconnect
     * Request 关掉，随后按 2B59 上报的头追彻底失效；而由耳机自身发起 HID 时一切正常
     * （btsnoop 2026-12-23 10:17 vs 10:22）。
     * 注意：HID 拦截必须绑定 HVS 目标设备而不是 HVS 开关；否则蓝牙在 HVS 关闭时启动，
     * 手机侧 HID 建链会把通道做坏，之后再打开 HVS 也无法恢复（极昼D）。
     * 这里对目标音频设备始终拦截手机侧 connect(BluetoothDevice)，让 FreeClip 2 走
     * 耳机主动发起 HID 的路径；入站连接走 native 回调，不经过此方法，不受影响。
     */
    static void install(final BluetoothHost host) {
        try {
            Class<?> cls = Class.forName("com.android.bluetooth.hid.HidHostService",
                    false, host.classLoader);
            Method connect = null;
            for (Method candidate : cls.getDeclaredMethods()) {
                if (!candidate.getName().equals("connect")) continue;
                Class<?>[] params = candidate.getParameterTypes();
                if (params.length == 1 && params[0] == BluetoothDevice.class) {
                    connect = candidate;
                    break;
                }
            }
            if (connect == null) {
                L2hcFeature.log("stage=hvs_hid_guard event=method_missing");
                return;
            }
            final Method target = connect;
            final Class<?> connectReturn = target.getReturnType();
            host.xposed.hook(target).setExceptionMode(
                            io.github.libxposed.api.XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        BluetoothDevice device = (BluetoothDevice) chain.getArg(0);
                        String addr = device != null
                                ? HvsTargets.normalizeAddr(device.getAddress()) : null;
                        // 只拦截已登记的 HVS 目标，并且要求已开启 HVS 或设备是已实测
                        // FreeClip 型号；其它设备一律回退原生 HID 连接（极昼D）。
                        boolean isTarget = HvsController.isTargetAddr(addr)
                                && (HvsController.isEnabled()
                                        || HvsTargets.isVerifiedHvsModel(device));
                        if (isTarget) {
                            L2hcFeature.log("stage=hvs_hid_guard event=skip_phone_connect addr="
                                    + addr + " hvs=" + HvsController.isEnabled()
                                    + " name=" + HvsTargets.safeDeviceName(device));
                            // 按原方法返回类型返回，避免不同 ROM 的 void/int 签名下
                            // 返回 Boolean 触发类型转换异常而破坏 HID 原生路径。
                            if (connectReturn == boolean.class || connectReturn == Boolean.class) {
                                return Boolean.FALSE;
                            }
                            if (connectReturn == int.class || connectReturn == Integer.class) return 0;
                            return null;
                        }
                        return chain.proceed();
                    });
            final Class<?> hidClass = cls;
            Method stateChanged = null;
            for (Method candidate : cls.getDeclaredMethods()) {
                if (candidate.getName().equals("handleMessageConnectStateChanged")) {
                    Class<?>[] params = candidate.getParameterTypes();
                    if (params.length == 1 && params[0] == Message.class) {
                        stateChanged = candidate;
                        break;
                    }
                }
            }
            if (stateChanged != null) {
                host.xposed.hook(stateChanged).setExceptionMode(
                                io.github.libxposed.api.XposedInterface.ExceptionMode.PROTECTIVE)
                        .intercept(chain -> {
                            try {
                                seedHidInputDevice(chain.getThisObject(), hidClass,
                                        (Message) chain.getArg(0));
                            } catch (Throwable error) {
                                L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device_error error="
                                        + error);
                            }
                            return chain.proceed();
                        });
                L2hcFeature.log("stage=hvs_hid_guard state_guard=1");
            } else {
                L2hcFeature.log("stage=hvs_hid_guard event=state_method_missing");
            }
            L2hcFeature.log("stage=hvs_hid_guard installed=1");
        } catch (Throwable error) {
            L2hcFeature.log("stage=hvs_hid_guard event=install_error error=" + error);
        }
    }

    /** 统一的质量偏好切换入口：优先连接内 reconfig，失败/停滞回退断开重连（极昼D）。 */
    private static boolean requestPreferenceSwitch(BluetoothHost host, BluetoothDevice device,
                                                   BluetoothCodecConfig cfg, String kind,
                                                   String reason) {
        if (host == null || device == null || cfg == null) return false;
        final String addr = device.getAddress();
        BluetoothCodecConfig current = null;
        try {
            BluetoothCodecStatus live = host.codecStatus(device);
            if (live != null) current = live.getCodecConfig();
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_switch_status_error=" + error);
        }
        if (current != null) {
            boolean same = L2hcFeature.CODEC.matches(cfg)
                    ? L2hcFeature.CODEC.matches(current)
                    : (isAac(cfg) && isAac(current));
            if (same) {
                L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                        + " pref_switch_already kind=" + kind + " codec=" + cfg.getCodecType());
                return false;
            }
        }
        // 切 AAC 时把偏好优先级抬到 L2HC 槽位（1200000）之上，否则 native 选择仍会选回 L2HC。
        BluetoothCodecConfig effectiveCfg = cfg;
        if (isAac(cfg)) {
            try {
                int priority = Math.max(cfg.getCodecPriority(),
                        L2hcFeature.CODEC.preferencePriority() + 1000);
                effectiveCfg = BluetoothHost.codecConfigWithPriority(cfg,
                        cfg.getSampleRate(), priority);
            } catch (Throwable error) {
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_raise_error=" + error);
            }
        }
        long nowUp = SystemClock.uptimeMillis();
        if (pendingConfig.containsKey(addr)) {
            Long pendingSince = switchAt.get(addr);
            if (pendingSince == null || nowUp - pendingSince > PENDING_SWITCH_TIMEOUT_MS) {
                // 断开已发出但长时间没有 DISCONNECTED 回调：清掉超时 pending，按新请求重试。
                pendingConfig.remove(addr);
                pendingKind.remove(addr);
                switchAt.remove(addr);
                switchKind.remove(addr);
                L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                        + " pref_switch_pending_stale kind=" + kind);
            } else {
                // 上一次断开尚未回调时用户又切了偏好：直接覆盖目标偏好，复用同一次重连。
                pendingConfig.put(addr, cfg);
                pendingKind.put(addr, kind);
                switchKind.put(addr, kind);
                L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                        + " pref_switch_replace kind=" + kind + " codec=" + cfg.getCodecType());
                return true;
            }
        }
        Long last = switchAt.get(addr);
        String lastKind = switchKind.get(addr);
        // 独立空间音频的主动开关是用户操作，不受自动修复冷却时间限制；否则首次切换
        // 失败后 15 秒内再次点击会被直接忽略（极昼D）。
        boolean explicitSpatial = kind != null && kind.startsWith("indhvs_");
        if (!explicitSpatial && last != null && nowUp - last < HVS_REPAIR_COOLDOWN_MS
                && kind != null && kind.equals(lastKind)) {
            L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                    + " pref_switch_skip_recent kind=" + kind);
            return true;
        }
        switchAt.put(addr, nowUp);
        switchKind.put(addr, kind);
        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                + " pref_switch_request kind=" + kind + " codec=" + effectiveCfg.getCodecType()
                + " send_prio=" + effectiveCfg.getCodecPriority()
                + " inplace_gate=" + (inPlaceAllowed() ? 1 : 0));
        if (inPlaceAllowed() && tryInPlaceCodecSwitch(host, device, effectiveCfg, kind, reason)) {
            return true;
        }
        // 回退断开重连前：若目标是 L2HC 而当前 AAC 偏好被抬高过，先压低 AAC，
        // 否则回连时 native 仍会选回 AAC。
        if (L2hcFeature.CODEC.matches(effectiveCfg) && current != null && isAac(current)
                && current.getCodecPriority() > L2hcFeature.CODEC.preferencePriority()) {
            try {
                host.setCodecConfigPreference(device, BluetoothHost.codecConfigWithPriority(
                        current, current.getSampleRate(), 1001));
                L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                        + " pref_switch_lower_aac codec=" + current.getCodecType());
            } catch (Throwable error) {
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_lower_aac_error=" + error);
            }
        }
        return legacyDisconnectSwitch(host, device, effectiveCfg, kind, reason, true);
    }

    /** 连接内 AVDTP reconfig 快路径（原 PR 方案）；超时/写路径冻结由断开重连接管（极昼D）。 */
    private static boolean tryInPlaceCodecSwitch(BluetoothHost host, BluetoothDevice device,
                                                 BluetoothCodecConfig cfg, String kind,
                                                 String reason) {
        final String addr = device.getAddress();
        BluetoothCodecConfig current = null;
        try {
            BluetoothCodecStatus live = host.codecStatus(device);
            current = live != null ? live.getCodecConfig() : null;
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_status_error=" + error);
        }
        if (current == null) return false;
        final boolean targetL2hc = L2hcFeature.CODEC.matches(cfg);
        final boolean targetAac = isAac(cfg);
        if ((targetL2hc && L2hcFeature.CODEC.matches(current))
                || (targetAac && isAac(current))) {
            return false;
        }
        final boolean supersede = inPlaceConfig.containsKey(addr);
        cancelInPlace(host, addr);
        int preWriteAge = -1;
        try {
            preWriteAge = L2hcNative.nativeMsSinceLastWrite();
        } catch (Throwable ignored) {
        }
        final int preAge = preWriteAge;
        final BluetoothCodecConfig targetCfg = cfg;
        BluetoothCodecConfig sendCfg = cfg;
        boolean lowerAacPriority = false;
        try {
            if (targetL2hc && isAac(current)
                    && current.getCodecPriority() > L2hcFeature.CODEC.preferencePriority()) {
                // 上一次切 AAC 把 AAC 偏好抬到高于 L2HC；先压低 AAC 让栈重新选中 L2HC（极昼D）。
                sendCfg = BluetoothHost.codecConfigWithPriority(current,
                        current.getSampleRate(), 1001);
                lowerAacPriority = true;
            }
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_lower_cfg_error=" + error);
        }
        final BluetoothCodecConfig send = sendCfg;
        inPlacePreWriteAge.put(addr, preAge);
        inPlaceConfig.put(addr, targetCfg);
        inPlaceKind.put(addr, kind);
        inPlaceReason.put(addr, reason);
        final Runnable timeout = () -> onInPlaceTimeout(host, device, addr, targetCfg, kind, reason);
        inPlaceTimeout.put(addr, timeout);
        host.handler.postDelayed(timeout, INPLACE_CODEC_TIMEOUT_MS);
        if (lowerAacPriority) {
            final Runnable follow = () -> {
                if (!inPlaceConfig.containsKey(addr)) return;
                try {
                    host.setCodecConfigPreference(device, targetCfg);
                    L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                            + " pref_inplace_send_l2hc codec=" + targetCfg.getCodecType()
                            + " prio=" + targetCfg.getCodecPriority());
                } catch (Throwable error) {
                    L2hcFeature.log("stage=l2hc_auto_select pref_inplace_send_l2hc_error=" + error);
                }
            };
            inPlaceFollow.put(addr, follow);
            host.handler.postDelayed(follow, INPLACE_LOWER_FOLLOW_MS);
        }
        try {
            host.setCodecConfigPreference(device, send);
        } catch (Throwable error) {
            cancelInPlace(host, addr);
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_error=" + error);
            return false;
        }
        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                + " pref_inplace_request kind=" + kind + " from=" + current.getCodecType()
                + " to=" + targetCfg.getCodecType() + " send=" + send.getCodecType()
                + " prio=" + send.getCodecPriority() + " pre_write_age=" + preAge
                + " supersede=" + (supersede ? 1 : 0)
                + " lower_aac=" + (lowerAacPriority ? 1 : 0));
        return true;
    }

    private static void onInPlaceTimeout(BluetoothHost host, BluetoothDevice device, String addr,
                                         BluetoothCodecConfig cfg, String kind, String reason) {
        if (!inPlaceConfig.containsKey(addr)) return;
        cancelInPlace(host, addr);
        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " pref_inplace_timeout kind="
                + kind + " target=" + cfg.getCodecType() + " reason=" + reason);
        legacyDisconnectSwitch(host, device, cfg, kind, "inplace_timeout:" + reason, true);
    }

    /** codec 回调进入：原地切换看到目标 codec 后按目标做写路径/帧路验活（极昼D）。 */
    static void onCodecStatus(BluetoothHost host, BluetoothDevice device,
                              BluetoothCodecStatus status) {
        if (device == null || status == null) return;
        final String addr = device.getAddress();
        final BluetoothCodecConfig target = inPlaceConfig.get(addr);
        if (target == null) return;
        final BluetoothCodecConfig current = status.getCodecConfig();
        if (current == null) return;
        final boolean matched = L2hcFeature.CODEC.matches(target)
                ? L2hcFeature.CODEC.matches(current)
                : (isAac(target) && isAac(current));
        if (!matched) {
            L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                    + " pref_inplace_intermediate cur=" + current.getCodecType()
                    + " target=" + target.getCodecType());
            return;
        }
        if (inPlaceSeen.putIfAbsent(addr, 1) != null) return;
        cancelPendingTimers(host, addr);
        final String kind = inPlaceKind.get(addr);
        final String reason = inPlaceReason.get(addr);
        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " pref_inplace_codec_seen kind="
                + kind + " codec=" + current.getCodecType());
        final Runnable verify;
        if (isAac(target)) {
            verify = () -> verifyInPlaceAac(host, device, addr, target, kind, reason);
            host.handler.postDelayed(verify, INPLACE_AAC_VERIFY_DELAY_MS);
        } else {
            verify = () -> verifyInPlaceL2hc(host, device, addr, target, kind, reason);
            host.handler.postDelayed(verify, INPLACE_L2HC_VERIFY_DELAY_MS);
        }
        inPlaceVerify.put(addr, verify);
    }

    private static void verifyInPlaceAac(BluetoothHost host, BluetoothDevice device, String addr,
                                         BluetoothCodecConfig cfg, String kind, String reason) {
        if (!inPlaceConfig.containsKey(addr)) return;
        boolean musicActive = false;
        int sinceWrite = -1;
        long writeCount = -1;
        boolean a2dpPlaying = false;
        try {
            AudioManager am = (AudioManager) host.context.getSystemService("audio");
            if (am != null) musicActive = am.isMusicActive();
            sinceWrite = L2hcNative.nativeMsSinceLastWrite();
            writeCount = L2hcNative.nativeWriteReqCount();
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_verify_error=" + error);
        }
        try {
            a2dpPlaying = host.isA2dpPlaying(device);
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_playing_error=" + error);
        }
        Integer preAgeBox = inPlacePreWriteAge.get(addr);
        int preAge = preAgeBox != null ? preAgeBox : 0x7fffffff;
        boolean streamWasActive = preAge <= 1000;
        if (musicActive && streamWasActive && sinceWrite > INPLACE_AAC_STALL_MS && !a2dpPlaying) {
            L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                    + " pref_inplace_stalled target=aac music_active=1 pre_write_age=" + preAge
                    + " ms_since_write=" + sinceWrite + " write_count=" + writeCount
                    + " a2dp_playing=0 kind=" + kind);
            cancelInPlace(host, addr);
            legacyDisconnectSwitch(host, device, cfg, kind, "inplace_aac_stalled:" + reason, true);
            return;
        }
        if (musicActive && streamWasActive && sinceWrite > INPLACE_AAC_STALL_MS) {
            // AAC 切到堆栈 offload 后软件 TX 写计数会停止，实际由 QTI offload 发包；
            // 只要 A2DP 已进入 PLAYING，就不能按写计数停滞误判为失败（极昼D）。
            L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                    + " pref_inplace_offload_playing target=aac music_active=1 pre_write_age=" + preAge
                    + " ms_since_write=" + sinceWrite + " write_count=" + writeCount
                    + " a2dp_playing=1 kind=" + kind);
        }
        finishInPlace(host, addr, cfg, kind, "aac music_active=" + (musicActive ? 1 : 0)
                + " pre_write_age=" + preAge + " ms_since_write=" + sinceWrite
                + " write_count=" + writeCount + " a2dp_playing=" + (a2dpPlaying ? 1 : 0));
    }

    private static void verifyInPlaceL2hc(BluetoothHost host, BluetoothDevice device, String addr,
                                          BluetoothCodecConfig cfg, String kind, String reason) {
        if (!inPlaceConfig.containsKey(addr)) return;
        boolean musicActive = false;
        int sinceFrame = -1;
        try {
            AudioManager am = (AudioManager) host.context.getSystemService("audio");
            if (am != null) musicActive = am.isMusicActive();
            sinceFrame = L2hcNative.nativeMsSinceLastFrame();
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select pref_inplace_verify_error=" + error);
        }
        Integer preAgeBox = inPlacePreWriteAge.get(addr);
        int preAge = preAgeBox != null ? preAgeBox : 0x7fffffff;
        boolean streamWasActive = preAge <= 1000;
        if (musicActive && streamWasActive && sinceFrame > INPLACE_L2HC_STALL_MS) {
            L2hcFeature.log("stage=l2hc_auto_select addr=" + addr
                    + " pref_inplace_stalled target=l2hc music_active=1 pre_write_age=" + preAge
                    + " ms_since_frame=" + sinceFrame + " kind=" + kind);
            cancelInPlace(host, addr);
            legacyDisconnectSwitch(host, device, cfg, kind, "inplace_l2hc_stalled:" + reason, true);
            return;
        }
        finishInPlace(host, addr, cfg, kind, "l2hc music_active=" + (musicActive ? 1 : 0)
                + " pre_write_age=" + preAge + " ms_since_frame=" + sinceFrame);
    }

    private static void finishInPlace(BluetoothHost host, String addr, BluetoothCodecConfig cfg,
                                      String kind, String detail) {
        cancelInPlace(host, addr);
        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " pref_inplace_ok kind=" + kind
                + " codec=" + cfg.getCodecType() + " detail=" + detail);
    }

    private static void cancelPendingTimers(BluetoothHost host, String addr) {
        if (host != null) {
            Runnable timeout = inPlaceTimeout.remove(addr);
            if (timeout != null) host.handler.removeCallbacks(timeout);
            Runnable follow = inPlaceFollow.remove(addr);
            if (follow != null) host.handler.removeCallbacks(follow);
        } else {
            inPlaceTimeout.remove(addr);
            inPlaceFollow.remove(addr);
        }
    }

    private static void cancelInPlace(BluetoothHost host, String addr) {
        cancelPendingTimers(host, addr);
        if (host != null) {
            Runnable verify = inPlaceVerify.remove(addr);
            if (verify != null) host.handler.removeCallbacks(verify);
        } else {
            inPlaceVerify.remove(addr);
        }
        inPlaceConfig.remove(addr);
        inPlaceKind.remove(addr);
        inPlaceReason.remove(addr);
        inPlaceSeen.remove(addr);
        inPlacePreWriteAge.remove(addr);
    }

    /** 查找 codec 配置：优先 selectable；耳机主动回连未完成能力发现时退回本地能力（极昼D）。 */
    private static BluetoothCodecConfig findCodecConfig(BluetoothCodecStatus live, int codecType) {
        if (live == null) return null;
        for (BluetoothCodecConfig candidate : live.getCodecsSelectableCapabilities()) {
            if (candidate.getCodecType() == codecType) return candidate;
        }
        for (BluetoothCodecConfig candidate : live.getCodecsLocalCapabilities()) {
            if (candidate.getCodecType() == codecType) return candidate;
        }
        return null;
    }

    /** 独立空间音频联动：请求切 AAC（先用原地快路径，失败自动回退断开重连，极昼D）。 */
    static boolean requestCodecToAac(BluetoothHost host, String reason) {
        if (host == null) return false;
        try {
            BluetoothDevice device = HvsTargets.activeDevice(host);
            if (device == null) return false;
            if (!HvsController.isTargetDevice(device)
                    && !HvsTargets.isHuaweiHvsCandidate(device)) return false;
            BluetoothCodecStatus live = host.codecStatus(device);
            if (live == null) return false;
            BluetoothCodecConfig current = live.getCodecConfig();
            // 独立空间音频需要 AAC：先让 L2HC 退出选择，避免 1200000 槽位优先级压过 AAC（极昼D）。
            setL2hcSelectable(false);
            if (isAac(current)) return false;
            BluetoothCodecConfig aac = null;
            boolean aacFromLocal = false;
            for (BluetoothCodecConfig candidate : live.getCodecsSelectableCapabilities()) {
                if (candidate.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                        && !L2hcFeature.CODEC.matches(candidate)) {
                    aac = candidate;
                    break;
                }
            }
            if (aac == null) {
                // 蓝牙进程重启后耳机常主动回连，AVDTP 未跑完能力发现，selectable 列表为空；
                // 此时仍可从本地能力取 AAC 下发偏好，不能误判为“不支持 AAC”而放弃切码（极昼D）。
                for (BluetoothCodecConfig candidate : live.getCodecsLocalCapabilities()) {
                    if (candidate.getCodecType() == BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC
                            && !L2hcFeature.CODEC.matches(candidate)) {
                        aac = candidate;
                        aacFromLocal = true;
                        break;
                    }
                }
            }
            if (aac == null) {
                setL2hcSelectable(true);
                L2hcFeature.log("stage=l2hc_auto_select addr=" + device.getAddress()
                        + " reason=" + reason + " indhvs_aac_not_selectable=1");
                return false;
            }
            if (aacFromLocal) {
                L2hcFeature.log("stage=l2hc_auto_select addr=" + device.getAddress()
                        + " reason=" + reason + " indhvs_aac_from_local=1");
            }
            int sampleRate = aac.getSampleRate() != 0 ? aac.getSampleRate()
                    : BluetoothCodecConfig.SAMPLE_RATE_44100;
            BluetoothCodecConfig cfg = BluetoothHost.codecConfigWithPriority(aac, sampleRate,
                    Math.max(aac.getCodecPriority(), L2hcFeature.CODEC.preferencePriority() + 1000));
            return requestPreferenceSwitch(host, device, cfg, "indhvs_aac", reason);
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select indhvs_aac_error=" + error);
            return false;
        }
    }

    /** 独立空间音频关闭联动：请求切回 L2HC（极昼D）。 */
    static boolean requestCodecToL2hc(BluetoothHost host, String reason) {
        if (host == null) return false;
        setL2hcSelectable(true);
        try {
            BluetoothDevice device = HvsTargets.activeDevice(host);
            if (device == null) return false;
            if (!HvsController.isTargetDevice(device)
                    && !HvsTargets.isHuaweiHvsCandidate(device)) return false;
            BluetoothCodecStatus live = host.codecStatus(device);
            if (live == null) return false;
            BluetoothCodecConfig current = live.getCodecConfig();
            if (L2hcFeature.CODEC.matches(current)) return false;
            BluetoothCodecConfig l2hc = findCodecConfig(live, L2hcFeature.CODEC.index);
            if (l2hc == null) {
                L2hcFeature.log("stage=l2hc_auto_select addr=" + device.getAddress()
                        + " reason=" + reason + " indhvs_l2hc_not_selectable=1");
                return false;
            }
            int rateHz = HvsRateGuard.effectiveRateHz(device);
            BluetoothCodecConfig cfg = BluetoothHost.codecConfig(l2hc,
                    L2hcFeature.sampleRateBit(rateHz));
            return requestPreferenceSwitch(host, device, cfg, "indhvs_l2hc", reason);
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select indhvs_l2hc_error=" + error);
            return false;
        }
    }

    /** 干净重连路径：写入偏好并断开 A2DP 后回连（极昼D）。 */

    private static boolean legacyDisconnectSwitch(BluetoothHost host, BluetoothDevice device,
                                                   BluetoothCodecConfig cfg, String kind,
                                                   String reason, boolean writePreset) {
        final String addr = device.getAddress();
        pendingConfig.put(addr, cfg);
        pendingKind.put(addr, kind);

        L2hcFeature.log("stage=l2hc_auto_select addr=" + addr + " reason=" + reason
                + " pref_switch_fallback_disconnect kind=" + kind + " codec=" + cfg.getCodecType());
        if (writePreset && !L2hcFeature.CODEC.matches(cfg)) {
            // 本 ROM 在 A2DP 断开状态调用 setCodecConfigPreference 会返回 NOT_READY（22:49 实测），
            // 非默认优先级的 AAC 必须在连接态先写入偏好，再断开回连（极昼D）。
            try {
                host.setCodecConfigPreference(device, cfg);
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_preset addr=" + addr
                        + " kind=" + kind + " codec=" + cfg.getCodecType());
            } catch (Throwable error) {
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_preset_error=" + error);
            }
        }
        try {
            if (!host.disconnectA2dp(device)) {
                pendingConfig.remove(addr);
                pendingKind.remove(addr);

                switchAt.remove(addr);
                switchKind.remove(addr);
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_disconnect_rejected addr=" + addr
                        + " kind=" + kind);
                return false;
            }
            L2hcFeature.log("stage=l2hc_auto_select pref_switch_disconnect_sent addr=" + addr
                    + " kind=" + kind);
            return true;
        } catch (Throwable error) {
            pendingConfig.remove(addr);
            pendingKind.remove(addr);

            switchAt.remove(addr);
            switchKind.remove(addr);
            L2hcFeature.log("stage=l2hc_auto_select pref_switch_disconnect_error=" + error);
            return false;
        }
    }

    /** @return true 表示该设备是 HVS 目标且本轮已按 HVS 策略处理（不写 respect_peer）。 */
    static boolean tryRepairToL2hc(BluetoothHost host, BluetoothDevice device,
                                   BluetoothCodecStatus live, int savedRateHz, String reason) {
        if (!HvsController.isEnabled() || !HvsController.isTargetDevice(device)) return false;
        setL2hcSelectable(true);
        if (HvsController.targetAddr() == null) {
            HvsController.rememberTarget(device, "auto_repair");
        }
        BluetoothCodecConfig repairCfg = null;
        for (BluetoothCodecConfig candidate : live.getCodecsSelectableCapabilities()) {
            if (L2hcFeature.CODEC.matches(candidate)) {
                try {
                    repairCfg = BluetoothHost.codecConfig(candidate,
                            L2hcFeature.sampleRateBit(savedRateHz));
                } catch (Throwable error) {
                    L2hcFeature.log("stage=l2hc_auto_select repair_cfg_error=" + error);
                }
                break;
            }
        }
        if (repairCfg == null) {
            // 没有可用的 L2HC 候选时不要盲目断开 A2DP，否则只会把设备打断又回到原 codec（极昼D）。
            L2hcFeature.log("stage=l2hc_auto_select addr=" + device.getAddress()
                    + " index=" + L2hcFeature.CODEC.index + " reason=" + reason
                    + " hvs_repair_skip_no_candidate=1");
            return false;
        }
        return requestPreferenceSwitch(host, device, repairCfg, "hvs_repair", reason);
    }

    /**
     * 只在需要走 L2HC（HVS 开启或用户明确声音质量优先）时确保/修复到 L2HC。
     * 连接质量优先只下发耳机侧设置、允许耳机主动 AAC 抢跑；模块不再主动把
     * L2HC 切到 AAC，也不在重连后强制回切（极昼D）。
     * 只处理 HVS 目标或华为 HVS 候选设备，不碰 SSC/AAC-ELD/其它设备。
     */
    static boolean syncPreferredCodec(BluetoothHost host, String reason) {
        if (host == null) return false;
        try {
            if (HvsController.isIndependentSpatialActive()) return false;
            if (!L2hcFeature.effectiveSmartQualityPreferred()) return false;
            setL2hcSelectable(true);
            BluetoothDevice device = HvsTargets.activeDevice(host);
            if (device == null) return false;
            // 已登记目标时严格只处理目标本身；只有尚未登记目标时才允许 FreeClip 候选
            // 兜底，避免目标离线时误切另一副华为耳机的 codec（极昼D）。
            if (!HvsController.isTargetDevice(device)) {
                if (HvsController.targetAddr() != null
                        || !HvsTargets.isHuaweiHvsCandidate(device)) {
                    return false;
                }
            }
            BluetoothCodecStatus live = host.codecStatus(device);
            BluetoothCodecConfig current = live != null ? live.getCodecConfig() : null;
            if (current == null) return false;
            if (L2hcFeature.CODEC.matches(current)) return false;
            BluetoothCodecConfig l2hc = findCodecConfig(live, L2hcFeature.CODEC.index);
            if (l2hc == null) {
                L2hcFeature.log("stage=l2hc_auto_select addr=" + device.getAddress()
                        + " reason=" + reason + " pref_switch_skip_no_l2hc=1");
                return false;
            }
            BluetoothCodecConfig cfg = BluetoothHost.codecConfig(l2hc,
                    L2hcFeature.sampleRateBit(HvsRateGuard.effectiveRateHz(device)));
            if (HvsController.targetAddr() == null) {
                HvsController.rememberTarget(device, "quality_pref");
            }
            return requestPreferenceSwitch(host, device, cfg, "quality_l2hc", reason);
        } catch (Throwable error) {
            L2hcFeature.log("stage=l2hc_auto_select sync_preferred_error=" + error);
            return false;
        }
    }

    static void onDeviceDisconnected(BluetoothHost host, BluetoothDevice device) {
        if (device == null) return;
        final String addr = device.getAddress();
        // 外部断连时取消尚未完成的原地切码计时/验活，避免超时后对已断开设备再触发回退（极昼D）。
        cancelInPlace(host, addr);
        final BluetoothCodecConfig cfg = pendingConfig.remove(addr);
        final String kind = pendingKind.remove(addr);
        if (cfg == null) return;
        L2hcFeature.log("stage=l2hc_auto_select pref_switch_disconnected addr=" + addr
                + " kind=" + kind);
        final boolean l2hcTarget = L2hcFeature.CODEC.matches(cfg);
        host.handler.postDelayed(() -> {
            if (l2hcTarget) {
                try {
                    // L2HC 本就在 native 层是最高优先级，这里写偏好只是兜底；
                    // 断开态失败也不影响回连选回 L2HC。
                    host.setCodecConfigPreference(device, cfg);
                    L2hcFeature.log("stage=l2hc_auto_select pref_switch_pref_set addr=" + addr
                            + " kind=" + kind + " codec=" + cfg.getCodecType());
                } catch (Throwable error) {
                    L2hcFeature.log("stage=l2hc_auto_select pref_switch_pref_error=" + error);
                }
            }
            try {
                if (!host.connectA2dp(device)) {
                    L2hcFeature.log("stage=l2hc_auto_select pref_switch_connect_rejected addr=" + addr
                            + " kind=" + kind);
                    return;
                }
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_connect_sent addr=" + addr
                        + " kind=" + kind);
            } catch (Throwable error) {
                L2hcFeature.log("stage=l2hc_auto_select pref_switch_connect_error=" + error);
            }
        }, 800);
    }

    /**
     * btif_hh_connect 的 resume 路径会让 native 回调 connection_state_cb(state=1/2)，
     * 但 Java HidHostService 的 InputDevice Map 里没有目标耳机的 InputDevice，
     * 会打印 "Disconnect and unknown inputDevice" 并立刻 nativeDisconnect 把 HID 通道关掉。
     * 在原始 handleMessageConnectStateChanged 执行前为目标耳机补建 InputDevice，
     * 让正常状态机处理 CONNECTING/CONNECTED（极昼D）。
     */
    private static void seedHidInputDevice(Object service, Class<?> cls, Message message) {
        if (service == null || message == null || !(message.obj instanceof byte[])) return;
        final int state = message.arg2;
        if (state != 1 && state != 2) return;
        Object adapterService = invokeMethod(service, "getAdapterService", new Class<?>[0], new Object[0]);
        if (adapterService == null) return;
        BluetoothDevice device = null;
        try {
            Object result = invokeMethod(adapterService, "getDeviceFromByte",
                    new Class<?>[]{byte[].class}, new Object[]{message.obj});
            if (result instanceof BluetoothDevice) device = (BluetoothDevice) result;
        } catch (Throwable ignored) {
        }
        if (device == null) return;
        String addr = HvsTargets.normalizeAddr(device.getAddress());
        String target = HvsController.targetAddr();
        if (target == null || addr == null || !target.equalsIgnoreCase(addr)) return;
        try {
            Field field = resolveInputDevicesField(service, cls);
            if (field == null) {
                L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device_field_missing class="
                        + cls.getName());
                return;
            }
            field.setAccessible(true);
            Object mapObj = field.get(service);
            if (!(mapObj instanceof Map)) return;
            Map<?, ?> map = (Map<?, ?>) mapObj;
            if (map.containsKey(device)) return;
            invokeMethod(service, "getOrCreateInputDevice",
                    new Class<?>[]{BluetoothDevice.class}, new Object[]{device});
            L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device addr=" + addr
                    + " state=" + state);
        } catch (Throwable error) {
            L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device_error error=" + error);
        }
    }

    /**
     * 动态解析 HidHostService 保存 InputDevice 的 Map 字段：优先取唯一 Map 字段；
     * 若存在多个，则只接受当前键中包含 BluetoothDevice 的唯一候选，否则 fail-closed（极昼D）。
     */
    private static Field resolveInputDevicesField(Object service, Class<?> cls) {
        Field cached = hidInputDevicesField;
        if (cached != null && cached.getDeclaringClass().isAssignableFrom(cls)) return cached;
        List<Field> mapFields = new ArrayList<>();
        for (Class<?> c = cls; c != null && c != Object.class; c = c.getSuperclass()) {
            for (Field f : c.getDeclaredFields()) {
                if (Modifier.isStatic(f.getModifiers())) continue;
                if (Map.class.isAssignableFrom(f.getType())) mapFields.add(f);
            }
        }
        if (mapFields.size() == 1) {
            hidInputDevicesField = mapFields.get(0);
            return mapFields.get(0);
        }
        Field chosen = null;
        for (Field f : mapFields) {
            try {
                f.setAccessible(true);
                Object value = f.get(service);
                if (!(value instanceof Map)) continue;
                Map<?, ?> map = (Map<?, ?>) value;
                for (Object key : map.keySet()) {
                    if (key instanceof BluetoothDevice) {
                        if (chosen != null) {
                            L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device_field_ambiguous n="
                                    + mapFields.size());
                            return null;
                        }
                        chosen = f;
                        break;
                    }
                }
            } catch (Throwable ignored) {
            }
        }
        if (chosen == null) {
            L2hcFeature.log("stage=hvs_hid_guard event=seed_input_device_field_ambiguous n="
                    + mapFields.size());
            return null;
        }
        hidInputDevicesField = chosen;
        return chosen;
    }

    private static Object invokeMethod(Object target, String name, Class<?>[] params, Object[] args) {
        Class<?> c = target.getClass();
        while (c != null) {
            try {
                Method method = c.getDeclaredMethod(name, params);
                method.setAccessible(true);
                return method.invoke(target, args);
            } catch (NoSuchMethodException e) {
                c = c.getSuperclass();
            } catch (Throwable e) {
                return null;
            }
        }
        return null;
    }
}