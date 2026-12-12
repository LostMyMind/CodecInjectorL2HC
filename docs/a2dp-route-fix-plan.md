# AAC→L2HC 路由修复方案（抓手 1+2）

> 2026-12-11 22:1x 落盘，用户已批准开发方向 1+2。
> 目标：让 AAC→L2HC 切换走"握手路径"（成功）而非"config-change 路径"（失败），消除扬声器 bug。
> 方案 3 永久屏蔽，与本文无关。

---

## 1. 已坐实的机制（源码 + 日志铁证）

### 1.1 同一个 L2HC format，两条路径结果不同
```
21:13:08  codec=L2HC(0x7F000000)  state=2  直接握手       ✓ 有声
21:14:12  codec=L2HC(0x7F000000)  state=2  直接握手       ✓ 有声
21:14:53  codec=L2HC(0x7F000000)  handleDeviceConfigChange FAILED → state=0 → 扬声器  ✗
```
⇒ 不是 format 问题，是路径问题。

### 1.2 路径分派点（AudioDeviceBroker.java:903-913）
```java
if (previousDevice == newDevice) {              // AAC→L2HC = 同一设备
    if (isBtDeviceConnected(data)) {
        postBluetoothDeviceConfigChange(data);  // msg 11 → config-change 路径 → 失败
    } else {
        postBluetoothDeviceConnectionChange(data);// msg 46 → connect/握手路径 → 成功
    }
}
```
`isBtDeviceConnected`（AudioDeviceInventory.java:3233）查 `mConnectedDevices` 里有无该 type+address。
- 冷启动：设备未连 → false → connect 路径 ✓
- AAC→L2HC：AAC 已连 → true → config-change 路径 ✗

### 1.3 失败后果链
```
handleDeviceConfigChange(L2HC) 失败(res!=0)
→ AudioService 兜底 setBluetoothActiveDevice(state=0)   [AudioDeviceInventory.java:986]
→ 媒体流 deviceIds 掉回 [3]（扬声器）
```

---

## 2. 修复思路：让切换走 connect 路径

两条抓手，都要让 framework 认为"这是新连接"或"直接放行 config change"。

### 抓手 1（栈侧，模块当前进程内，优先）
在 codec 切换发生前，让 AAC 设备从 framework 的 `mConnectedDevices` 中消失，再以 L2HC 重新连接。

**落点**：蓝牙栈 `com.android.bluetooth` 进程内，上报 A2DP active device 变化的 JNI/Java 层。需反汇编确认入口（本次开发任务之一）：
- 找上报 `handleBluetoothActiveDeviceChanged` 的调用链（栈侧 `btif_av` → JNI → Android AudioManager/BluetoothAdapter）。
- 候选：先上报一个 device disconnect（previousDevice→null），再上报 connect（null→newDevice with L2HC）。

**风险**：若"上报 disconnect"真的断物理链路，会退化成重连（用户禁止）。必须先确认该上报只改 framework 状态、不改物理链路。**未确认前不启用。**

### 抓手 2（AudioService 侧，需扩 scope 到 system_server）
hook 以下任一，强制走 connect 路径或放行 config change：
- `AudioDeviceBroker.queueOnBluetoothActiveDeviceChanged`：codec 变化时改走 msg46（connect）。
- `AudioDeviceInventory.isBtDeviceConnected`：codec 变化时返回 false。
- `AudioDeviceInventory.onBluetoothDeviceConfigChange`：L2HC 时跳过 `handleDeviceConfigChange` 的失败兜底（不调 state=0）。

**代价**：模块 scope 需加 `system_server`；system_server hook 风险高（崩溃=重启），必须带 constexpr 总开关、默认可关。

---

## 3. 单变量 + 可回退（约定④）

两个独立 `constexpr` 开关，默认关闭，单变量验证：
```cpp
constexpr bool kRouteFixStackSide = false;   // 抓手1
constexpr bool kRouteFixSystemServer = false; // 抓手2
```
先开 1 验证，再开 2 验证，不同时开。每次装机只改一个变量。

---

## 4. 判据（唯一可信，约定：耳朵 + deviceIds）

- **成功**：网易云 player `deviceIds` 从 `[3]` → `[2095]`，**且用户耳朵确认耳机有声**。
- **失败**：deviceIds 不变 / 掉回 [3] / 蓝牙崩 → 立即回退开关，不重试。
- 辅助：`dumpsys audio` 事件日志出现 `postBluetoothDeviceConnectionChange` / msg46 而非 `handleDeviceConfigChange failed`。
- **禁止**用栈侧 overflow / datapath 日志单独宣布成功（Q6 教训）。

---

## 5. 开发顺序

1. 反汇编定位抓手 1 的栈侧入口（本地 so + Ubuntu 成果辅助）。确认"上报 disconnect 不断物理链路"。
2. 实现抓手 2 的 system_server hook（Java 层，LSPosed），带 constexpr 开关。
3. 各自落盘代码后编译；装机前备份设备当前包。
4. 单变量装机验证，按 §4 判据。

---

## 6. 环境备忘
- Ubuntu 主机：`10.10.10.188` user `erhii`（有反编译成果，本次作补充）。
- 本地反汇编：jadx（`G:/L2HC/work/tools/jadx-all.jar`）、dexdump（设备 `/apex/com.android.art/bin/dexdump`）。
- 已反编译产物：`G:/CodecInjector/.cache/jadx_svc/sources/com/android/server/audio/`（services.jar）。
- 蓝牙 so：`G:/L2HC/work/recon/libbluetooth_jni.so`（16M）、设备上 `/apex/com.android.bt/lib64/libbluetooth_jni.so`。

**未获装机确认前不改设备状态。**

---

## 7. 实现设计（2026-12-11 22:1x 落盘，待用户拍板；尚未写任何代码）

### 7.1 先正面回答"root 都不行，模块凭什么行"

这是决定抓手值不值得做的前提，必须用证据回答，不能绕：

- **root 实验从来没有真正调到过 `setActiveDevice`。** 三次失败全是"工具路径不通"，不是"调用后无效"：
  - `ServiceManager.getService("bluetooth_a2dp") == null`（现代 Android 无独立 A2DP service）；
  - `bluetooth_manager` 只实现 `IBluetoothManager`，拿它当 `IBluetooth` 用 → `Binder invocation to an incorrect interface`；
  - 掩码地址 → `XX:XX:XX:XX:5D:32 is not a valid Bluetooth address`。
  ⇒ root 那轮**从未验证过**"触发 connect 路径能否让链路变好"，它验证的只是"外部进程拿不到 binder"。不能作为抓手无效的证据。
- **connect 路径对 L2HC 成功，是已证事实，不是假设。** 冷启动 L2HC `state=2` 有声，走的正是 `AudioDeviceBroker.java:912` 的 connect 分支 → `makeA2dpDeviceAvailable(device, L2HC_codec)` 成功。
- **config-change 路径对 L2HC 失败，也是已证事实。** `AudioDeviceInventory.java:963` `handleDeviceConfigChange(device, L2HC_codec)` `res!=0` → 兜底 `state=0`。
- **同一个 L2HC codec，APM 的 connect API 成功、config API 失败。** 抓手不是发明新能力，而是把坏路径切到那条**已被冷启动证明能成功**的 connect 路径。这是抓手成立的全部依据。

### 7.2 唯一要改的那一行（病根上报）

`A2dpService.java:1546`（`codecConfigUpdated` 内）：
```java
this.mAudioManager.handleBluetoothActiveDeviceChanged(
    bluetoothDevice, bluetoothDevice,           // previous == new → 死
    BluetoothProfileConnectionInfo.createA2dpInfo(false, -1));
```
`previous == new` → broker:904 判 true → `isBtDeviceConnected=true` → msg11 config-change → 失败。

### 7.3 抓手 1（栈侧，优先）— 双 hook 方案

- **hook A（取门控，能拿到 codec）**：`A2dpService.codecConfigUpdated(BluetoothDevice, BluetoothCodecStatus, boolean)`
  - 读 `status.getCodecConfig()`，用现有 `CodecInfo.matches()` 判断当前 codec 是否 L2HC（**运行时协商状态，无白名单**，符合约定③）；
  - 命中则置位全局标志 `g_l2hcSwitching=true`；`chain.proceed()` 后在 `finally` 中清零。
- **hook B（改路径）**：`AudioManager.handleBluetoothActiveDeviceChanged(BluetoothDevice, BluetoothDevice, BluetoothProfileConnectionInfo)`
  - 若 `g_l2hcSwitching` 且 `previous != null && previous.equals(newDevice)`：
    把 arg1（previousDevice）改为 `null`，即上报变成 `(device, null)`。
  - broker:916 收到 previous=null → 落到 :922 `postBluetoothDeviceConnectionChange` → connect 路径。
- 只改一个 Java 参数，**不碰** `setActiveDevice(null)` / native datapath / 物理链路（不重启蓝牙，符合现场约束）。
- hook B 必须限定 `profile == A2DP`，避免误伤 LE Audio / SCO。
- 标志复位必须放 `finally`，否则残留标志污染后续正常 config 更新。

**备选（更简但有时序风险）**：只在 hook A 的 `proceed()` 之后 `postDelayed(notifyAudioActiveDeviceChanged(device, null, true, -1), ~200ms)` 补一发 connect 上报。风险：`proceed()` 内 msg11 兜底异步，补刀可能被兜底覆盖。列为备选，不优先。

### 7.4 抓手 2（system_server，备选，不与抓手 1 同开）

- hook `AudioDeviceBroker.queueOnBluetoothActiveDeviceChanged(BtDeviceChangedData)`：
  same-device 分支（:904）强制走 :912 的 connect 分支。
- **门控难点**：`BtDeviceChangedData` 无 codec 字段 → 需栈侧写 system property（如 `persist.codecinjector.l2hc_switch`，值为运行时协商结果，非白名单）联动，或在 `onBluetoothDeviceConfigChange` 的 `codec` 参数处取。
- 代价：scope 加 `system_server`；hook 崩溃 = framework 重启。默认关。

### 7.5 陷阱清单（写码前必须遵守）

- **禁用 `removeActiveDevice(false)`**：它在 `A2dpService.java:984` 调 `mNativeInterface.setActiveDevice(null)`，真断 native datapath，等于重启链路（用户明令禁止）。
- `handleBluetoothActiveDeviceChanged(device, device)` 才要走 connect；`previous != new` 的正常切换不要动。
- 标志复位放 `finally`；hook B 限定 A2DP profile。
- 列号基于 jadx 反编译输出，与 dex 行号可能有偏差，hook 用方法签名不用行号。

### 7.6 单变量开关（Java 编译期常量，等价于 constexpr）

```java
static final boolean ROUTE_FIX_STACK_SIDE = false;    // 抓手 1
static final boolean ROUTE_FIX_SYSTEM_SERVER = false; // 抓手 2
```
先开 1 验证，再开 2，不同时开。

### 7.7 验证判据（唯一可信）

- 成功 = 网易云 player `deviceIds` 从 `[3]` → `[2095]` **且用户耳朵确认耳机有声**。
- 不重启蓝牙；失败立即回退开关，不重试。
- 辅助日志：broker 出现 `postBluetoothDeviceConnectionChange` / 无 `APM handleDeviceConfigChange failed`。
- 严禁用栈侧 overflow / datapath / Q6 日志单独宣布成功（Q6 教训）。

### 7.8 待用户拍板

1. 抓手 1 采用**双 hook**（可靠）还是**单 hook 补刀**（简单、有时序风险）？
2. 是否接受扩 scope 到 `system_server`（抓手 2）？
3. 拍板后才写代码 → 编译 → 备份设备当前包 → 装机验证。
