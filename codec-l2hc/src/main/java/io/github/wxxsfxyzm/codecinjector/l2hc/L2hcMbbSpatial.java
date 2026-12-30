// 作者：极昼D
package io.github.wxxsfxyzm.codecinjector.l2hc;

import android.app.BroadcastOptions;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.SystemClock;
import android.util.Log;

import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * FreeClip 2 / 华为耳机 MBB over SPP 客户端（极昼D）。
 *
 * <p>运行在 com.android.bluetooth 进程内（由 L2hcFeature 调用），职责：
 * <ul>
 *   <li>跟随模式（HVS mode=1）下建立 SPP 长连接，发 {@code 2B 58 01 01 01} 开 IMU，
 *       接收 {@code 2B 59} 四元数并写入 native HVS；3.2 s 无上报重试最多 3 次；</li>
 *   <li>发 {@code 2B A7} 空间状态同步，默认按 16.0.11.331 追加 OS 版本 TLV，
 *       可通过广播切回 15 短帧；</li>
 *   <li>开启/调整 HVS 时发送 {@code 2B B4} 关闭耳机侧独立空间音频，避免占用 L2HC/回落 AAC。</li>
 * </ul>
 *
 * <p>所有 SPP I/O 都在后台线程，绝不阻塞蓝牙主线程。
 */
public final class L2hcMbbSpatial {
    private static final String TAG = "CodecInjector";
    private static final L2hcMbbSpatial INSTANCE = new L2hcMbbSpatial();

    private static final long RECONNECT_DELAY_MS = 2500L;
    // 状态机规则统一收敛到 HvsImuPolicy（与 SmartAudio 桥接共用，极昼D）。
    private static final long HVS_STOP_DEBOUNCE_MS = HvsImuPolicy.STOP_DEBOUNCE_MS;

    public interface MacResolver {
        String resolveActiveMac();
    }

    private volatile Context context;
    private volatile MacResolver macResolver;
    private volatile boolean configured;

    private final Object lifecycleLock = new Object();
    private volatile boolean trackingRequested;
    volatile boolean explicitTracking;
    volatile boolean hvsEnabled;
    volatile int hvsMode = 2;
    private volatile long trackingGeneration;
    private volatile String currentMac;
    // 目标耳机连接地址（即使未启动 HVS 跟踪也保留，供回退独立空间音频复用 SmartAudio SPP 代理；极昼D）。
    private volatile String connectedMac;
    private volatile String requestedMac;
    private volatile String requestedUuid;
    private volatile Thread trackThread;
    volatile HvsMbbSession activeSession;
    // 开启/调整 HVS 时排队的一次性“关闭耳机独立空间音频”请求（极昼D）。
    private volatile boolean pendingIndependentOff;
    // 独立空间音频模式下发（极昼D）：AAC 链路切好后由 HvsController 调 requestIndependentMode；
    // SmartAudio 持有 SPP 时等 proxy ready 后补发。
    private volatile int pendingIndependentMode = -1;
    private volatile String pendingIndependentReason;    // debug 探测标签：非空时把 SmartAudio 代理转发的帧也打印到日志（极昼D）。
    private volatile String debugProbeLabel;
    // HVS 编码流（AudioEffect）状态与 2B58 归零状态（极昼D，对齐官方）。
    volatile Handler mainHandler;
    private volatile ExecutorService streamExecutor;
    // HVS 流/Follow 状态机（蓝牙进程侧实例，与 SmartAudio 共用同一套规则，极昼D）。
    private final HvsImuController imu = new HvsImuController(this);
    // HVS-Q2：播放活动监测独立成类，策略常量与轮询收口在一处（极昼D）。
    private final HvsPlaybackMonitor playbackMonitor = new HvsPlaybackMonitor(
            new HvsPlaybackMonitor.Callbacks() {
                @Override public boolean isEnabled() { return hvsEnabled; }
                @Override public boolean isStreamActive() { return imu.policy().isStreamActive(); }
                @Override public long lastStreamStartAt() { return imu.policy().lastStreamStartAt(); }
                @Override public void log(String message) { L2hcMbbSpatial.this.log(message); }
                @Override public void onAudibleStart(long frameAt) {
                    onHvsStreamState(true, frameAt);
                }
                @Override public void onAudibleStop(long stopAt) {
                    onHvsStreamState(false, stopAt);
                }
            });

    // 16.0.11.331 的 2B A7 版本 TLV 控制；默认按 16 格式，广播可切回 15 短帧。
    // 华为智慧音频进程存活/持有 SPP 数据通道时，MBB 主动让出独占的 RFCOMM 通道，
    // 由 SmartAudio 桥接通过该通道代理 IMU 指令与四元数回传（极昼D）。
    // owner/epoch/txId/回执统一收敛到 HvsSppRouter（HVS-Q1，极昼D）。
    final HvsSppRouter sppRouter = new HvsSppRouter(SystemClock::elapsedRealtime);
    private long imuReportCount;
    private long lastBulkRxLogAt;
    private volatile boolean includeOsVersionTlv = false;

    private L2hcMbbSpatial() {
    }

    public static L2hcMbbSpatial get() {
        return INSTANCE;
    }

    /** 由 L2hcFeature.onBluetooth 调用一次；上下文是蓝牙进程的 Application/Context。 */
    public void configure(Context ctx, Handler handler, MacResolver resolver) {
        if (ctx == null) return;
        this.context = ctx.getApplicationContext() != null ? ctx.getApplicationContext() : ctx;
        this.macResolver = resolver;
        this.mainHandler = handler;
        if (!configured) {
            synchronized (this) {
                if (!configured) {

                    streamExecutor = Executors.newSingleThreadExecutor(r -> {
                        Thread t = new Thread(r, "l2hc-hvs-stream");
                        t.setDaemon(true);
                        return t;
                    });
                    configured = true;
                }
            }
        }
        if (hvsEnabled) startPlaybackActivityWatch();
        log("event=configured a7_tlv=" + includeOsVersionTlv);
    }

    /** HVS-A2：默认 5 字节短帧；仅 debug 对比时通过广播打开 OS 版本 TLV（极昼D）。 */
    void setA7IncludeOsTlv(boolean on) {
        includeOsVersionTlv = on;
        log("event=a7_tlv_config on=" + (on ? 1 : 0));
    }

    public void updateHvsState(boolean enabled, int mode) {
        this.hvsEnabled = enabled;
        this.hvsMode = mode;
        if (!enabled && imu.policy().isStreamActive()) {
            // 关闭 HVS 时立即结束虚拟流并停表；否则后续 200ms 轮询会因流仍标记 active 而常驻。
            onHvsStreamState(false);
        }
        if (enabled) startPlaybackActivityWatch();
        syncTracking(null);
    }

    /**
     * 回退独立空间音频时清理残留的 HVS 跟踪状态（极昼D）。
     * 只清本地状态、不向耳机发送 2B58 Stop / 2B A7：独立空间音频仅由 B4 控制，
     * 混发 HVS 指令会与 B4 模式切换冲突，可能触发耳机经典链路异常。
     */
    public void dropHvsForIndependent(String reason) {
        boolean hadState;
        synchronized (lifecycleLock) {
            hadState = hvsEnabled || trackingRequested || trackThread != null
                    || activeSession != null;
        }
        hvsEnabled = false;
        hvsMode = 0;
        if (!hadState) return;
        stopTrackingInternal(false);
        log("event=hvs_drop_for_independent reason=" + reason);
    }

    /**
     * L2HC 编码流（HVS 会话）启停回调（极昼D）。
     * 对齐官方 SpatialAudioApi：effect start 时若距上次停止 &gt;=1900ms 或 imuMode!=1
     * 发 2B58 Follow 重设零点；effect stop 记录 lastStopTime，600ms 后仍停止才发 2B58 Stop。
     */
    public synchronized void onHvsStreamState(boolean active) {
        onHvsStreamState(active, SystemClock.elapsedRealtime());
    }

    /**
     * 播放起停事件携带真实音频帧时间：停播时间取最后一帧的时间戳，
     * 避免 200ms 轮询把检测延迟算进暂停时长而低估 since_stop（极昼D）。
     */
    public synchronized void onHvsStreamState(boolean active, long eventTimeMs) {
        long now = SystemClock.elapsedRealtime();
        if (!imu.policy().setStreamActive(active, eventTimeMs)) return;
        if (active) {
            long sinceStop = imu.policy().sinceStop(now);
            log("event=hvs_stream_start mode=" + currentSpatialState()
                    + " imu_mode=" + imu.policy().imuMode()
                    + " since_stop_ms=" + sinceStop + " event_time=" + eventTimeMs);
            submitStreamTask(() -> handleSelfHvsStreamState(true));
        } else {
            final long gen = imu.policy().streamGeneration();
            log("event=hvs_stream_stop mode=" + currentSpatialState()
                    + " imu_mode=" + imu.policy().imuMode() + " event_time=" + eventTimeMs);
            Handler h = mainHandler;
            if (h != null) {
                h.postDelayed(() -> {
                    if (!imu.policy().isStopDebounceCurrent(gen)) {
                        log("event=hvs_stream_stop_debounced gen=" + gen);
                        return;
                    }
                    submitStreamTask(() -> handleSelfHvsStreamState(false));
                }, HVS_STOP_DEBOUNCE_MS);
            } else {
                submitStreamTask(() -> handleSelfHvsStreamState(false));
            }
        }
    }

    private void startPlaybackActivityWatch() {
        playbackMonitor.start(mainHandler);
    }

    public boolean isHvsStreamActive() {
        return imu.policy().isStreamActive();
    }

    void submitStreamTask(Runnable task) {
        ExecutorService ex = streamExecutor;
        if (ex == null) return;
        try {
            ex.execute(task);
        } catch (Throwable error) {
            log("event=hvs_stream_task_error err=" + error);
        }
    }

    private void handleSelfHvsStreamState(boolean active) {
        if (active != imu.policy().isStreamActive()) {
            log("event=hvs_stream_self_skip stale active=" + active);
            return;
        }
        if (explicitTracking) {
            log("event=hvs_stream_self_skip explicit active=" + active);
            return;
        }

        if (active) {
            if (!hvsEnabled || hvsMode != 1) return;
            long now = SystemClock.elapsedRealtime();
            long sinceStop = imu.policy().sinceStop(now);
            if (imu.policy().needsFollow(now) && imu.canFollowNow("stream_start")) {
                // 恢复旧版有效时序：Follow 发出后立即同步 recenter，保证发生在新的 2B59 流之前。
                // ACK/首个 order==1 仍只负责把 imuMode 置 1（极昼D）。
                if (imu.writeImuReport(true, "hvs_stream_start", true)) {
                    imu.recenterAfterFollow("stream_start", sinceStop);
                }
            } else {
                log("event=hvs_stream_recenter_skip since_stop_ms=" + sinceStop
                        + " imu_mode=" + imu.policy().imuMode());
            }
        } else {
            // 播放暂停只做“虚拟停止”记录，不向耳机发 2B58 00，也不清 imuMode：
            // 对齐官方：恢复时 pause<1900ms 保持原声场锚点；>=1900ms 才重发 Follow 归零。
            log("event=hvs_stream_virtual_off reason=playback_stop imu_mode="
                    + imu.policy().imuMode());
        }
    }

    boolean sendProxyFrame(byte[] frame, String reason) {
        if (!sppRouter.isProxyReady()) {
            log("event=proxy_tx_pending reason=" + reason
                    + " owner=" + (isOwnedBySmartAudio() ? 1 : 0)
                    + " spp_ready=" + (sppRouter.isSppReady() ? 1 : 0));
            return false;
        }
        Context ctx = context;
        if (ctx == null) return false;
        HvsSppRouter.ProxyTx tx = sppRouter.beginTx();
        if (tx == null) {
            log("event=proxy_tx_pending reason=" + reason + " race=1");
            return false;
        }
        long epoch = tx.epoch;
        long txId = tx.txId;
        try {
            BroadcastOptions options = BroadcastOptions.makeBasic();
            options.setShareIdentityEnabled(true);
            Intent intent = new Intent(HuaweiSmartAudioBridge.ACTION_SPP_TX)
                    .addFlags(Intent.FLAG_RECEIVER_FOREGROUND)
                    .setPackage(HuaweiSmartAudioBridge.PACKAGE)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_SPP_EPOCH, epoch)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_SPP_TX_ID, txId)
                    .putExtra(HuaweiSmartAudioBridge.EXTRA_SPP_FRAME, frame);
            ctx.sendBroadcast(intent, null, options.toBundle());
            log("event=proxy_tx reason=" + reason + " tx=" + txId + " epoch=" + epoch
                    + " frame=" + L2hcMbbProtocol.hex(frame));
            return true;
        } catch (Throwable error) {
            log("event=proxy_tx_error reason=" + reason + " err=" + error);
            return false;
        }
    }

    /** 下发独立空间音频模式：0=关 1=跟随 2=固定（极昼D）。 */
    public void requestIndependentMode(int mode, String reason) {
        if (mode < 0 || mode > 2) return;
        pendingIndependentMode = mode;
        pendingIndependentReason = reason;
        log("event=indhvs_set_mode_queued mode=" + mode + " reason=" + reason
                + " owner=" + (isOwnedBySmartAudio() ? 1 : 0)
                + " proxy_ready=" + (sppRouter.isProxyReady() ? 1 : 0));
        if (isOwnedBySmartAudio()) {
            if (sppRouter.isSppReady()) {
                submitStreamTask(() -> sendPendingIndependentModeProxy(reason));
            }
            return;
        }
        HvsMbbSession s = activeSession;
        if (s != null) {
            sendPendingIndependentMode(s, reason);
            return;
        }
        // 没有 SmartAudio 代理且没有常驻 MBB 会话（例如仅调试广播/后台）：开一条短 SPP 会话直发（极昼D）。
        final int shortMode = pendingIndependentMode;
        final String mac = proxyTargetMac();
        if (shortMode < 0 || mac == null) return;
        sendShortIndependentMode(shortMode, mac, reason);
    }

    private void sendShortIndependentMode(final int mode, final String mac, final String reason) {
        if (pendingIndependentMode != mode) return;
        pendingIndependentMode = -1;
        Thread t = new Thread(() -> {
            HvsMbbSession s = null;
            try {
                s = HvsMbbClient.openSession(context, mac, requestedUuid, () -> true);
                if (s == null) {
                    if (pendingIndependentMode < 0) pendingIndependentMode = mode;
                    log("event=indhvs_set_mode_error mode=" + mode + " reason=" + reason
                            + " err=connect_failed");
                    return;
                }
                byte[] frame = L2hcMbbProtocol.independentSetMode(mode);
                s.write(frame);
                log("event=indhvs_set_mode mode=" + mode + " reason=" + reason
                        + " path=short_spp frame=" + L2hcMbbProtocol.hex(frame));
                long deadline = System.currentTimeMillis() + 1200L;
                while (System.currentTimeMillis() < deadline) {
                    long remain = deadline - System.currentTimeMillis();
                    if (remain <= 0) break;
                    byte[][] frames = s.readFrames(Math.min(remain, 400L));
                    for (byte[] f : frames) {
                        log("event=indhvs_rx mode_tx=" + mode
                                + " crc=" + (L2hcMbbProtocol.verifyCrc(f) ? 1 : 0)
                                + " " + L2hcMbbProtocol.describeFrame(f)
                                + " raw=" + L2hcMbbProtocol.hex(f));
                    }
                }
            } catch (Throwable error) {
                if (pendingIndependentMode < 0) pendingIndependentMode = mode;
                log("event=indhvs_set_mode_error mode=" + mode + " reason=" + reason
                        + " err=" + error);
            } finally {
                if (s != null) s.close();
            }
        }, "l2hc-indhvs-short");
        t.setDaemon(true);
        t.start();
    }

    private void sendPendingIndependentModeProxy(String reason) {
        final int mode = pendingIndependentMode;
        if (mode < 0 || !sppRouter.isProxyReady()) return;
        byte[] frame = L2hcMbbProtocol.independentSetMode(mode);
        boolean ok = sendProxyFrame(frame, "indhvs_mode_" + mode + ":" + reason);
        if (ok && pendingIndependentMode == mode) pendingIndependentMode = -1;
        log("event=indhvs_set_mode mode=" + mode + " reason=" + reason
                + " path=proxy ok=" + ok + " frame=" + L2hcMbbProtocol.hex(frame));
    }

    private void sendPendingIndependentMode(HvsMbbSession s, String reason) {
        final int mode = pendingIndependentMode;
        if (mode < 0 || s == null) return;
        try {
            byte[] frame = L2hcMbbProtocol.independentSetMode(mode);
            s.write(frame);
            if (pendingIndependentMode == mode) pendingIndependentMode = -1;
            log("event=indhvs_set_mode mode=" + mode + " reason=" + reason
                    + " path=direct frame=" + L2hcMbbProtocol.hex(frame));
        } catch (Throwable error) {
            log("event=indhvs_set_mode_error mode=" + mode + " reason=" + reason
                    + " err=" + error);
        }
    }
    /** 对齐 AAM16 SpatialAudioApi.c0 / m00.b.d：ACK result==0 或首个 order==1 上报都把 imuMode 置 1（极昼D）。 */
    public void requestIndependentOff(String reason) {
        pendingIndependentMode = -1;
        pendingIndependentOff = true;
        log("event=indhvs_off_queued reason=" + reason
                + " owner=" + (isOwnedBySmartAudio() ? 1 : 0));
        if (isOwnedBySmartAudio()) {
            if (sppRouter.isSppReady()) {
                submitStreamTask(() -> sendPendingIndependentOffProxy(reason));
            }
            return;
        }
        HvsMbbSession s = activeSession;
        if (s != null) {
            sendPendingIndependentOff(s, reason);
        }
    }

    private void sendPendingIndependentOffProxy(String reason) {
        if (!pendingIndependentOff || !sppRouter.isProxyReady()) return;
        pendingIndependentOff = false;
        byte[] off = L2hcMbbProtocol.independentSetMode(0);
        boolean ok = sendProxyFrame(off, "indhvs_off:" + reason);
        log("event=indhvs_force_off reason=" + reason + " path=proxy ok=" + ok
                + " frame=" + L2hcMbbProtocol.hex(off));
    }

    private void sendPendingIndependentOff(HvsMbbSession s, String reason) {
        if (!pendingIndependentOff || s == null) return;
        pendingIndependentOff = false;
        try {
            byte[] off = L2hcMbbProtocol.independentSetMode(0);
            s.write(off);
            log("event=indhvs_force_off reason=" + reason
                    + " frame=" + L2hcMbbProtocol.hex(off));
        } catch (Throwable error) {
            log("event=indhvs_force_off_error reason=" + reason + " err=" + error);
        }
    }

    /** debug：发送一帧 MBB 探测命令并记录回包（优先 SmartAudio 代理，否则短连自建 SPP，极昼D）。 */
    public void probe(final byte[] frame, final String label, String macHint, String uuidHint) {
        if (frame == null) return;
        final String mac = HvsMbbClient.resolveMac(macHint, requestedMac, macResolver);
        if (mac == null) {
            log("event=probe_error label=" + label + " err=no_mac");
            return;
        }
        final String uuid = uuidHint != null && !uuidHint.trim().isEmpty()
                ? uuidHint.trim().toUpperCase() : requestedUuid;
        log("event=probe_tx label=" + label + " mac=" + mac + " uuid=" + uuid
                + " frame=" + L2hcMbbProtocol.hex(frame)
                + " owner=" + (isOwnedBySmartAudio() ? 1 : 0)
                + " proxy_ready=" + (sppRouter.isProxyReady() ? 1 : 0));
        if (isOwnedBySmartAudio() && sppRouter.isProxyReady()) {
            final String probeLabel = label;
            debugProbeLabel = probeLabel;
            Handler h = mainHandler;
            if (h != null) {
                h.postDelayed(() -> {
                    if (probeLabel.equals(debugProbeLabel)) debugProbeLabel = null;
                }, 5000L);
            }
            submitStreamTask(() -> {
                boolean ok = sendProxyFrame(frame, "probe:" + probeLabel);
                log("event=probe_tx_proxy label=" + probeLabel + " ok=" + ok);
            });
            return;
        }
        Thread t = new Thread(() -> {
            HvsMbbSession s = null;
            try {
                s = HvsMbbClient.openSession(context, mac, uuid, () -> true);
                if (s == null) {
                    log("event=probe_error label=" + label + " err=connect_failed");
                    return;
                }
                s.write(frame);
                long deadline = System.currentTimeMillis() + 2500L;
                while (System.currentTimeMillis() < deadline) {
                    long remain = deadline - System.currentTimeMillis();
                    if (remain <= 0) break;
                    byte[][] frames = s.readFrames(Math.min(remain, 1000L));
                    for (byte[] f : frames) {
                        log("event=probe_rx label=" + label
                                + " crc=" + (L2hcMbbProtocol.verifyCrc(f) ? 1 : 0)
                                + " " + L2hcMbbProtocol.describeFrame(f)
                                + " raw=" + L2hcMbbProtocol.hex(f));
                    }
                }
            } catch (Throwable err) {
                log("event=probe_error label=" + label + " err=" + err);
            } finally {
                if (s != null) s.close();
            }
        }, "l2hc-mbb-probe");
        t.setDaemon(true);
        t.start();
    }

    /**
     * 切换声场/追踪预设时强制重置原点：同一 hvsMode=1 下仅换 room 不会触发 Follow，
     * 需要显式重发 2B58 Follow 并等回执后 recenter；暂停中则清 imuMode，下次播放再 Follow（极昼D）。
     */
    public void requestRecenter(String reason) {
        imu.requestRecenter(reason);
    }

    public void setExplicitTracking(boolean on, String mac, String uuid) {
        if (mac != null && !mac.trim().isEmpty()) requestedMac = mac.trim().toUpperCase();
        if (uuid != null && !uuid.trim().isEmpty()) requestedUuid = uuid.trim().toUpperCase();
        this.explicitTracking = on;
        log("event=explicit_tracking on=" + (on ? 1 : 0) + " mac=" + requestedMac
                + " uuid=" + requestedUuid);
        syncTracking(null);
    }

    public void onDeviceConnected(String mac) {
        if (mac == null || mac.trim().isEmpty()) return;
        final String normalized = mac.trim().toUpperCase();
        connectedMac = normalized;
        log("event=acl_connected mac=" + mac);
        syncTracking(normalized);
    }

    public void onDeviceDisconnected(String mac) {
        if (mac == null) return;
        String m = mac.trim().toUpperCase();
        log("event=acl_disconnected mac=" + m);
        if (m.equals(connectedMac)) connectedMac = null;
        if (m.equals(currentMac)) {
            imu.policy().onDisconnected();
            stopTrackingInternal(false);
        }
    }

    public String statusLine() {
        return "tracking=" + (trackingRequested ? 1 : 0)
                + " explicit=" + (explicitTracking ? 1 : 0)
                + " hvs=" + (hvsEnabled ? 1 : 0)
                + " mode=" + hvsMode
                + " mac=" + currentMac
                + " connected=" + (activeSession != null && activeSession.isOpen() ? 1 : 0)
                + " owner=" + (isOwnedBySmartAudio() ? 1 : 0)
                + " owner_spp=" + (sppRouter.isSppReady() ? 1 : 0)
                + " stream=" + (imu.policy().isStreamActive() ? 1 : 0)
                + " imu_mode=" + imu.policy().imuMode()
                + " a7_tlv=" + (includeOsVersionTlv ? 1 : 0);
    }

    /** 当前目标耳机 MAC：跟踪目标 &gt; 显式请求 &gt; 已连接目标 &gt; 活动设备解析（极昼D）。 */
    private String proxyTargetMac() {
        String m = currentMac;
        if (m == null || m.trim().isEmpty()) m = requestedMac;
        if (m == null || m.trim().isEmpty()) m = connectedMac;
        if (m == null || m.trim().isEmpty()) {
            m = HvsMbbClient.resolveMac(null, null, macResolver);
        }
        return m == null || m.trim().isEmpty() ? null : m.trim().toUpperCase();
    }

    /** SmartAudio 进程是否仍在运行并负责 SPP 数据通道（心跳超时前为 true）。 */
    public boolean isOwnedBySmartAudio() {
        return sppRouter.isOwned();
    }

    /**
     * SmartAudio 桥接每 5 秒发来的心跳；首次进入/SPP 就绪变化时让出独占 SPP 会话。
     * HVS-Q1：让权后仍由本实例持有唯一状态机，指令经代理广播下发（极昼D）。
     */
    public void onSmartAudioHeartbeat(boolean sppReady, long proxyEpoch, String proxyMac) {
        String target = proxyTargetMac();
        if (target == null || proxyMac == null || !target.equalsIgnoreCase(proxyMac)) {
            log("event=smart_audio_owner_drop mac=" + proxyMac + " target=" + target);
            return;
        }
        HvsSppRouter.OwnerUpdate update = sppRouter.onHeartbeat(sppReady, proxyEpoch);
        if (!update.wasOwned) {
            log("event=smart_audio_owner active=1 spp_ready=" + (update.ready ? 1 : 0)
                    + " epoch=" + update.epoch);
            HvsMbbSession s = activeSession;
            imu.policy().resetFollow();
            if (s != null) {
                log("event=yield_close_session");
                s.close();
            }
        } else if (update.ready != update.wasReady || update.epochChanged) {
            log("event=smart_audio_owner spp_ready=" + (update.ready ? 1 : 0)
                    + " epoch=" + update.epoch);
        }
        if (!update.ready) {
            if (update.wasReady) {
                imu.policy().resetFollow();
            }
            return;
        }
        if (!update.wasOwned || update.newSession) {
            // 新 SPP 会话/新 owner：耳机侧 IMU 状态未知，统一重走 A7 + Follow 判断。
            imu.policy().resetFollow();
            final long epoch = update.epoch;
            submitStreamTask(() -> {
                if (sppRouter.epoch() != epoch) return;
                syncProxyState("owner_ready");
            });
        }
    }

    /** SmartAudio 代理回传的完整 MBB 帧（仅在 SmartAudio 持有 SPP 且来源为目标设备时有效）。 */
    public void onProxyFrame(long proxyEpoch, String proxyMac, byte[] frame) {
        if (frame == null || frame.length == 0) return;
        String probe = debugProbeLabel;
        if (probe != null) {
            log("event=probe_rx_proxy label=" + probe + " mac=" + proxyMac
                    + " crc=" + (L2hcMbbProtocol.verifyCrc(frame) ? 1 : 0)
                    + " " + L2hcMbbProtocol.describeFrame(frame)
                    + " raw=" + L2hcMbbProtocol.hex(frame));
        }
        String target = proxyTargetMac();
        if (target == null || proxyMac == null || !target.equalsIgnoreCase(proxyMac)) {
            log("event=proxy_rx_drop_src mac=" + proxyMac + " target=" + target);
            return;
        }
        if (!sppRouter.acceptRx(proxyEpoch)) {
            log("event=proxy_rx_drop epoch=" + proxyEpoch
                    + " want=" + sppRouter.epoch()
                    + " owner=" + (isOwnedBySmartAudio() ? 1 : 0)
                    + " spp_ready=" + (sppRouter.isSppReady() ? 1 : 0));
            return;
        }
        final String src = proxyMac;
        submitStreamTask(() -> handleMbbFrame(frame, null, src));
    }

    public void onProxyTxResult(long proxyEpoch, long txId, boolean ok) {
        imu.onProxyTxResult(proxyEpoch, txId, ok);
    }

    // ---------------- 跟踪生命周期 ----------------

    private boolean wantTracking() {
        return explicitTracking || (hvsEnabled && hvsMode == 1);
    }

    private int currentSpatialState() {
        return hvsEnabled ? hvsMode : 0;
    }

    private void syncTracking(String macHint) {
        if (!configured) {
            log("event=tracking_wait_configured");
            return;
        }
        boolean want = wantTracking();
        if (!want) {
            // 仅在确实有跟踪在跑时才发 2B58 Stop/A7；否则每次连接/同步都会凭空向耳机注入 HVS 关闭帧，
            // 在回退独立空间音频时还会与 B4 模式切换冲突（极昼D）。
            if (trackingRequested || trackThread != null || activeSession != null) {
                stopTrackingInternal(trackingRequested || trackThread != null);
            }
            return;
        }
        String mac = HvsMbbClient.resolveMac(macHint, requestedMac, macResolver);
        if (mac == null) {
            log("event=tracking_wait_mac");
            return;
        }
        synchronized (lifecycleLock) {
            Thread existing = trackThread;
            if (trackingRequested && mac.equals(currentMac) && existing != null && existing.isAlive()) {
                if (isOwnedBySmartAudio()) {
                    if (sppRouter.isSppReady()) {
                        submitStreamTask(() -> syncProxyState("state_sync"));
                    }
                    return;
                }
                // 状态可能刚变化：同步一次 2B A7（例如显式跟踪期间模式切换）。
                HvsMbbSession s = activeSession;
                if (s != null) {
                    try {
                        int[] v = HvsMbbClient.resolvedOsVersion();
                        s.write(L2hcMbbProtocol.spatialStatusSync(currentSpatialState(),
                                includeOsVersionTlv, v[0], v[1]));
                        sendPendingIndependentOff(s, "state_sync");
                        if (!explicitTracking) {
                            if (!hvsEnabled || hvsMode != 1) {
                                if (imu.policy().isFollowActiveOrPending()) {
                                    s.write(L2hcMbbProtocol.imuReport(false));
                                    imu.policy().onImuOff(true);
                                    log("event=state_sync_imu_off reason=not_follow");
                                }
                            } else if (!imu.policy().isStreamActive()) {
                                if (imu.policy().isFollowActiveOrPending()) {
                                    s.write(L2hcMbbProtocol.imuReport(false));
                                    imu.policy().onImuOff(true);
                                    log("event=state_sync_imu_off reason=stream_inactive");
                                }
                            } else {
                                // lastStopAt 在恢复后不会清零，不能用 recenterGapElapsed 判断；
                                // 长暂停 Follow 已在流启动/session_ready 处理，这里只补 imuMode!=1 的情况。
                                if (imu.policy().imuMode() != 1 && !imu.policy().isFollowPending()
                                        && imu.canFollowNow("state_sync")) {
                                    if (imu.writeImuReport(s, true, "hvs_state", true)) {
                                        log("event=state_sync_imu_on reason=hvs_state pending=1");
                                    }
                                }
                            }
                        }
                    } catch (Throwable t) {
                        log("event=a7_sync_error err=" + t);
                    }
                }
                return;
            }
            // mode=2 时 trackLoop 已退出，进入 mode=1 不应再补发一次 2B58 Stop；
            // 否则停止 ACK 会延迟到达，被误当成 Follow ACK 并跳过真正的 Follow/recenter（极昼D）。
            stopTrackingInternal(trackingRequested || trackThread != null);
            final long gen = ++trackingGeneration;
            currentMac = mac;
            trackingRequested = true;
            Thread t = new Thread(() -> trackLoop(gen, mac), "l2hc-mbb-track");
            t.setDaemon(true);
            trackThread = t;
            log("event=tracking_start mac=" + mac + " mode=" + currentSpatialState()
                    + " gen=" + gen);
            t.start();
        }
    }

    private void stopTrackingInternal(boolean sendOff) {
        Thread t;
        HvsMbbSession s;
        int state;
        synchronized (lifecycleLock) {
            trackingGeneration++;
            trackingRequested = false;
            currentMac = null;
            t = trackThread;
            trackThread = null;
            s = activeSession;
            activeSession = null;
            state = currentSpatialState();
        }
        if (sendOff && isOwnedBySmartAudio() && sppRouter.isSppReady()) {
            submitStreamTask(() -> {
                if (!isOwnedBySmartAudio() || !sppRouter.isSppReady()) return;
                sendProxyFrame(L2hcMbbProtocol.imuReport(false), "tracking_stop");
                int[] v = HvsMbbClient.resolvedOsVersion();
                sendProxyFrame(L2hcMbbProtocol.spatialStatusSync(state,
                        includeOsVersionTlv, v[0], v[1]), "tracking_stop_a7");
                log("event=tracking_stop_cmd sent state=" + state + " path=proxy");
            });
        } else if (s != null) {
            if (sendOff) {
                try {
                    s.write(L2hcMbbProtocol.imuReport(false));
                    int[] v = HvsMbbClient.resolvedOsVersion();
                    s.write(L2hcMbbProtocol.spatialStatusSync(state,
                            includeOsVersionTlv, v[0], v[1]));
                    log("event=tracking_stop_cmd sent state=" + state
                            + " a7_tlv=" + (includeOsVersionTlv ? 1 : 0));
                } catch (Throwable err) {
                    log("event=tracking_stop_write_error err=" + err);
                }
            }
            s.close();
        } else {
            log("event=tracking_stop no_session");
        }
        if (sendOff) {
            // 保留 stopPending，让随后到达的 2B58 result=0 被识别为 Stop ACK，而不是 Follow 确认。
            imu.policy().onImuOff(true);
        } else {
            imu.policy().resetFollow();
        imu.policy().clearWear();
        }
        HvsMbbClient.cancelConnect();
        if (t != null && t != Thread.currentThread()) {
            t.interrupt();
        }
    }

    /**
     * 通过 SmartAudio 代理同步空间状态：
     * mode=1 先发 5A 查询 + 2B A7，等 800ms 握手后若仍在播放且未确认 Follow 再发 2B58 Follow；
     * mode=0/2 需要时发 2B58 Stop + A7。所有决策使用本实例唯一 hvsImu（极昼D）。
     */
    private void syncProxyState(String reason) {
        if (!sppRouter.isProxyReady()) return;
        final long epoch = sppRouter.epoch();
        final long handshake = sppRouter.bumpHandshake();
        sendPendingIndependentOffProxy(reason);
        sendPendingIndependentModeProxy(reason);
        int state = currentSpatialState();
        int[] ver = HvsMbbClient.resolvedOsVersion();
        if (state == 1) {
            sendProxyFrame(L2hcMbbProtocol.buildFrame(L2hcMbbProtocol.CMD_SPATIAL_QUERY,
                    new byte[]{0x01, 0x00}), "proxy_5a_" + reason);
        }
        byte[] a7 = L2hcMbbProtocol.spatialStatusSync(state,
                includeOsVersionTlv, ver[0], ver[1]);
        sendProxyFrame(a7, "proxy_a7_" + reason);
        log("event=proxy_sync reason=" + reason + " state=" + state + " epoch=" + epoch
                + " os=" + ver[0] + "." + ver[1] + " stream="
                + (imu.policy().isStreamActive() ? 1 : 0) + " imu_mode=" + imu.policy().imuMode());
        if (explicitTracking) {
            if (imu.writeImuReport(null, true, "proxy_explicit", true)) {
                imu.recenterAfterFollow("proxy_explicit", -1L);
            }
            return;
        }
        if (!hvsEnabled || hvsMode != 1) {
            if (imu.policy().isFollowActiveOrPending() || imu.policy().isStreamActive()) {
                imu.writeImuReport(null, false, "proxy_state_off", false);
                log("event=state_sync_imu_off reason=proxy_state_off path=proxy");
            }
            return;
        }
        if (!imu.policy().isStreamActive()) {
            log("event=imu_on_deferred reason=proxy_hvs_state stream=0 mode=1");
            return;
        }
        final String syncReason = reason;
        Handler h = mainHandler;
        Runnable delayed = () -> submitStreamTask(() -> {
            if (!sppRouter.isHandshakeCurrent(epoch, handshake)) {
                log("event=proxy_follow_stale reason=" + syncReason);
                return;
            }
            if (!hvsEnabled || hvsMode != 1 || !imu.policy().isStreamActive()) return;
            if (!imu.canFollowNow("proxy_handshake")) return;
            if (imu.policy().imuMode() == 1 && !imu.policy().isFollowPending()) {
                log("event=imu_proxy_on_skipped reason=already_on");
                return;
            }
            if (imu.policy().isFollowPending()) {
                log("event=imu_proxy_on_skipped reason=pending");
                return;
            }
            long now = SystemClock.elapsedRealtime();
            long sinceStop = imu.policy().sinceStop(now);
            if (!imu.policy().needsFollow(now)) {
                log("event=imu_on_skip reason=recenter_gap since_stop_ms=" + sinceStop);
                return;
            }
            if (imu.writeImuReport(null, true, "proxy_handshake:" + syncReason, true)) {
                imu.recenterAfterFollow("proxy_handshake", sinceStop);
            }
        });
        if (h != null) {
            h.postDelayed(delayed, 800L);
        } else {
            delayed.run();
        }
    }
    private void trackLoop(long gen, String mac) {
        boolean ownerAnnounced = false;
        while (isCurrent(gen, mac)) {
            pollHidImuAbnormal();
            boolean owned = isOwnedBySmartAudio();
            if (owned != ownerAnnounced) {
                ownerAnnounced = owned;
                log("event=smart_audio_owner observe active=" + (owned ? 1 : 0)
                        + " spp_ready=" + (sppRouter.isSppReady() ? 1 : 0));
                if (owned && sppRouter.isSppReady()) {
                    submitStreamTask(() -> syncProxyState("tracking_owned"));
                }
            }
            if (owned) {
                sleepQuietly(300L);
                continue;
            }
            HvsMbbSession session = null;
            try {
                session = HvsMbbClient.openSession(context, mac, requestedUuid,
                        () -> isCurrent(gen, mac));
                if (session == null) {
                    if (!isCurrent(gen, mac)) break;
                    log("event=connect_failed mac=" + mac + " retry_ms=" + RECONNECT_DELAY_MS);
                    sleepQuietly(RECONNECT_DELAY_MS);
                    continue;
                }
                if (!isCurrent(gen, mac)) {
                    session.close();
                    break;
                }
                if (isOwnedBySmartAudio()) {
                    log("event=yield_after_open");
                    session.close();
                    continue;
                }
                activeSession = session;
                // 新 SPP 会话下耳机侧 IMU 状态未知，按官方 effect start 重新走一次 2B58 判断。
                imu.policy().resetFollow();
                sendPendingIndependentOff(session, "session_ready");
                sendPendingIndependentMode(session, "session_ready");
                int[] ver = HvsMbbClient.resolvedOsVersion();
                byte[] a7 = L2hcMbbProtocol.spatialStatusSync(currentSpatialState(),
                        includeOsVersionTlv, ver[0], ver[1]);
                session.write(a7);
                log("event=tx a7 state=" + currentSpatialState() + " tlv="
                        + (includeOsVersionTlv ? 1 : 0) + " os=" + ver[0] + "." + ver[1]
                        + " frame=" + L2hcMbbProtocol.hex(a7));
                if (explicitTracking) {
                    imu.writeImuReport(session, true, "explicit", true);
                } else if (hvsEnabled && hvsMode == 1 && imu.policy().isStreamActive()
                        && imu.canFollowNow("session_ready")) {
                    long now = SystemClock.elapsedRealtime();
                    long sinceStop = imu.policy().sinceStop(now);
                    if (imu.policy().needsFollow(now)) {
                        if (imu.writeImuReport(session, true, "session_ready", true)) {
                            // SPP 晚于流启动建立时，流启动回调因无会话没发 Follow/没人 recenter；
                            // 会话就绪补发 Follow 后同样要在首帧 2B59 前同步重置 HVS（极昼D）。
                            boolean reset = L2hcNative.nativeHvsRecenter();
                            log("event=imu_session_ready since_stop_ms=" + sinceStop
                                    + " reset=" + (reset ? 1 : 0));
                        }
                    } else {
                        log("event=imu_on_skip reason=recenter_gap since_stop_ms=" + sinceStop);
                    }
                } else {
                    // 官方只在 HVS effect 播放期间开 IMU；暂停/未起流先只保持 SPP，
                    // 等编码流 start 回调再发 2B58 Follow，避免暂停期间把开启时头姿当零点。
                    log("event=imu_on_deferred reason=hvs_state stream="
                            + (imu.policy().isStreamActive() ? 1 : 0) + " mode=" + currentSpatialState());
                }

                long reportCount = 0L;
                while (isCurrent(gen, mac)) {
                    if (isOwnedBySmartAudio()) {
                        log("event=yield_active");
                        break;
                    }
                    if (!session.isOpen()) {
                        log("event=session_eof");
                        break;
                    }
                    byte[][] frames = session.readFrames(500L);
                    long now = System.currentTimeMillis();
                    for (byte[] frame : frames) {
                        handleMbbFrame(frame, session, null);
                    }
                    if (!session.isOpen()) {
                        log("event=session_closed");
                        break;
                    }
                    if (!isCurrent(gen, mac)) break;
                    long elapsed = SystemClock.elapsedRealtime();
                    // 对齐官方 m00.b.i：仅 imuMode!=1（pending/unconfirmed）时超时重试；
                    // ACK 成功后不因 SPP 通道看不到 HID 上报而反复重发 Follow（极昼D）。
                    boolean followTimeout = imu.policy().isFollowPending()
                            && elapsed - imu.policy().followSentAt() >= HvsImuPolicy.ACK_TIMEOUT_MS;
                    if (followTimeout) {
                        boolean allowed = explicitTracking
                                || (hvsEnabled && hvsMode == 1 && imu.policy().isStreamActive());
                        HvsImuPolicy.TimeoutAction action = imu.policy().nextFollowRetry(allowed);
                        if (action == HvsImuPolicy.TimeoutAction.EXHAUSTED) {
                            log("event=imu_follow_retry_exhausted reason=ack_timeout retries="
                                    + imu.policy().retryCount());
                        } else if (action == HvsImuPolicy.TimeoutAction.RETRY) {
                            int tryNo = imu.policy().retryCount();
                            if (imu.writeImuReport(session, true, "imu_retry_" + tryNo, false)) {
                                log("event=imu_retry try=" + tryNo
                                        + " reason=ack_timeout pending=1"
                                        + (imu.policy().isRetryUnbounded() ? " unbounded=1" : ""));
                            }
                        }
                    }
                }
            } catch (Throwable err) {
                if (isCurrent(gen, mac) && !isOwnedBySmartAudio()) {
                    log("event=track_loop_error err=" + err);
                }
            } finally {
                if (activeSession == session) {
                    activeSession = null;
                    imu.policy().resetFollow();
                }
                if (session != null) session.close();
            }
            if (isCurrent(gen, mac)) {
                sleepQuietly(isOwnedBySmartAudio() ? 300L : 1200L);
            }
        }
        log("event=track_loop_exit mac=" + mac);
    }

    /** 直连与 SmartAudio 代理共用的 MBB 帧处理；只更新蓝牙进程唯一状态机并写 native（极昼D）。 */
    private void handleMbbFrame(byte[] frame, HvsMbbSession s, String sourceMac) {
        if (frame == null || frame.length < 8) return;
        if (s == null) {
            String target = proxyTargetMac();
            if (sourceMac == null || target == null || !target.equalsIgnoreCase(sourceMac)) {
                log("event=rx_drop_source mac=" + sourceMac + " target=" + target);
                return;
            }
        }
        boolean crcOk = L2hcMbbProtocol.verifyCrc(frame);
        int svc = L2hcMbbProtocol.service(frame);
        int cmd = L2hcMbbProtocol.command(frame);
        if (svc != L2hcMbbProtocol.SVC_MBB) {
            log("event=rx_other svc=" + svc + " cmd=" + cmd + " crc=" + (crcOk ? 1 : 0)
                    + " raw=" + L2hcMbbProtocol.hex(frame));
            return;
        }
        if (cmd == L2hcMbbProtocol.CMD_IMU_DATA) {
            if (!crcOk) {
                log("event=rx_imucrc_bad raw=" + L2hcMbbProtocol.hex(frame));
                return;
            }
            L2hcMbbProtocol.ImuReport rep = L2hcMbbProtocol.parseImuReport(frame);
            if (rep == null) {
                log("event=rx_imu_parse_failed raw=" + L2hcMbbProtocol.hex(frame));
                return;
            }
            if (rep.isAbnormal()) {
                handleImuAbnormal(frame, s);
                return;
            }
            // AAM16 SpatialAudioApi.c0：order==1 也会确认 Follow 成功，即使 2B58 ACK 丢失
            // 也不会继续每 3.2s 重发 Follow（极昼D）。
            if (rep.order == 1
                    && (explicitTracking || (hvsEnabled && hvsMode == 1
                            && imu.policy().isStreamActive()))
                    && (imu.policy().isFollowPending() || imu.policy().imuMode() != 1)) {
                imu.markImuFollowActive("order_1");
            }
            float[] q = rep.toHvsQuaternion();
            L2hcNative.nativeSetHvsQuaternion(q[0], q[1], q[2], q[3]);
            imuReportCount++;
            if (imuReportCount == 1 || imuReportCount % 50 == 0) {
                log("event=rx_imu n=" + imuReportCount + " order=" + rep.order
                        + " raw_q=" + rep.f0 + "," + rep.f1 + ","
                        + rep.f2 + "," + rep.f3
                        + " hvs_q=" + q[0] + "," + q[1] + "," + q[2] + "," + q[3]
                        + " path=" + (s == null ? "proxy" : "direct"));
            }
            return;
        }
        if (cmd == L2hcMbbProtocol.CMD_IMU_REPORT) {
            if (crcOk && frame.length >= 9 && (frame[6] & 0xFF) == 0x02) {
                imu.onImuFollowAck(frame[8] & 0xFF);
            } else {
                log("event=rx cmd=58 crc=" + (crcOk ? 1 : 0) + " raw="
                        + L2hcMbbProtocol.hex(frame));
            }
            return;
        }
        if (cmd == L2hcMbbProtocol.CMD_SPATIAL_STATUS) {
            log("event=rx_a7 crc=" + (crcOk ? 1 : 0) + " raw="
                    + L2hcMbbProtocol.hex(frame));
            if (L2hcMbbProtocol.isSpatialQuery(frame)) {
                replySpatialQuery(s, "spatial_query");
            }
            return;
        }
        if (cmd == L2hcMbbProtocol.CMD_WEAR_NOTIFY) {
            log("event=rx_wear crc=" + (crcOk ? 1 : 0) + " raw="
                    + L2hcMbbProtocol.hex(frame));
            if (crcOk) handleWearFrame(L2hcMbbProtocol.parseWear(frame), s);
            return;
        }
        if (frame.length > 64) {
            long now = SystemClock.elapsedRealtime();
            if (now - lastBulkRxLogAt >= 5000L) {
                lastBulkRxLogAt = now;
                log("event=rx_bulk svc=" + svc + " cmd=" + cmd + " len=" + frame.length
                        + " crc=" + (crcOk ? 1 : 0));
            }
            return;
        }
        log("event=rx crc=" + (crcOk ? 1 : 0) + " " + L2hcMbbProtocol.describeFrame(frame)
                + " raw=" + L2hcMbbProtocol.hex(frame));
    }

    private void replySpatialQuery(HvsMbbSession s, String reason) {
        int state = currentSpatialState();
        int[] v = HvsMbbClient.resolvedOsVersion();
        byte[] a7 = L2hcMbbProtocol.spatialStatusSync(state,
                includeOsVersionTlv, v[0], v[1]);
        boolean ok = false;
        if (isOwnedBySmartAudio()) {
            ok = sendProxyFrame(a7, "a7_query_reply_" + reason);
        } else if (s != null && s.isOpen()) {
            try {
                s.write(a7);
                ok = true;
            } catch (Throwable err) {
                log("event=a7_query_reply_error err=" + err);
            }
        }
        log("event=a7_query_reply state=" + state + " ok=" + ok + " reason=" + reason);
    }

    private void handleImuAbnormal(byte[] frame, HvsMbbSession s) {
        log("event=imu_abnormal order=-1 raw=" + L2hcMbbProtocol.hex(frame));
        if (hvsEnabled && hvsMode == 1 && imu.policy().isFollowActiveOrPending()) {
            // HVS-A3：首次异常只停止本轮跟踪并发送一次 2B58 00；不写 identity、不关闭 SPP，
            // 后续有效 order==1 帧仍可重新确认并恢复（极昼D）。
            imu.writeImuReport(s, false, "imu_abnormal", false);
        }
    }

    /** HVS-A1/A4：统一解析 2B25 佩戴状态；非双耳仅本地清 imuMode（不发 2B58 00），
     * 恢复双耳且流仍活跃时立即 Follow，去掉旧 800ms 强制同步（极昼D）。 */
    /** debug：经同一佩戴处理路径注入 2B25 状态；left<0 表示清除为“未知”。 */
    void debugInjectWear(int left, int right) {
        if (left < 0) {
            imu.policy().clearWear();
            log("event=wear_state cleared unknown=1");
            return;
        }
        handleWearFrame(new L2hcMbbProtocol.WearState(left != 0, right != 0), activeSession);
    }

    /** HID 通道的 order==-1 经 native 计数异步转进同一异常处理状态机（不依赖 SPP 同帧，极昼D）。 */
    private void pollHidImuAbnormal() {
        if (!L2hcNative.nativeTakeHidImuAbnormal()) return;
        submitStreamTask(() -> {
            log("event=imu_abnormal path=hid order=-1");
            if (hvsEnabled && hvsMode == 1 && imu.policy().isFollowActiveOrPending()) {
                HvsMbbSession s = activeSession;
                imu.writeImuReport(isOwnedBySmartAudio() ? null : s, false,
                        "imu_abnormal_hid", false);
            }
        });
    }

    /** debug：经同一异常路径注入 order==-1 帧，用于验证不关 SPP 且可恢复。 */
    void debugInjectImuAbnormal() {
        byte[] fake = new byte[]{0x5A, 0x00, 0x18, 0x00, 0x2B, 0x59, 0x01, 0x04,
                (byte) 0xFF, (byte) 0xFF, (byte) 0xFF, (byte) 0xFF, 0x02, 0x10,
                0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        handleImuAbnormal(fake, activeSession);
    }

    private void handleWearFrame(L2hcMbbProtocol.WearState state, HvsMbbSession s) {
        if (state == null) return;
        imu.policy().onWear(state.leftWorn, state.rightWorn);
        log("event=wear_state left=" + (state.leftWorn ? 1 : 0)
                + " right=" + (state.rightWorn ? 1 : 0) + " both=" + (state.bothWorn() ? 1 : 0));
        if (!state.bothWorn()) {
            if (imu.policy().isFollowActiveOrPending()) {
                imu.clearFollowLocal();
                log("event=wear_lost_local imu_mode=0 no_wire_stop=1");
            }
            return;
        }
        if (!hvsEnabled || hvsMode != 1 || !imu.policy().isStreamActive()) return;
        if (imu.policy().isFollowPending()) return;
        // 2B25 会周期性重复上报；已确认在追踪且无 pending 时直接忽略，
        // 不能再用 needsFollow()（长时间播放后 recenterGapElapsed 恒为 true）。
        if (imu.policy().imuMode() == 1) return;
        if (imu.writeImuReport(s, true, "wear_both", true)) {
            imu.recenterAfterFollow("wear_both", -1L);
        }
    }

    private boolean isCurrent(long gen, String mac) {
        return trackingRequested && gen == trackingGeneration
                && mac != null && mac.equals(currentMac);
    }

    private void sleepQuietly(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    static void log(String msg) {
        Log.w(TAG, "stage=mbb " + msg);
    }

}
