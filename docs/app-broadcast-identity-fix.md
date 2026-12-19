# 独立 App 控制失效根因：广播未共享调用方身份

## 现象

独立 App 装好后，码率切换、空间音效、以及状态卡里的「编码器实际码率」全部无效；
实际码率恒显示「未起流 / 未同步」，无法判断码率是否真的在推流。

## 根因

蓝牙进程里的 receiver 用 `BroadcastReceiver.getSentFromPackage()` 做鉴权，只放行两个包名：

```java
// L2hcFeature.java
String sender = getSentFromPackage();
if (!PortRuntime.SETTINGS.equals(sender) && !APP_PACKAGE.equals(sender)) {
    log("stage=l2hc_control rejected_sender=" + sender);
    return;
}
```

`getSentFromPackage()` 只有在发送方广播时调用了
`BroadcastOptions.setShareIdentityEnabled(true)` 才会返回真实包名；否则为 `null`。

项目里**所有**跨进程广播（AELD / SSC / Settings 桥 / 本 feature 自己的状态回发）都设置了
`shareIdentity=true`，唯独独立 App 的 `MainActivity` 用的是裸 `sendBroadcast(intent)`。
因此 App 发出的 `L2HC_KBPS_SET` / `L2HC_SPATIAL_SET` / `L2HC_QUALITY_QUERY` 全部被鉴权拒绝：

- 码率请求没到 → 编码器码率不变；
- 空间音效的 native 让路通知没到（**SPP 直连下发本身不经过蓝牙进程，仍可工作**）；
- 状态查询没到 → 蓝牙进程从不回发 `ACTION_STATE` → App 的 `actualKbps` 保持默认 0
  → 界面显示「未起流 / 未同步」。

一句话：**不是 native 层没算码率，而是 App 根本没收到状态广播。**

## 修复

1. `MainActivity` 统一封装 `sendToBluetooth(Intent)`：
   `setPackage("com.android.bluetooth")` + `setShareIdentityEnabled(true)`，
   所有发往蓝牙进程的广播都走它。
2. `L2hcFeature` 的 `ACTION_QUERY` 分支改成**纯状态回发** `broadcastState()`，
   不再落进 `setQualityMode()`（后者会 `vendor_configure` 重配编码器）。
   这样 App 前台每秒轮询不会造成音频卡顿。
3. `broadcastState()` 增加 `EXTRA_LAST_FRAME_MS = nativeMsSinceLastFrame()`，
   把「距上一帧毫秒数」回传给 App。App 状态卡据此区分：

   | lastFrameMs | 界面文案 |
   | --- | --- |
   | `Integer.MAX_VALUE`（从未出帧） | 尚未出帧 |
   | 0–600 ms | 正在推流 · N ms 前出帧 |
   | 600–5000 ms | 推流变慢 |
   | ≥ 5000 ms | 已停止推流 |
   | 未收到 `ACTION_STATE` | 未同步（提示检查 LSPosed 作用域） |

## 验收

- 状态卡不再出现「未起流 / 未同步」；点码率后 1 秒内「实际码率」变化。
- 播放中「推流状态」显示「正在推流 · N ms 前出帧」（N 持续为几十毫秒）。
- 暂停播放后几秒变为「已停止推流」。
- 选 640/960 若耳机只声明 320，「实际码率」仍停在 320 → 超频档被拒，属预期。
