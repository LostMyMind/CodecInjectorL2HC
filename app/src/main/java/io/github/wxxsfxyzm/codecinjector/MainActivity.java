// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector;

import android.Manifest;
import android.app.Activity;
import android.app.BroadcastOptions;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.widget.Button;
import android.widget.TextView;
import io.github.wxxsfxyzm.codecinjector.spatial.HuaweiSpatial;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 独立控制 App：一个页面里切换 L2HC 码率与华为原版空间音效，并实时显示
 * 「请求值」「实际生效值」「是否真的在推流」「封包形状」，避免界面显示成功但实际没生效。
 *
 * <p>两个关键约定：
 * <ul>
 *   <li>所有发往蓝牙进程的广播都必须 setShareIdentityEnabled(true)，否则蓝牙进程
 *       用 getSentFromPackage() 鉴权时会拒绝，导致控制与状态查询全部失效。</li>
 *   <li>华为耳机在音频流重协商（码率切换、起流、重连）时会把空间音效模式重置，
 *       所以除了用户点按钮，还要在换档/回前台/收到蓝牙进程通知后自动重发 SPP 命令。</li>
 * </ul>
 */
public final class MainActivity extends Activity {
    private static final String ACTION_PREFIX = "io.github.wxxsfxyzm.codecinjector.action.";
    private static final String ACTION_KBPS_SET = ACTION_PREFIX + "L2HC_KBPS_SET";
    private static final String ACTION_QUERY = ACTION_PREFIX + "L2HC_QUALITY_QUERY";
    private static final String ACTION_STATE = ACTION_PREFIX + "L2HC_QUALITY_STATE";
    private static final String ACTION_SPATIAL_SET = ACTION_PREFIX + "L2HC_SPATIAL_SET";
    private static final String EXTRA_KBPS = "kbps";
    private static final String EXTRA_MODE = "mode";
    private static final String EXTRA_LADDER = "ladder";
    private static final String EXTRA_ACTUAL_KBPS = "actual_kbps";
    private static final String EXTRA_TARGET_KBPS = "target_kbps";
    private static final String EXTRA_READBACK_KBPS = "readback_kbps";
    private static final String EXTRA_LAST_FRAME_MS = "last_frame_ms";
    private static final String EXTRA_FRAME_BYTES = "frame_bytes";
    private static final String EXTRA_PACKET_COUNT = "packet_count";
    private static final String EXTRA_SPATIAL = "spatial";
    private static final String BLUETOOTH_PACKAGE = "com.android.bluetooth";
    private static final long POLL_INTERVAL_MS = 1000L;

    private static final String PREFS = "codecinjector_app";
    private static final String PREF_KBPS = "bitrate_kbps";
    private static final String PREF_SPATIAL = "spatial_mode";
    private static final int REQ_BT = 1;

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final int[] kbpsValues = {0, 320, 640, 960};
    private final int[] spatialValues = {
            HuaweiSpatial.MODE_OFF,
            HuaweiSpatial.MODE_HEAD_TRACKING,
            HuaweiSpatial.MODE_FIXED};

    private SharedPreferences prefs;
    private TextView deviceName;
    private TextView requestedBitrate;
    private TextView actualBitrate;
    private TextView readbackBitrate;
    private TextView streamingState;
    private TextView frameShape;
    private TextView ladderView;
    private TextView status;
    private TextView bitrateNote;
    private TextView spatialResult;
    private Button[] bitrateButtons;
    private Button[] spatialButtons;

    private int selectedKbps;
    private int selectedSpatial;
    private int actualKbps;
    private int readbackKbps;
    private int frameBytes;
    private int packetCount;
    private int lastFrameMs = Integer.MAX_VALUE;
    private boolean stateReceived;
    // 用户在本次 Activity 生命周期内是否主动点过码率。点过之后就不再让
    // 状态回传覆盖选择——否则蓝牙进程的旧 mode 会把刚选的 640/960 显示覆盖成 320。
    private boolean userPickedBitrate;
    private int[] ladder = new int[0];
    private BluetoothDevice headset;
    private BroadcastReceiver receiver;
    private boolean receiverRegistered;
    private Runnable pollRunnable;
    private long lastReassertMs;

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        selectedKbps = prefs.getInt(PREF_KBPS, 0);
        selectedSpatial = prefs.getInt(PREF_SPATIAL, HuaweiSpatial.MODE_OFF);

        deviceName = findViewById(R.id.device_name);
        requestedBitrate = findViewById(R.id.requested_bitrate);
        actualBitrate = findViewById(R.id.actual_bitrate);
        readbackBitrate = findViewById(R.id.readback_bitrate);
        streamingState = findViewById(R.id.streaming_state);
        frameShape = findViewById(R.id.frame_shape);
        ladderView = findViewById(R.id.ladder);
        status = findViewById(R.id.status);
        bitrateNote = findViewById(R.id.bitrate_note);
        spatialResult = findViewById(R.id.spatial_result);

        bitrateButtons = new Button[] {
                findViewById(R.id.bitrate_adaptive),
                findViewById(R.id.bitrate_320),
                findViewById(R.id.bitrate_640),
                findViewById(R.id.bitrate_960)};
        spatialButtons = new Button[] {
                findViewById(R.id.spatial_off),
                findViewById(R.id.spatial_head),
                findViewById(R.id.spatial_fixed)};

        for (int i = 0; i < bitrateButtons.length; ++i) {
            final int target = kbpsValues[i];
            bitrateButtons[i].setOnClickListener(v -> setBitrate(target));
        }
        for (int i = 0; i < spatialButtons.length; ++i) {
            final int mode = spatialValues[i];
            spatialButtons[i].setOnClickListener(v -> setSpatial(mode));
        }
        findViewById(R.id.spatial_refresh).setOnClickListener(v -> refreshSpatialState());

        render();
        requestBluetoothIfNeeded();
    }

    /**
     * 发往蓝牙进程的广播统一走这里：必须共享调用方身份，否则蓝牙进程
     * getSentFromPackage() 拿到 null，鉴权失败直接丢弃（这是之前所有控制失效的根因）。
     */
    private void sendToBluetooth(Intent intent) {
        intent.setPackage(BLUETOOTH_PACKAGE);
        BroadcastOptions options = BroadcastOptions.makeBasic();
        options.setShareIdentityEnabled(true);
        sendBroadcast(intent, null, options.toBundle());
    }

    private void setBitrate(int kbps) {
        selectedKbps = kbps;
        userPickedBitrate = true;
        prefs.edit().putInt(PREF_KBPS, kbps).apply();
        render();
        sendToBluetooth(new Intent(ACTION_KBPS_SET).putExtra(EXTRA_KBPS, kbps));
        status.setText("码率请求已发送：" + kbpsLabel(kbps)
                + "；生效值见上方「实际码率 / 推流状态」");
        // 立即拉一次状态，让用户尽快看到是否生效。
        sendToBluetooth(new Intent(ACTION_QUERY));
        // 注意：不在这里自动重发空间音效 SPP 命令。切码率时立刻打开 SPP 会话
        // 会干扰耳机音频链路（实测会让选择失效/回落到 320），空间音效只在
        // 用户点空间按钮时写入一次即可。
    }

    private void setSpatial(int mode) {
        selectedSpatial = mode;
        prefs.edit().putInt(PREF_SPATIAL, mode).apply();
        render();
        // 通知 native 让路：非关闭时关掉本模块 Dolby，避免二次处理。
        sendToBluetooth(new Intent(ACTION_SPATIAL_SET)
                .putExtra(EXTRA_SPATIAL, mode == HuaweiSpatial.MODE_OFF ? 0 : 1));

        final BluetoothDevice device = headset;
        if (device == null) {
            spatialResult.setText("未找到已配对的华为耳机，无法下发 SPP 命令");
            return;
        }
        lastReassertMs = System.currentTimeMillis();
        spatialResult.setText("正在写入 " + HuaweiSpatial.label(mode) + " 并读取耳机确认…");
        executor.execute(() -> {
            final HuaweiSpatial.Result result = HuaweiSpatial.apply(device, mode);
            runOnUiThread(() -> {
                if (result.ok()) {
                    spatialResult.setText("耳机已确认：" + HuaweiSpatial.label(result.reportedMode));
                    status.setText("空间音效写入并回读成功");
                } else if (result.written && result.reportedMode != HuaweiSpatial.MODE_UNKNOWN) {
                    spatialResult.setText("耳机当前是「" + HuaweiSpatial.label(result.reportedMode)
                            + "」，与请求的「" + HuaweiSpatial.label(mode) + "」不一致");
                    status.setText("写入已发出，但耳机状态未切换到目标值");
                } else {
                    spatialResult.setText("写入失败或耳机未回读确认（" + result.detail + "）"
                            + "；请确认耳机支持独立空间音频并已开启 SPP 控制");
                    status.setText("空间音效未确认生效");
                }
            });
        });
    }

    private void refreshSpatialState() {
        final BluetoothDevice device = headset;
        if (device == null) {
            spatialResult.setText("未找到已配对的华为耳机");
            return;
        }
        spatialResult.setText("正在读取耳机当前状态…");
        executor.execute(() -> {
            final HuaweiSpatial.Result result = HuaweiSpatial.query(device);
            runOnUiThread(() -> {
                if (result.ok()) {
                    spatialResult.setText("耳机当前：" + HuaweiSpatial.label(result.reportedMode));
                } else {
                    spatialResult.setText("未读到耳机状态（" + result.detail + "）");
                }
            });
        });
    }

    private void render() {
        for (int i = 0; i < bitrateButtons.length; ++i) {
            bitrateButtons[i].setSelected(kbpsValues[i] == selectedKbps);
        }
        for (int i = 0; i < spatialButtons.length; ++i) {
            spatialButtons[i].setSelected(spatialValues[i] == selectedSpatial);
        }
        requestedBitrate.setText(kbpsLabel(selectedKbps));
        ladderView.setText(ladderText());
        renderStreaming();

        boolean declared = true;
        if (selectedKbps > 0 && ladder.length > 1) {
            declared = false;
            for (int i = 1; i < ladder.length; ++i) {
                if (ladder[i] == selectedKbps) declared = true;
            }
        }
        bitrateNote.setText(declared
                ? "当前档位在耳机声明范围内；如实际码率不一致，请检查 vendor 配置是否接受该档。"
                : "所选档位不在耳机声明范围内（超频）。耳机可能拒绝配置或静音，请以「实际码率」为准。");
    }

    /** 把「实际码率」「是否真的在出帧」「封包形状」一起呈现，让码率是否生效可判断。 */
    private void renderStreaming() {
        if (!stateReceived) {
            actualBitrate.setText("未同步");
            actualBitrate.setTextColor(0xFFFF8A65);
            streamingState.setText("等待蓝牙进程响应 — 请确认 LSPosed 模块已启用、"
                    + "作用域包含蓝牙，并已重新连接耳机");
            streamingState.setTextColor(0xFFFF8A65);
            frameShape.setText(R.string.frame_shape_unknown);
            frameShape.setTextColor(0xFF8B96A8);
            return;
        }
        actualBitrate.setText(actualKbps > 0 ? actualKbps + " kbps" : "0 kbps");
        actualBitrate.setTextColor(0xFF64B5FF);

        // so 内部读回码率：与请求/实际并列，直接看出 so 有没有接受高码率。
        if (readbackKbps > 0) {
            readbackBitrate.setText(readbackKbps + " kbps");
            if (selectedKbps > 0 && readbackKbps < selectedKbps) {
                readbackBitrate.setTextColor(0xFFFF8A65);
            } else {
                readbackBitrate.setTextColor(0xFFB8C2D2);
            }
        } else {
            readbackBitrate.setText("无读回");
            readbackBitrate.setTextColor(0xFF8B96A8);
        }

        // 封包形状：一帧一包才是正确的（由栈做 RTP 兼容分片）。
        // 包数 > 1 说明帧被自己切片，高码率必然断续/无声。
        if (frameBytes > 0) {
            frameShape.setText("帧形状：" + frameBytes + " B / " + packetCount + " 包"
                    + (packetCount == 1 ? "（一帧一包，正确）" : "（被切片，异常）"));
            frameShape.setTextColor(packetCount == 1 ? 0xFF69C07A : 0xFFFF8A65);
        } else {
            frameShape.setText(R.string.frame_shape_unknown);
            frameShape.setTextColor(0xFF8B96A8);
        }

        if (lastFrameMs == Integer.MAX_VALUE) {
            streamingState.setText("尚未出帧 — 编码器已连接但没有音频帧输出（未开始播放？）");
            streamingState.setTextColor(0xFFFFB74D);
        } else if (lastFrameMs <= 600) {
            streamingState.setText("正在推流 · " + lastFrameMs + " ms 前出帧");
            streamingState.setTextColor(0xFF69C07A);
        } else if (lastFrameMs < 5000) {
            streamingState.setText("推流变慢 · " + (lastFrameMs / 1000.0) + " s 前出帧");
            streamingState.setTextColor(0xFFFFB74D);
        } else {
            streamingState.setText("已停止推流 · " + (lastFrameMs / 1000) + " s 未出帧");
            streamingState.setTextColor(0xFFFF8A65);
        }
    }

    private String ladderText() {
        List<String> parts = new ArrayList<>();
        for (int i = 1; i < ladder.length; ++i) parts.add(ladder[i] + "k");
        return parts.isEmpty() ? "连接后显示" : String.join(" · ", parts);
    }

    private static String kbpsLabel(int kbps) {
        return kbps == 0 ? "自适应" : kbps + " kbps";
    }

    private void refreshDevice() {
        headset = HuaweiSpatial.findHeadset(BluetoothAdapter.getDefaultAdapter());
        deviceName.setText(headset == null
                ? getString(R.string.device_unknown)
                : (headset.getName() + "  ·  " + headset.getAddress()));
    }

    private void requestBluetoothIfNeeded() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                    != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[] {Manifest.permission.BLUETOOTH_CONNECT}, REQ_BT);
                return;
            }
        }
        refreshDevice();
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions,
                                                     int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_BT) refreshDevice();
    }

    @Override protected void onStart() {
        super.onStart();
        registerReceiver();
        startPolling();
    }

    @Override protected void onStop() {
        super.onStop();
        stopPolling();
        if (receiverRegistered) {
            unregisterReceiver(receiver);
            receiverRegistered = false;
        }
        HuaweiSpatial.drop(headset);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }

    /** 前台每秒拉一次状态，让「实际码率/推流状态」接近实时。 */
    private void startPolling() {
        stopPolling();
        pollRunnable = new Runnable() {
            @Override public void run() {
                sendToBluetooth(new Intent(ACTION_QUERY));
                handler.postDelayed(this, POLL_INTERVAL_MS);
            }
        };
        handler.post(pollRunnable);
    }

    private void stopPolling() {
        if (pollRunnable != null) {
            handler.removeCallbacks(pollRunnable);
            pollRunnable = null;
        }
    }

    private void registerReceiver() {
        if (receiverRegistered) return;
        receiver = new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                String action = intent.getAction();
                if (ACTION_STATE.equals(action) && intent.hasExtra(EXTRA_LADDER)) {
                    int[] received = intent.getIntArrayExtra(EXTRA_LADDER);
                    if (received != null) ladder = received;
                    actualKbps = intent.getIntExtra(EXTRA_ACTUAL_KBPS, 0);
                    readbackKbps = intent.getIntExtra(EXTRA_READBACK_KBPS, 0);
                    frameBytes = intent.getIntExtra(EXTRA_FRAME_BYTES, 0);
                    packetCount = intent.getIntExtra(EXTRA_PACKET_COUNT, 0);
                    lastFrameMs = intent.getIntExtra(EXTRA_LAST_FRAME_MS, Integer.MAX_VALUE);
                    stateReceived = true;
                    // 只在用户尚未主动选档时，用蓝牙进程的 mode 初始化回显。
                    // 一旦用户点过码率，就绝不让这里回写的选择覆盖掉——
                    // 旧代码每秒轮询都会把 640/960 覆盖回蓝牙进程的 320，
                    // 这正是「选了没反应、界面锁死 320」的显示层成因。
                    if (!userPickedBitrate) {
                        // 优先用 native 的显式目标码率（App 直接按 kbps 下发，0=自适应）；
                        // 老版本没有这个 extra 时再退回按 mode 查阶梯。
                        int target = intent.getIntExtra(EXTRA_TARGET_KBPS, 0);
                        int mode = intent.getIntExtra(EXTRA_MODE, 0);
                        int kbps = target > 0 ? target : kbpsAt(ladder, mode);
                        if (kbps > 0 && kbps != selectedKbps) {
                            selectedKbps = kbps;
                            prefs.edit().putInt(PREF_KBPS, kbps).apply();
                        }
                    }
                    render();
                }
                // SPATIAL_STATE 仅用于确认蓝牙进程在线，不覆盖用户的操作反馈文案。
            }
        };
        IntentFilter filter = new IntentFilter(ACTION_STATE);
        registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED);
        receiverRegistered = true;
    }

    /** ladder 是 [role,kbps] 对，mode 索引对应第 mode 对的 kbps。 */
    private static int kbpsAt(int[] values, int mode) {
        if (values == null) return 0;
        int index = mode * 2 + 1;
        return index < values.length ? values[index] : 0;
    }
}
