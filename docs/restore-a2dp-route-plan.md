# 用 root 恢复 A2DP 路由方案（待用户过目，未执行）

> 2026-12-11 21:4x 落盘。用户授权「有 su，想办法恢复蓝牙出声，不要重启蓝牙」。
> **本方案不改 APK、不装机、不 disable/enable 蓝牙**；只在设备上跑一个临时 Java 工具，调系统 API 把 A2DP active device 设回去。
> 目标：让媒体流从 `deviceIds:[3]`（扬声器）回到 `deviceIds:[2095]`（耳机），**用耳朵 + dumpsys 双判据**。
> 方案 3 永久屏蔽，本方案无关。

---

## 1. 病根回顾（21:35-21:38 已坐实）
```
21:14:41.707  setBluetoothActiveDevice from MSG_L_BT_ACTIVE_DEVICE_CHANGE  state=2  ← 最后一次健康
21:14:53.058  setBluetoothActiveDevice from onBluetoothDeviceConfigChange  state=0  ← 病根：codec 变化撤掉 active device
此后无任何 state=2 恢复；所有 player 钉死 deviceIds:[3]
```
决定出声的是 AudioService 的 `setBluetoothActiveDevice(state)`，不是 codec / datapath。
手动切输出设置无效（`cmd bluetooth_manager` 只有 enable/disable，audio 无子命令）。

---

## 2. 恢复抓手（反编译精确核准，非猜测）

设备 = Android 17 / SDK 37 / HyperOS 4（`Xiaomi/missi`）。
蓝牙接口在 apex：`/apex/com.android.bt/javalib/framework-bluetooth.jar`（已拉到本地 `.cache/fwbt.jar`，用 jadx 反编译到 `.cache/jadx_fwbt/`）。

`IBluetoothA2dp$Stub` 里精确常量：
```
TRANSACTION_setActiveDevice = 6
签名：boolean setActiveDevice(BluetoothDevice device, AttributionSource source)
```
（总入口 `IBluetooth.setActiveDevice` = 74，签名 `(device, int profiles, AttributionSource)`，参数更多，不选。）

**调用效果**：`BluetoothA2dp.setActiveDevice(device)` → 栈侧重设 A2DP active device → 触发 `MSG_L_BT_ACTIVE_DEVICE_CHANGE` → AudioService `setBluetoothActiveDevice(state=2)` → 媒体流重新路由到耳机。这正是 21:14:41 健康时刻的路径。

**为什么不用 `service call`**：参数是 `AttributionSource` typed object，`service call` 只支持 i32/s16 等简单类型，无法构造。改用 root + `app_process` 跑 Java。

---

## 3. 实现方式（临时工具，不改 APK）

1. 本地写 `RouteRestore.java`：
   - 反射取 `IBluetoothA2dp$Stub.asInterface(ServiceManager.getService("bluetooth_a2dp"))`
   - 构造 `AttributionSource`（`new AttributionSource.Builder(Process.SYSTEM_UID).build()` 或用 `AttributionSource.myAttributionSource()`）
   - 取设备 `XX:XX:XX:XX:5D:32` 的 `BluetoothDevice`
   - 调 `setActiveDevice(device, source)`，打印返回值
2. 用 JDK21 编译 class，d8 转 dex：
   ```
   javac -cp framework-bluetooth.jar RouteRestore.java
   d8 --lib android.jar --output route_restore.dex RouteRestore.class
   ```
3. 推 dex 到设备 `/data/local/tmp/`，root 运行：
   ```
   adb shell su -c 'app_process64 -Djava.class.path=/data/local/tmp/route_restore.dex RouteRestore'
   ```
   （或按 class 的 main 入口调整 `app_process` 参数格式）

---

## 4. 判据（唯一可信，强制）
- **成功**：网易云 player `deviceIds` 从 `[3]` → `[2095]`，**且用户耳朵确认耳机有声**。
- **失败**：deviceIds 不变 / 变回 [3] / 掉状态 → 立即停，不重试第二次。
- 辅助（不得单独判成功）：`setBluetoothActiveDevice ... state=2` 重新出现在 dumpsys。

---

## 5. 风险与回退
| 风险 | 说明 | 缓解 |
|---|---|---|
| 调 setActiveDevice 触发栈侧重连 A2DP | 可能重建流、短暂中断 | 这正是恢复所需；但**用户禁止"重启蓝牙"**——setActiveDevice 不 disable/enable adapter，不算重启蓝牙。执行前需用户再确认一次 |
| AttributionSource 构造不当被拒 | 返回 false / SecurityException | 用 SYSTEM_UID 或反射系统 binder；失败即停 |
| 打崩 system_server | transaction code 或 parcel 拼错 | code 已由反编译精确核准（=6）；Java 层走公开 API 而非裸 service call，风险低 |
| 破坏当前坏状态 | 若调错可能让状态更乱 | 设备全程可物理重连恢复；已有多份 APK 备份 |

**回退**：本方案不动 APK、不刷机；最坏情况物理重连耳机或重启蓝牙即可回到已知状态。

---

## 6. 执行前置（用户过目后）
- [ ] 用户确认允许 root 调 `setActiveDevice`（不重启蓝牙适配器）
- [ ] 设备保持当前坏状态、音乐在播
- [ ] 后台 logcat 抓取在跑（task XJmaW6 / q6_route_log.txt）
- [ ] 记录执行前 deviceIds 基线

**未获确认前不执行。**
