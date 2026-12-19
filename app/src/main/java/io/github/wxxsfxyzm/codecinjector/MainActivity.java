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
import android.view.View;
import android.widget.Button;
import android.widget.TextView;
import android.widget.Toast;
import io.github.wxxsfxyzm.codecinjector.spatial.HuaweiSpatial;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 独立控制 App：在一个页面里切换 L2HC 码率（320/640/960）与华为原版空间音效
 * （关闭 / 固定 / 头部跟踪），不必再进开发者选项逐项切换。
 *
 * <p>码率经广播发给蓝牙进程的 L2HC feature（复用既有链路，不改 native 接口）；
 * 空间音效由本 App 直连耳机的 RFCOMM/SPP 下发华为 2BB4 命令，同时广播通知 native
 * 让路（关闭本模块 Dolby，避免二次处理）。所有选择写入本地偏好，重开即恢复。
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
    private static final String EXTRA_SPATIAL = "spatial";

    private static final String PREFS = "codecinjector_app";
    private static final String PREF_KBPS = "bitrate_kbps";
    private static final String PREF_SPATIAL = "spatial_mode";
    private static final int REQ_BT = 1;

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private SharedPreferences prefs;
    private TextView status;
    private Button[] bitrateButtons;
    private Button[] spatialButtons;
    private int selectedKbps;
    private int selectedSpatial;
    private BroadcastReceiver receiver;
    private boolean receiverRegistered;

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        selectedKbps = prefs.getInt(PREF_KBPS, 0);
        selectedSpatial = prefs.getInt(PREF_SPATIAL, HuaweiSpatial.MODE_OFF);

        status = findViewById(R.id.status);
        bitrateButtons = new Button[] {
                findViewById(R.id.bitrate_adaptive),
                findViewById(R.id.bitrate_320),
                findViewById(R.id.bitrate_640),
                findViewById(R.id.bitrate_960)};
        spatialButtons = new Button[] {
                findViewById(R.id.spatial_off),
                findViewById(R.id.spatial_head),
                findViewById(R.id.spatial_fixed)};

        setupBitrateButtons();
        setupSpatialButtons();
        refreshSelection();
        requestBluetoothIfNeeded();
    }

    private void setupBitrateButtons() {
        final int[] kbps = {0, 320, 640, 960};
        for (int i = 0; i < bitrateButtons.length; ++i) {
            final int target = kbps[i];
            bitrateButtons[i].setOnClickListener(v -> setBitrate(target));
        }
    }

    private void setupSpatialButtons() {
        final int[] modes = {
                HuaweiSpatial.MODE_OFF,
                HuaweiSpatial.MODE_HEAD_TRACKING,
                HuaweiSpatial.MODE_FIXED};
        for (int i = 0; i < spatialButtons.length; ++i) {
            final int mode = modes[i];
            spatialButtons[i].setOnClickListener(v -> setSpatial(mode));
        }
    }

    private void setBitrate(int kbps) {
        selectedKbps = kbps;
        prefs.edit().putInt(PREF_KBPS, kbps).apply();
        refreshSelection();
        Intent intent = new Intent(ACTION_KBPS_SET).setPackage("com.android.bluetooth")
                .putExtra(EXTRA_KBPS, kbps);
        sendBroadcast(intent);
        status.setText("码率请求：" + (kbps == 0 ? "自适应" : kbps + " kbps") + "（已发送）");
        // 主动查询一次，让蓝牙进程把当前档位回显回来。
        sendBroadcast(new Intent(ACTION_QUERY).setPackage("com.android.bluetooth"));
    }

    private void setSpatial(int mode) {
        selectedSpatial = mode;
        prefs.edit().putInt(PREF_SPATIAL, mode).apply();
        refreshSelection();
        // 1) 通知 native 让路：非关闭时关掉本模块 Dolby，避免和耳机端渲染叠加。
        Intent control = new Intent(ACTION_SPATIAL_SET).setPackage("com.android.bluetooth")
                .putExtra(EXTRA_SPATIAL, mode == HuaweiSpatial.MODE_OFF ? 0 : 1);
        sendBroadcast(control);
        // 2) 直连耳机下发华为三态命令（头部跟踪 / 固定 / 关闭）。
        status.setText("空间音效：正在下发 " + modeLabel(mode) + " 到耳机…");
        executor.execute(() -> {
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            BluetoothDevice device = HuaweiSpatial.findHeadset(adapter);
            final boolean ok = device != null && HuaweiSpatial.send(device, mode);
            runOnUiThread(() -> status.setText("空间音效：" + modeLabel(mode)
                    + (ok ? " 已下发到耳机" : " 未下发（未找到耳机或 SPP 连接失败）")));
        });
    }

    private static String modeLabel(int mode) {
        switch (mode) {
            case HuaweiSpatial.MODE_HEAD_TRACKING: return "头部跟踪";
            case HuaweiSpatial.MODE_FIXED: return "固定";
            default: return "关闭";
        }
    }

    private void refreshSelection() {
        int[] kbps = {0, 320, 640, 960};
        for (int i = 0; i < bitrateButtons.length; ++i) {
            bitrateButtons[i].setSelected(kbps[i] == selectedKbps);
        }
        int[] modes = {
                HuaweiSpatial.MODE_OFF,
                HuaweiSpatial.MODE_HEAD_TRACKING,
                HuaweiSpatial.MODE_FIXED};
        for (int i = 0; i < spatialButtons.length; ++i) {
            spatialButtons[i].setSelected(modes[i] == selectedSpatial);
        }
    }

    private void requestBluetoothIfNeeded() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                    != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[] {Manifest.permission.BLUETOOTH_CONNECT}, REQ_BT);
            }
        }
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
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }

    private void registerReceiver() {
        if (receiverRegistered) return;
        receiver = new BroadcastReceiver() {
            @Override public void onReceive(Context ctx, Intent intent) {
                // 状态广播无 package 限定，用 sendBroadcast 的签名身份无法在普通 App 侧
                // 读取；这里只认 action 且数据来自蓝牙进程的既有约定，避免误收同名广播。
                String action = intent.getAction();
                if (ACTION_STATE.equals(action) && intent.hasExtra(EXTRA_LADDER)) {
                    int[] ladder = intent.getIntArrayExtra(EXTRA_LADDER);
                    int mode = intent.getIntExtra(EXTRA_MODE, 0);
                    int kbps = kbpsAt(ladder, mode);
                    if (kbps > 0) {
                        selectedKbps = kbps;
                        prefs.edit().putInt(PREF_KBPS, kbps).apply();
                        refreshSelection();
                    }
                    status.setText("当前码率：" + (kbps > 0 ? kbps + " kbps" : "自适应")
                            + " · 空间音效：" + modeLabel(selectedSpatial));
                } else if (ACTION_SPATIAL_STATE.equals(action)) {
                    // 回显的只是 native 的 Dolby 让路位（0/1），三态以本地偏好为准。
                    int nativeOn = intent.getIntExtra(EXTRA_SPATIAL, 0);
                    status.setText("当前码率档位已同步 · 空间音效："
                            + modeLabel(selectedSpatial) + (nativeOn == 0 ? "（Dolby 开）" : ""));
                }
            }
        };
        IntentFilter filter = new IntentFilter(ACTION_STATE);
        filter.addAction(ACTION_SPATIAL_STATE);
        registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED);
        receiverRegistered = true;
    }

    /** ladder 是 [role,kbps] 对，mode 索引对应第 mode 对的 kbps。 */
    private static int kbpsAt(int[] ladder, int mode) {
        if (ladder == null) return 0;
        int index = mode * 2 + 1;
        return index < ladder.length ? ladder[index] : 0;
    }
}
