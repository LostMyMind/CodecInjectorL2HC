// 作者：WorkBuddy
package io.github.wxxsfxyzm.codecinjector;

import android.Manifest;
import android.app.Activity;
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
import android.widget.Button;
import android.widget.TextView;
import io.github.wxxsfxyzm.codecinjector.spatial.HuaweiSpatial;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 独立控制 App：一个页面里切换 L2HC 码率与华为原版空间音效，并实时显示
 * 「请求值」和「实际生效值」，避免界面显示成功但实际没生效。
 *
 * <p>码率经广播发给蓝牙进程的 L2HC feature；空间音效经 SPP 写入华为
 * 2BB4 / feature 18 命令，并回读耳机状态确认。所有选择写入本地偏好。
 */
public final class MainActivity extends Activity {
    private static final String ACTION_PREFIX = "io.github.wxxsfxyzm.codecinjector.action.";
    private static final String ACTION_KBPS_SET = ACTION_PREFIX + "L2HC_KBPS_SET";
    private static final String ACTION_QUERY = ACTION_PREFIX + "L2HC_QUALITY_QUERY";
    private static final String ACTION_STATE = ACTION_PREFIX + "L2HC_QUALITY_STATE";
    private static final String ACTION_SPATIAL_SET = ACTION_PREFIX + "L2HC_SPATIAL_SET";
    private static final String ACTION_SPATIAL_QUERY = ACTION_PREFIX + "L2HC_SPATIAL_QUERY";
    private static final String ACTION_SPATIAL_STATE = ACTION_PREFIX + "L2HC_SPATIAL_STATE";
    private static final String EXTRA_KBPS = "kbps";
    private static final String EXTRA_MODE = "mode";
    private static final String EXTRA_LADDER = "ladder";
    private static final String EXTRA_ACTUAL_KBPS = "actual_kbps";
    private static final String EXTRA_SPATIAL = "spatial";

    private static final String PREFS = "codecinjector_app";
    private static final String PREF_KBPS = "bitrate_kbps";
    private static final String PREF_SPATIAL = "spatial_mode";
    private static final int REQ_BT = 1;

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final int[] kbpsValues = {0, 320, 640, 960};
    private final int[] spatialValues = {
            HuaweiSpatial.MODE_OFF,
            HuaweiSpatial.MODE_HEAD_TRACKING,
            HuaweiSpatial.MODE_FIXED};

    private SharedPreferences prefs;
    private TextView deviceName;
    private TextView requestedBitrate;
    private TextView actualBitrate;
    private TextView ladderView;
    private TextView status;
    private TextView bitrateNote;
    private TextView spatialResult;
    private Button[] bitrateButtons;
    private Button[] spatialButtons;

    private int selectedKbps;
    private int selectedSpatial;
    private int actualKbps;
    private int[] ladder = new int[0];
    private BluetoothDevice headset;
    private BroadcastReceiver receiver;
    private boolean receiverRegistered;

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        selectedKbps = prefs.getInt(PREF_KBPS, 0);
        selectedSpatial = prefs.getInt(PREF_SPATIAL, HuaweiSpatial.MODE_OFF);

        deviceName = findViewById(R.id.device_name);
        requestedBitrate = findViewById(R.id.requested_bitrate);
        actualBitrate = findViewById(R.id.actual_bitrate);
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

    private void setBitrate(int kbps) {
        selectedKbps = kbps;
        prefs.edit().putInt(PREF_KBPS, kbps).apply();
        render();
        Intent intent = new Intent(ACTION_KBPS_SET).setPackage("com.android.bluetooth")
                .putExtra(EXTRA_KBPS, kbps);
        sendBroadcast(intent);
        status.setText("码率请求已发送：" + kbpsLabel(kbps)
                + "；生效值见上方「实际码率」");
        sendBroadcast(new Intent(ACTION_QUERY).setPackage("com.android.bluetooth"));
    }

    private void setSpatial(int mode) {
        selectedSpatial = mode;
        prefs.edit().putInt(PREF_SPATIAL, mode).apply();
        render();
        // 通知 native 让路：非关闭时关掉本模块 Dolby，避免二次处理。
        Intent control = new Intent(ACTION_SPATIAL_SET).setPackage("com.android.bluetooth")
                .putExtra(EXTRA_SPATIAL, mode == HuaweiSpatial.MODE_OFF ? 0 : 1);
        sendBroadcast(control);

        final BluetoothDevice device = headset;
        if (device == null) {
            spatialResult.setText("未找到已配对的华为耳机，无法下发 SPP 命令");
            return;
        }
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
        actualBitrate.setText(actualKbps > 0 ? actualKbps + " kbps" : "未起流 / 未同步");
        ladderView.setText(ladderText());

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
        sendBroadcast(new Intent(ACTION_QUERY).setPackage("com.android.bluetooth"));
        sendBroadcast(new Intent(ACTION_SPATIAL_QUERY).setPackage("com.android.bluetooth"));
    }

    @Override protected void onStop() {
        super.onStop();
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

    private void registerReceiver() {
        if (receiverRegistered) return;
        receiver = new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                String action = intent.getAction();
                if (ACTION_STATE.equals(action) && intent.hasExtra(EXTRA_LADDER)) {
                    int[] received = intent.getIntArrayExtra(EXTRA_LADDER);
                    if (received != null) ladder = received;
                    actualKbps = intent.getIntExtra(EXTRA_ACTUAL_KBPS, 0);
                    int mode = intent.getIntExtra(EXTRA_MODE, 0);
                    int kbps = kbpsAt(ladder, mode);
                    if (kbps > 0) {
                        selectedKbps = kbps;
                        prefs.edit().putInt(PREF_KBPS, kbps).apply();
                    }
                    render();
                } else if (ACTION_SPATIAL_STATE.equals(action)) {
                    // 回显的是 native 的 Dolby 让路位，三态以耳机回读或本地偏好为准。
                    status.setText("蓝牙进程已同步（Dolby 让路="
                            + intent.getIntExtra(EXTRA_SPATIAL, 0) + "）");
                }
            }
        };
        IntentFilter filter = new IntentFilter(ACTION_STATE);
        filter.addAction(ACTION_SPATIAL_STATE);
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
